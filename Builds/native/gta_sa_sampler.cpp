// Hand-written (not generated): PS2X_EE_SAMPLER=1 - a statistical profiler of the EE (game) thread.
// A host thread pauses the EE thread ~1000 times a second, reads its instruction pointer, and every 10 s prints
// the guest functions where it was found most often ("[ee-sampler]"). No PDB is needed: host code addresses are
// mapped back to guest functions through g_ps2RecompiledFunctionTable (the nearest recompiled function entry at
// or below the address). Hits far past any entry are counted as "runtime/other" (VU1, GS, kernel stubs, ...).
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

    // The start of the host function an address belongs to (its unwind entry, followed out of split-off parts).
    // 0: a leaf function without unwind data.
    uintptr_t hostFunctionStart(uintptr_t rip)
    {
        DWORD64 base = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(rip, &base, nullptr);
        for (int depth = 0; fe && depth < 32; ++depth)
        {
            const auto *info = reinterpret_cast<const uint8_t *>(base + fe->UnwindData);
            if (((info[0] >> 3) & UNW_FLAG_CHAININFO) == 0)
                return static_cast<uintptr_t>(base + fe->BeginAddress);
            fe = reinterpret_cast<PRUNTIME_FUNCTION>(base + fe->UnwindData + 4u + ((info[2] + 1u) & ~1u) * 2u);
        }
        return 0;
    }

    void samplerLoop(const void *const *table)
    {
        const std::vector<Entry> index = buildIndex(table);
        constexpr uintptr_t kMaxFnBytes = 256u * 1024u; // a guest function's host code is rarely larger
        std::unordered_map<uint32_t, uint64_t> hits;     // guest fn -> samples
        std::unordered_map<uint32_t, uint64_t> sysCallers, runtimeRvas; // exe RVA -> samples
        std::unordered_map<uint64_t, uint64_t> sysPairs;                // (caller RVA << 32 | its caller RVA) -> samples
        uint64_t total = 0, other = 0, failed = 0, system = 0;
        // PS2X_EE_SAMPLER_ALL=<file>: every function of the exe seen since the start with its samples, for hot_functions.txt.
        const char *allFile = std::getenv("PS2X_EE_SAMPLER_ALL");
        std::unordered_map<uint32_t, uint64_t> all;
        // The exe image: host code outside it is Windows/driver code (mostly waits: events, sleeps, GL).
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(GetModuleHandleW(nullptr));
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(reinterpret_cast<const uint8_t *>(dos) + dos->e_lfanew);
        const uintptr_t imageLo = reinterpret_cast<uintptr_t>(dos), imageHi = imageLo + nt->OptionalHeader.SizeOfImage;
        ULONGLONG last = GetTickCount64();
        timeBeginPeriod(1);
        std::fprintf(stderr, "[ee-sampler] on: %zu recompiled functions indexed\n", index.size());
        // PS2X_EE_SAMPLER_THREAD=<name part>: sample the first thread whose description contains it (e.g. "VIF1-VU1"
        // for the VU1 worker, "GSThread") instead of the EE thread; searched every second until it exists.
        const char *wanted = std::getenv("PS2X_EE_SAMPLER_THREAD");
        bool targetFound = wanted == nullptr || wanted[0] == '\0';
        ULONGLONG lastSearch = 0;
        for (;;)
        {
            Sleep(1);
            if (!targetFound && GetTickCount64() - lastSearch >= 1000)
            {
                lastSearch = GetTickCount64();
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                THREADENTRY32 te{};
                te.dwSize = sizeof(te);
                for (BOOL more = Thread32First(snap, &te); more && !targetFound; more = Thread32Next(snap, &te))
                {
                    if (te.th32OwnerProcessID != GetCurrentProcessId())
                        continue;
                    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
                    if (!h)
                        continue;
                    PWSTR desc = nullptr;
                    char name[256] = {};
                    if (SUCCEEDED(GetThreadDescription(h, &desc)) && desc)
                    {
                        WideCharToMultiByte(CP_UTF8, 0, desc, -1, name, sizeof(name) - 1, nullptr, nullptr);
                        LocalFree(desc);
                    }
                    if (std::strstr(name, wanted))
                    {
                        targetFound = true;
                        g_eeThread = h;
                        std::fprintf(stderr, "[ee-sampler] sampling thread %lu \"%s\"\n", te.th32ThreadID, name);
                    }
                    else
                        CloseHandle(h);
                }
                CloseHandle(snap);
            }
            if (!targetFound)
                continue;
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
                // The runtime's code lies right after the last game function, so distance alone is not enough: the first
                // runtime functions used to be counted as that game function (586940).
                const uintptr_t start = hostFunctionStart(rip);
                if (allFile)
                    ++all[static_cast<uint32_t>((start != 0 ? start : rip) - imageLo)];
                if (it == index.begin() || rip - std::prev(it)->host > kMaxFnBytes || (start != 0 && start > std::prev(it)->host))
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
                {
                    // Whole functions (unwind entries), complete: the list of single addresses above cuts off long loops.
                    std::unordered_map<uint32_t, uint64_t> functions;
                    for (const auto &r : runtimeRvas)
                    {
                        DWORD64 base = 0;
                        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(static_cast<DWORD64>(imageLo) + r.first, &base, nullptr);
                        functions[fe ? fe->BeginAddress : r.first] += r.second;
                    }
                    dumpRvas("runtime-functions", functions);
                }
                dumpRvas("runtime-rvas", runtimeRvas);
                hits.clear();
                total = other = system = 0;
                if (FILE *f = allFile ? std::fopen(allFile, "w") : nullptr)
                {
                    for (const auto &[rva, count] : all)
                        std::fprintf(f, "%X %llu\n", rva, static_cast<unsigned long long>(count));
                    std::fclose(f);
                }
            }
        }
    }
}

