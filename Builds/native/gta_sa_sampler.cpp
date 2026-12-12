// Hand-written (not generated): PS2X_EE_SAMPLER=1 - a statistical profiler of the EE (game) thread.
// A host thread pauses the EE thread ~1000 times a second, reads its instruction pointer, and every 10 s prints
// the guest functions where it was found most often ("[ee-sampler]"). No PDB is needed: host code addresses are
// mapped back to guest functions through g_ps2RecompiledFunctionTable (the nearest recompiled function entry at
// or below the address). Hits far past any entry are counted as "runtime/other" (VU1, GS, kernel stubs, ...).
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

using GuestFn = void (*)(uint8_t *, void *, void *);
extern "C++" {
extern const uint32_t g_ps2RecompiledFunctionTableBase;
extern const uint32_t g_ps2RecompiledFunctionTableEnd;
}

namespace
{
    std::atomic<HANDLE> g_eeThread{nullptr};
    std::atomic<bool> g_started{false};

    struct Entry
    {
        uintptr_t host;
        uint32_t guest;
    };

    std::vector<Entry> buildIndex(const void *const *table)
    {
        std::vector<Entry> out;
        const uint32_t count = (g_ps2RecompiledFunctionTableEnd - g_ps2RecompiledFunctionTableBase) / 4u;
        out.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
            if (table[i])
                out.push_back({reinterpret_cast<uintptr_t>(table[i]), g_ps2RecompiledFunctionTableBase + i * 4u});
        std::sort(out.begin(), out.end(), [](const Entry &a, const Entry &b) { return a.host < b.host; });
        // Aliases (several guest pcs on one host function): keep the lowest guest pc.
        out.erase(std::unique(out.begin(), out.end(), [](const Entry &a, const Entry &b) { return a.host == b.host; }),
                  out.end());
        return out;
    }