// Called on the EE thread (game glue, once per frame). Starts the sampler on first call when PS2X_EE_SAMPLER=1.
// PS2X_RDOC_CAPTURE_AT=sec[,sec...]: under RenderDoc (renderdoccmd capture ...), trigger a frame capture once that
// many seconds have passed since the first game frame. No effect when renderdoc.dll is not loaded.
static void rdocTick()
{
    static std::vector<double> s_secs = []
    {
        std::vector<double> v;
        if (const char *s = std::getenv("PS2X_RDOC_CAPTURE_AT"))
            for (const char *p = s; *p;)
            {
                char *end = nullptr;
                const double t = std::strtod(p, &end);
                if (end == p)
                    break;
                v.push_back(t);
                p = (*end == ',') ? end + 1 : end;
            }
        std::sort(v.begin(), v.end(), [](double a, double b) { return a > b; });
        return v;
    }();
    if (s_secs.empty())
        return;
    static const ULONGLONG s_t0 = GetTickCount64();
    if ((GetTickCount64() - s_t0) / 1000.0 < s_secs.back())
        return;
    s_secs.pop_back();
    using GetApiFn = int(__cdecl *)(int, void **);
    HMODULE mod = GetModuleHandleA("renderdoc.dll");
    auto getApi = mod ? reinterpret_cast<GetApiFn>(GetProcAddress(mod, "RENDERDOC_GetAPI")) : nullptr;
    void **api = nullptr;
    if (getApi && getApi(10000 /* eRENDERDOC_API_Version_1_0_0 */, reinterpret_cast<void **>(&api)) == 1 && api)
    {
        reinterpret_cast<void(__cdecl *)()>(api[15] /* TriggerCapture */)();
        std::fprintf(stderr, "[rdoc] capture requested at %.0f s\n", (GetTickCount64() - s_t0) / 1000.0);
    }
    else
        std::fprintf(stderr, "[rdoc] renderdoc.dll not loaded, capture skipped\n");
}