    void samplerLoop(const void *const *table)
    {
        const std::vector<Entry> index = buildIndex(table);
        constexpr uintptr_t kMaxFnBytes = 256u * 1024u; // a guest function's host code is rarely larger
        std::unordered_map<uint32_t, uint64_t> hits;     // guest fn -> samples
        std::unordered_map<uint32_t, uint64_t> sysCallers, runtimeRvas; // exe RVA -> samples
        std::unordered_map<uint64_t, uint64_t> sysPairs;                // (caller RVA << 32 | its caller RVA) -> samples
        uint64_t total = 0, other = 0, failed = 0, system = 0;
        // The exe image: host code outside it is Windows/driver code (mostly waits: events, sleeps, GL).
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(GetModuleHandleW(nullptr));
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(reinterpret_cast<const uint8_t *>(dos) + dos->e_lfanew);
        const uintptr_t imageLo = reinterpret_cast<uintptr_t>(dos), imageHi = imageLo + nt->OptionalHeader.SizeOfImage;
        ULONGLONG last = GetTickCount64();
        timeBeginPeriod(1);
        std::fprintf(stderr, "[ee-sampler] on: %zu recompiled functions indexed\n", index.size());
        for (;;)
        {
            Sleep(1);
            HANDLE t = g_eeThread.load();
            if (!t)
                continue;
            if (SuspendThread(t) == static_cast<DWORD>(-1))
            {
                ++failed;
                continue;
            }
            CONTEXT c{};
            c.ContextFlags = CONTEXT_FULL;
            const BOOL ok = GetThreadContext(t, &c);
            // While still suspended: unwind out of Windows code to the first return address inside the exe, so a
            // wait is charged to the runtime function that waited. RVAs are resolved offline with the linker map.
            uintptr_t firstInImage = 0, secondInImage = 0;
            const uintptr_t rip = ok ? static_cast<uintptr_t>(c.Rip) : 0;
            if (ok && (rip < imageLo || rip >= imageHi))
            {
                CONTEXT u = c;
                for (int depth = 0; depth < 48; ++depth)
                {
                    DWORD64 base = 0;
                    PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(u.Rip, &base, nullptr);
                    if (!fe)
                    {
                        u.Rip = *reinterpret_cast<const DWORD64 *>(u.Rsp); // leaf function
                        u.Rsp += 8;
                    }
                    else
                    {
                        void *handlerData = nullptr;
                        DWORD64 establisher = 0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, u.Rip, fe, &u, &handlerData, &establisher, nullptr);
                    }
                    if (!u.Rip)
                        break;
                    if (u.Rip >= imageLo && u.Rip < imageHi)
                    {
                        if (!firstInImage)
                            firstInImage = static_cast<uintptr_t>(u.Rip);
                        else
                        {
                            secondInImage = static_cast<uintptr_t>(u.Rip);
                            break;
                        }
                    }
                }
            }
            ResumeThread(t);
            if (!ok)
            {
                ++failed;
                continue;
            }
            ++total;
            if (rip < imageLo || rip >= imageHi)
            {
                ++system;
                ++sysCallers[firstInImage ? static_cast<uint32_t>(firstInImage - imageLo) : 0u];
                if (firstInImage && secondInImage)
                    ++sysPairs[(static_cast<uint64_t>(firstInImage - imageLo) << 32) | static_cast<uint32_t>(secondInImage - imageLo)];
            }
            else
            {
                auto it = std::upper_bound(index.begin(), index.end(), rip, [](uintptr_t v, const Entry &e) { return v < e.host; });
                if (it == index.begin() || rip - std::prev(it)->host > kMaxFnBytes)
                {
                    ++other;
                    ++runtimeRvas[static_cast<uint32_t>(rip - imageLo)];
                }
                else
                    ++hits[std::prev(it)->guest];
            }

            const ULONGLONG now = GetTickCount64();
            if (now - last >= 10000u && total > 0)
            {
                last = now;
                std::vector<std::pair<uint32_t, uint64_t>> top(hits.begin(), hits.end());
                std::sort(top.begin(), top.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
                std::fprintf(stderr, "[ee-sampler] %llu samples, system/waits %.1f%%, runtime %.1f%%, top guest functions:",
                             static_cast<unsigned long long>(total), 100.0 * double(system) / double(total),
                             100.0 * double(other) / double(total));
                for (size_t i = 0; i < top.size() && i < 30u; ++i)
                    std::fprintf(stderr, " %06X=%.1f%%", top[i].first, 100.0 * double(top[i].second) / double(total));
                std::fprintf(stderr, "\n");
                // Raw RVAs (resolve with Tools\Resolve-SamplerRvas.ps1 + the linker map). Top 60 of each.
                auto dumpRvas = [&](const char *tag, std::unordered_map<uint32_t, uint64_t> &m) {
                    std::vector<std::pair<uint32_t, uint64_t>> v(m.begin(), m.end());
                    std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
                    std::fprintf(stderr, "[ee-sampler] %s:", tag);
                    for (size_t i = 0; i < v.size() && i < 60u; ++i)
                        std::fprintf(stderr, " %X=%llu", v[i].first, static_cast<unsigned long long>(v[i].second));
                    std::fprintf(stderr, "\n");
                    m.clear();
                };
                dumpRvas("system-callers", sysCallers);
                {
                    std::vector<std::pair<uint64_t, uint64_t>> v(sysPairs.begin(), sysPairs.end());
                    std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
                    std::fprintf(stderr, "[ee-sampler] system-pairs:");
                    for (size_t i = 0; i < v.size() && i < 60u; ++i)
                        std::fprintf(stderr, " %X<%X=%llu", static_cast<uint32_t>(v[i].first >> 32),
                                     static_cast<uint32_t>(v[i].first), static_cast<unsigned long long>(v[i].second));
                    std::fprintf(stderr, "\n");
                    sysPairs.clear();
                }
                dumpRvas("runtime-rvas", runtimeRvas);
                hits.clear();
                total = other = system = 0;
            }
        }
    }
}

// Called on the EE thread (game glue, once per frame). Starts the sampler on first call when PS2X_EE_SAMPLER=1.
void gtaSamplerTick(const void *const *functionTable)
{
    if (g_started.load(std::memory_order_relaxed))
        return;
    g_started = true;
    const char *env = std::getenv("PS2X_EE_SAMPLER");
    if (!env || env[0] != '1')
        return;
    HANDLE self = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
        return;
    g_eeThread = self;
    std::thread(samplerLoop, functionTable).detach();
}