// PS2X_AB_LAG=4,2,1 (test runs): switches how many VBlanks the picture may trail every 3 s, in turn, and prints each
// window: [ab] lag=2 fps=21.3 behind_ms=17 over50=3. One drive never repeats another, so settings are only comparable
// within one run. The first half second after a switch is not counted. A value with a p, as in p0,p1, switches
// PS2X_VU1_ASYNC_POLL_DEPTH instead (0: the game waits for all 3D at its idle check, 1: for the previous frame's).
namespace ps2vif1async { void setLagDepth(int vblanks); void setPollDepth(int polls); void pictureTrailTotals(uint64_t &ns, uint64_t &count); }
static void lagCompareTick(double frameMs, const LARGE_INTEGER &now, const LARGE_INTEGER &freq)
{
    static const std::vector<int> s_values = []()
    {
        std::vector<int> v;
        for (const char *p = std::getenv("PS2X_AB_LAG"); p && *p; p = std::strchr(p, ',') ? std::strchr(p, ',') + 1 : nullptr)
            v.push_back(*p == 'p' ? 100 + std::atoi(p + 1) : std::atoi(p));
        return v;
    }();
    if (s_values.empty())
        return;
    static size_t s_index = 0;
    static LARGE_INTEGER s_start{};
    static bool s_counting = false;
    static unsigned s_frames = 0, s_over50 = 0;
    static double s_ms = 0;
    static uint64_t s_ns0 = 0, s_n0 = 0;
    const double el = static_cast<double>(now.QuadPart - s_start.QuadPart) / static_cast<double>(freq.QuadPart);
    if (s_counting)
    {
        ++s_frames;
        s_ms += frameMs;
        s_over50 += frameMs > 50.0;
    }
    else if (s_start.QuadPart != 0 && el >= 0.5)
    {
        s_counting = true;
        ps2vif1async::pictureTrailTotals(s_ns0, s_n0);
    }
    if (s_start.QuadPart != 0 && el < 3.0)
        return;
    if (s_frames > 0)
    {
        uint64_t ns = 0, n = 0;
        ps2vif1async::pictureTrailTotals(ns, n);
        std::fprintf(stderr, "[ab] %s=%d fps=%.1f behind_ms=%.1f over50=%u\n", s_values[s_index] >= 100 ? "poll" : "lag",
                     s_values[s_index] % 100, 1000.0 * s_frames / s_ms,
                     n > s_n0 ? static_cast<double>(ns - s_ns0) * 1e-6 / static_cast<double>(n - s_n0) : 0.0, s_over50);
        s_index = (s_index + 1u) % s_values.size();
    }
    if (s_values[s_index] >= 100)
        ps2vif1async::setPollDepth(s_values[s_index] - 100);
    else
        ps2vif1async::setLagDepth(s_values[s_index]);
    s_start = now;
    s_counting = false;
    s_frames = s_over50 = 0;
    s_ms = 0;
}

// Frame pacing: a game frame = a step of CTimer::m_FrameCounter (0x66C1B8); the host time between steps is the
// game's frame time. Every 5 s prints [pacing] game_fps, avg/sd/max frame ms and frames over 50/100 ms (stutter).
static void pacingTick(const uint8_t *rdram)
{
    static LARGE_INTEGER s_freq{}, s_last{}, s_report{};
    static uint32_t s_frames = 0, s_over50 = 0, s_over100 = 0;
    static double s_sum = 0, s_sumSq = 0, s_max = 0;
    static uint32_t s_lastCounter = 0;
    uint32_t counter = 0;
    std::memcpy(&counter, rdram + 0x66C1B8u, sizeof(counter));
    if (counter == s_lastCounter)
        return;
    s_lastCounter = counter;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (s_freq.QuadPart == 0)
    {
        QueryPerformanceFrequency(&s_freq);
        s_last = s_report = now;
        return;
    }
    const double ms = 1000.0 * static_cast<double>(now.QuadPart - s_last.QuadPart) / static_cast<double>(s_freq.QuadPart);
    s_last = now;
    ++s_frames;
    s_sum += ms;
    s_sumSq += ms * ms;
    s_max = std::max(s_max, ms);
    s_over50 += ms > 50.0;
    s_over100 += ms > 100.0;
    lagCompareTick(ms, now, s_freq);
    const double el = static_cast<double>(now.QuadPart - s_report.QuadPart) / static_cast<double>(s_freq.QuadPart);
    if (el >= 5.0)
    {
        const double avg = s_sum / s_frames;
        const double sd = std::sqrt(std::max(0.0, s_sumSq / s_frames - avg * avg));
        std::fprintf(stderr, "[pacing] game_fps=%.1f frame_ms avg=%.1f sd=%.1f max=%.1f over50=%u over100=%u\n",
                     s_frames / el, avg, sd, s_max, s_over50, s_over100);
        s_report = now;
        s_frames = s_over50 = s_over100 = 0;
        s_sum = s_sumSq = s_max = 0;
    }
}

void gtaSamplerTick(const void *const *functionTable, const uint8_t *rdram)
{
    rdocTick();
    pacingTick(rdram);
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

// Not part of the sampler; here because this file is compiled straight into the exe. A laptop with two graphics chips
// runs an unknown program on the slow one unless the exe exports these (NVIDIA Optimus, AMD switchable graphics).
extern "C"
{
    __declspec(dllexport) DWORD NvOptimusEnablement = 1;
    __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
