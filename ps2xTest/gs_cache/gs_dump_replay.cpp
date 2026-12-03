// gs_dump_replay: replays a PCSX2 (2.x) GS dump through the CPU GS backend and compares the displayed
// frame with the screenshot PCSX2 stored in the dump.
//
// Usage: ps2_gs_dump_replay <dump.gs (decompressed)> <out_prefix>
// Writes <out_prefix>_ref.png (PCSX2 screenshot), <out_prefix>_init.png (our PCRTC read-out of the dumped
// memory, before any packet), <out_prefix>_vsN.png (our frame at each recorded vsync) and
// <out_prefix>_diff*.png (absolute difference x4), and prints per-channel statistics.
//
// Dump layout (PCSX2 GSDumpBase, new format):
//   u32 0xFFFFFFFF, u32 header_size, GSDumpHeader{state_version, state_size, serial_offset, serial_size, crc,
//   screenshot_width, screenshot_height, screenshot_offset, screenshot_size} + serial + RGBA screenshot,
//   then the GSState freeze (state_size bytes), then GSPrivRegSet (8 KiB), then packets:
//   0 Transfer{u8 path, u32 size, data}, 1 VSync{u8 field}, 2 ReadFIFO2{u32 size}, 3 Registers{8 KiB}.
// GSState freeze (version 9): u32 version, 15 env u64s, 2 x 12 context u64s, RGBAQ/ST/UV/XYZ/FOG/obsolete u64s,
// transfer state, 4 MiB local memory, 4 x (GIFTag + u32 reg) path state, f32 Q. Local memory is located from
// the end: state_size - 4 MiB - 84.
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gs_psmct32.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <mmsystem.h>
#include <tlhelp32.h>
#include <atomic>
#include <map>
#include <thread>
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "winmm.lib")
namespace
{
    // PS2X_REPLAY_PROFILE=1: samples every thread's instruction pointer each millisecond and prints the
    // hottest functions and source lines at exit (needs a PDB: build with /Zi and link with /DEBUG).
    class SamplingProfiler
    {
    public:
        void start()
        {
            m_thread = std::thread([this]() { run(); });
        }
        ~SamplingProfiler()
        {
            if (!m_thread.joinable())
                return;
            m_stop = true;
            m_thread.join();
            report();
        }

    private:
        void run()
        {
            const DWORD self = GetCurrentThreadId();
            const DWORD pid = GetCurrentProcessId();
            timeBeginPeriod(1);
            std::map<DWORD, HANDLE> threads;
            for (uint32_t round = 0; !m_stop; ++round)
            {
                if (round % 64u == 0u)
                {
                    // Raster workers start later than the profiler; the thread list is refreshed now and then.
                    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                    THREADENTRY32 te{};
                    te.dwSize = sizeof(te);
                    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
                        if (te.th32OwnerProcessID == pid && te.th32ThreadID != self && !threads.count(te.th32ThreadID))
                            if (HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID))
                                threads[te.th32ThreadID] = t;
                    CloseHandle(snap);
                }
                for (const auto &[id, t] : threads)
                {
                    if (SuspendThread(t) == DWORD(-1))
                        continue;
                    CONTEXT ctx{};
                    ctx.ContextFlags = CONTEXT_CONTROL;
                    if (GetThreadContext(t, &ctx))
                        ++m_samples[ctx.Rip];
                    ResumeThread(t);
                }
                Sleep(1);
            }
            for (const auto &[id, t] : threads)
                CloseHandle(t);
            timeEndPeriod(1);
        }
        void report()
        {
            HANDLE process = GetCurrentProcess();
            SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
            SymInitialize(process, nullptr, TRUE);
            std::map<std::string, uint64_t> functions, lines;
            uint64_t total = 0, idle = 0;
            for (const auto &[address, count] : m_samples)
            {
                alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512];
                SYMBOL_INFO *symbol = reinterpret_cast<SYMBOL_INFO *>(buffer);
                symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
                symbol->MaxNameLen = 511;
                DWORD64 displacement = 0;
                std::string name = SymFromAddr(process, address, &displacement, symbol) ? symbol->Name : "?";
                char module[MAX_PATH] = "?";
                HMODULE handle = nullptr;
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCSTR>(address), &handle))
                    GetModuleFileNameA(handle, module, MAX_PATH);
                const std::string mod = module;
                if (mod.find("ntdll") != std::string::npos || mod.find("KERNEL") != std::string::npos ||
                    mod.find("kernel") != std::string::npos)
                {
                    idle += count;
                    continue;
                }
                total += count;
                functions[name] += count;
                IMAGEHLP_LINE64 line{};
                line.SizeOfStruct = sizeof(line);
                DWORD lineDisplacement = 0;
                if (SymGetLineFromAddr64(process, address, &lineDisplacement, &line))
                {
                    std::string file = line.FileName;
                    file = file.substr(file.find_last_of("/\\") + 1);
                    lines[file + ":" + std::to_string(line.LineNumber)] += count;
                }
            }
            auto top = [&](const std::map<std::string, uint64_t> &m, size_t n, const char *title)
            {
                std::vector<std::pair<uint64_t, std::string>> v;
                for (const auto &[k, c] : m)
                    v.push_back({c, k});
                std::sort(v.rbegin(), v.rend());
                std::fprintf(stderr, "[profile] %s (%llu busy samples, %llu in system/wait code):\n", title,
                             (unsigned long long)total, (unsigned long long)idle);
                for (size_t i = 0; i < std::min(n, v.size()); ++i)
                    std::fprintf(stderr, "[profile] %6.2f%% %s\n", 100.0 * double(v[i].first) / double(total ? total : 1), v[i].second.c_str());
            };
            top(functions, 25, "functions");
            top(lines, 60, "source lines");
        }

        std::thread m_thread;
        std::atomic<bool> m_stop{false};
        std::map<DWORD64, uint64_t> m_samples;
    };
}
#endif

// Defined in gs_cpu_backend.cpp: prints PS2X_GS_STATS counters since the previous report.
void ps2xGsStatsReportNow();

namespace
{
    constexpr uint32_t kVramSize = 4u * 1024u * 1024u;

    uint32_t rd32(const std::vector<uint8_t> &b, size_t o)
    {
        uint32_t v;
        std::memcpy(&v, b.data() + o, 4);
        return v;
    }
    uint64_t rd64(const uint8_t *p)
    {
        uint64_t v;
        std::memcpy(&v, p, 8);
        return v;
    }

    // ---- minimal PNG writer (stored deflate blocks) ----
    uint32_t crcTable[256];
    void initCrc()
    {
        for (uint32_t n = 0; n < 256; ++n)
        {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crcTable[n] = c;
        }
    }
    uint32_t crc(const uint8_t *d, size_t n, uint32_t c = 0xFFFFFFFFu)
    {
        for (size_t i = 0; i < n; ++i)
            c = crcTable[(c ^ d[i]) & 0xFF] ^ (c >> 8);
        return c;
    }
    void be32(std::vector<uint8_t> &o, uint32_t v)
    {
        o.push_back(uint8_t(v >> 24));
        o.push_back(uint8_t(v >> 16));
        o.push_back(uint8_t(v >> 8));
        o.push_back(uint8_t(v));
    }
    void chunk(std::vector<uint8_t> &png, const char *type, const std::vector<uint8_t> &data)
    {
        be32(png, uint32_t(data.size()));
        std::vector<uint8_t> td(type, type + 4);
        td.insert(td.end(), data.begin(), data.end());
        png.insert(png.end(), td.begin(), td.end());
        be32(png, crc(td.data(), td.size()) ^ 0xFFFFFFFFu);
    }
    // rgb: width*height*3
    bool writePng(const std::string &path, const std::vector<uint8_t> &rgb, uint32_t w, uint32_t h)
    {
        std::vector<uint8_t> raw;
        raw.reserve(size_t(h) * (w * 3 + 1));
        for (uint32_t y = 0; y < h; ++y)
        {
            raw.push_back(0);
            raw.insert(raw.end(), rgb.begin() + size_t(y) * w * 3, rgb.begin() + size_t(y + 1) * w * 3);
        }
        std::vector<uint8_t> z{0x78, 0x01};
        uint32_t a = 1, b = 0;
        for (uint8_t c : raw)
        {
            a = (a + c) % 65521u;
            b = (b + a) % 65521u;
        }
        for (size_t off = 0; off < raw.size() || off == 0;)
        {
            const size_t n = std::min<size_t>(65535, raw.size() - off);
            const bool last = off + n >= raw.size();
            z.push_back(last ? 1 : 0);
            z.push_back(uint8_t(n));
            z.push_back(uint8_t(n >> 8));
            z.push_back(uint8_t(~n));
            z.push_back(uint8_t(~n >> 8));
            z.insert(z.end(), raw.begin() + off, raw.begin() + off + n);
            off += n;
            if (last)
                break;
        }
        be32(z, (b << 16) | a);
        std::vector<uint8_t> png{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        std::vector<uint8_t> ihdr;
        be32(ihdr, w);
        be32(ihdr, h);
        ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});
        chunk(png, "IHDR", ihdr);
        chunk(png, "IDAT", z);
        chunk(png, "IEND", {});
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char *>(png.data()), std::streamsize(png.size()));
        return bool(f);
    }

    struct PrivRegs
    {
        uint64_t pmode = 0, smode2 = 0, dispfb1 = 0, display1 = 0, dispfb2 = 0, display2 = 0, bgcolor = 0;
        void load(const uint8_t *p)
        {
            pmode = rd64(p + 0x00);
            smode2 = rd64(p + 0x20);
            dispfb1 = rd64(p + 0x70);
            display1 = rd64(p + 0x80);
            dispfb2 = rd64(p + 0x90);
            display2 = rd64(p + 0xA0);
            bgcolor = rd64(p + 0xE0);
        }
    };

    // Splits one GIF path's byte stream into whole GIF packets (tag + data).
    struct GifSplitter
    {
        std::vector<uint8_t> buf;
        template <typename F>
        void push(const uint8_t *d, size_t n, F &&feed)
        {
            buf.insert(buf.end(), d, d + n);
            size_t off = 0;
            while (buf.size() - off >= 16)
            {
                const uint64_t lo = rd64(buf.data() + off);
                const uint64_t hi = rd64(buf.data() + off + 8);
                (void)hi;
                const uint32_t nloop = uint32_t(lo & 0x7FFF);
                const uint32_t flg = uint32_t((lo >> 58) & 3);
                uint32_t nreg = uint32_t((lo >> 60) & 0xF);
                if (nreg == 0)
                    nreg = 16;
                size_t data = 0;
                if (flg == 0)
                    data = size_t(nloop) * nreg * 16;
                else if (flg == 1)
                    data = (size_t(nloop) * nreg * 8 + 15) & ~size_t(15);
                else
                    data = size_t(nloop) * 16;
                if (buf.size() - off < 16 + data)
                    break;
                feed(buf.data() + off, uint32_t(16 + data));
                off += 16 + data;
            }
            buf.erase(buf.begin(), buf.begin() + off);
        }
    };

    struct Frame
    {
        std::vector<uint8_t> rgb; // 640 x h
        uint32_t w = 0, h = 0;
    };

    Frame present(GSCpuBackend &backend, const PrivRegs &r)
    {
        GSPresentationRequest req{};
        req.pmode = r.pmode;
        req.smode2 = r.smode2;
        req.dispfb1 = r.dispfb1;
        req.display1 = r.display1;
        req.dispfb2 = r.dispfb2;
        req.display2 = r.display2;
        req.bgcolor = r.bgcolor;
        backend.Flush();
        PresentationFrame pf = backend.Present(req);
        Frame f;
        f.w = pf.width;
        f.h = pf.height;
        f.rgb.resize(size_t(f.w) * f.h * 3);
        for (uint32_t y = 0; y < f.h; ++y)
            for (uint32_t x = 0; x < f.w; ++x)
                for (int c = 0; c < 3; ++c)
                    f.rgb[(size_t(y) * f.w + x) * 3 + c] = pf.pixels[(size_t(y) * 640u + x) * 4 + c];
        return f;
    }

    // Nearest resample to the reference size, then per-channel stats and a x4 difference image.
    void compare(const Frame &ours, const std::vector<uint8_t> &ref, uint32_t rw, uint32_t rh, const std::string &diffPath,
                 const char *label)
    {
        if (ours.w == 0 || ours.h == 0)
        {
            std::cout << label << ": no frame\n";
            return;
        }
        if (ref.empty() || rw == 0 || rh == 0)
        {
            // Our own dumps carry no screenshot: report the frame's channel means only.
            double sum[3]{};
            uint64_t greenZero = 0;
            for (size_t i = 0; i < size_t(ours.w) * ours.h; ++i)
            {
                for (int c = 0; c < 3; ++c)
                    sum[c] += ours.rgb[i * 3 + c];
                greenZero += ours.rgb[i * 3 + 1] == 0 ? 1u : 0u;
            }
            const double n = double(ours.w) * ours.h;
            std::printf("%s: %ux%u mean RGB=(%.1f %.1f %.1f) G==0: %.1f%%\n", label, ours.w, ours.h, sum[0] / n, sum[1] / n,
                        sum[2] / n, 100.0 * double(greenZero) / n);
            return;
        }
        std::vector<uint8_t> diff(size_t(rw) * rh * 3);
        double sumO[3]{}, sumR[3]{}, sumAbs[3]{};
        uint64_t big = 0;
        for (uint32_t y = 0; y < rh; ++y)
        {
            const uint32_t sy = std::min(ours.h - 1, uint32_t(uint64_t(y) * ours.h / rh));
            for (uint32_t x = 0; x < rw; ++x)
            {
                const uint32_t sx = std::min(ours.w - 1, uint32_t(uint64_t(x) * ours.w / rw));
                int worst = 0;
                for (int c = 0; c < 3; ++c)
                {
                    const int o = ours.rgb[(size_t(sy) * ours.w + sx) * 3 + c];
                    const int rr = ref[(size_t(y) * rw + x) * 4 + c];
                    sumO[c] += o;
                    sumR[c] += rr;
                    sumAbs[c] += std::abs(o - rr);
                    worst = std::max(worst, std::abs(o - rr));
                    diff[(size_t(y) * rw + x) * 3 + c] = uint8_t(std::min(255, std::abs(o - rr) * 4));
                }
                if (worst > 24)
                    ++big;
            }
        }
        const double n = double(rw) * rh;
        std::printf("%s: mean ours RGB=(%.1f %.1f %.1f) ref RGB=(%.1f %.1f %.1f) mean|diff|=(%.2f %.2f %.2f) pixels>24: %.2f%%\n",
                    label, sumO[0] / n, sumO[1] / n, sumO[2] / n, sumR[0] / n, sumR[1] / n, sumR[2] / n,
                    sumAbs[0] / n, sumAbs[1] / n, sumAbs[2] / n, 100.0 * double(big) / n);
        writePng(diffPath, diff, rw, rh);
    }
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::cerr << "usage: ps2_gs_dump_replay <dump.gs> <out_prefix>\n";
        return 2;
    }
    initCrc();
#if defined(_WIN32)
    SamplingProfiler profiler;
    if (std::getenv("PS2X_REPLAY_PROFILE"))
        profiler.start();
#endif
    std::ifstream in(argv[1], std::ios::binary);
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string out = argv[2];
    if (b.size() < 64 || rd32(b, 0) != 0xFFFFFFFFu)
    {
        std::cerr << "not a new-format GS dump (decompress .zst first)\n";
        return 1;
    }
    const uint32_t headerSize = rd32(b, 4);
    const size_t hdr = 8;
    const uint32_t stateVersion = rd32(b, hdr + 0);
    const uint32_t stateSize = rd32(b, hdr + 4);
    const uint32_t serialOff = rd32(b, hdr + 8), serialSize = rd32(b, hdr + 12);
    const uint32_t shotW = rd32(b, hdr + 20), shotH = rd32(b, hdr + 24);
    const uint32_t shotOff = rd32(b, hdr + 28), shotSize = rd32(b, hdr + 32);
    const std::string serial(reinterpret_cast<const char *>(b.data() + hdr + serialOff), serialSize);
    std::printf("dump: serial=%s state v%u size=%u screenshot %ux%u\n", serial.c_str(), stateVersion, stateSize, shotW, shotH);

    std::vector<uint8_t> ref(b.begin() + hdr + shotOff, b.begin() + hdr + shotOff + shotSize);
    if (shotSize != 0 && shotW != 0 && shotH != 0)
    {
        std::vector<uint8_t> rgb(size_t(shotW) * shotH * 3);
        for (size_t i = 0; i < size_t(shotW) * shotH; ++i)
            for (int c = 0; c < 3; ++c)
                rgb[i * 3 + c] = ref[i * 4 + c];
        writePng(out + "_ref.png", rgb, shotW, shotH);
    }

    const size_t state = hdr + headerSize;
    const uint8_t *st = b.data() + state;
    if (rd32(b, state) != 9u)
        std::cerr << "warning: GSState freeze version " << rd32(b, state) << " (expected 9)\n";
    const size_t memOff = state + stateSize - kVramSize - 84u;
    const size_t regsOff = state + stateSize;
    PrivRegs priv;
    priv.load(b.data() + regsOff);
    std::printf("PMODE=%llx SMODE2=%llx DISPFB1=%llx DISPLAY1=%llx DISPFB2=%llx DISPLAY2=%llx BGCOLOR=%llx\n",
                (unsigned long long)priv.pmode, (unsigned long long)priv.smode2, (unsigned long long)priv.dispfb1,
                (unsigned long long)priv.display1, (unsigned long long)priv.dispfb2, (unsigned long long)priv.display2,
                (unsigned long long)priv.bgcolor);

    // Timing and identity options (all optional):
    //   PS2X_REPLAY_THREADS=N  raster participants (default 1; 0 = the runtime default, all cores but two)
    //   PS2X_REPLAY_LOOPS=N    replay the dump N times from the dumped state; the first pass writes images
    //   PS2X_REPLAY_NOPNG=1    skip images and screenshot comparisons
    // Every pass prints a 64-bit hash of all 4 MiB of local memory at each vsync and at the end, so two builds
    // or settings can be checked for bit-identical output, and the GS time per frame (packets + flush).
    const char *threadsEnv = std::getenv("PS2X_REPLAY_THREADS");
    const uint32_t threads = threadsEnv ? uint32_t(std::max(0, std::atoi(threadsEnv))) : 1u;
    const char *loopsEnv = std::getenv("PS2X_REPLAY_LOOPS");
    const int loops = loopsEnv ? std::max(1, std::atoi(loopsEnv)) : 1;
    const bool noPng = std::getenv("PS2X_REPLAY_NOPNG") != nullptr;
    const PrivRegs dumpedPriv = priv;
    auto hashVram = [](const std::vector<uint8_t> &mem)
    {
        uint64_t h = 0xcbf29ce484222325ull;
        for (size_t i = 0; i < mem.size(); i += 8)
        {
            uint64_t v;
            std::memcpy(&v, mem.data() + i, 8);
            h = (h ^ v) * 0x100000001b3ull;
            h ^= h >> 29;
        }
        return h;
    };
    std::vector<double> frameMs;
    std::vector<uint8_t> vram;
    for (int loop = 0; loop < loops; ++loop)
    {
    const bool images = loop == 0 && !noPng;
    vram.assign(b.begin() + memOff, b.begin() + memOff + kVramSize);
    priv = dumpedPriv;
    auto backendOwner = std::make_unique<GSCpuBackend>();
    GSCpuBackend *backend = backendOwner.get();
    backend->SetRasterThreads(threads);
    GS gs;
    gs.setRasterBackend(std::move(backendOwner));
    gs.init(vram.data(), kVramSize, nullptr);

    // GS register state from the freeze.
    auto u64at = [&](uint32_t index) { return rd64(st + 4 + index * 8); };
    gs.writeRegister(GS_REG_PRMODECONT, u64at(1));
    gs.writeRegister(GS_REG_TEXCLUT, u64at(2));
    gs.writeRegister(GS_REG_SCANMSK, u64at(3));
    gs.writeRegister(GS_REG_TEXA, u64at(4));
    gs.writeRegister(GS_REG_FOGCOL, u64at(5));
    gs.writeRegister(GS_REG_DIMX, u64at(6));
    gs.writeRegister(GS_REG_DTHE, u64at(7));
    gs.writeRegister(GS_REG_COLCLAMP, u64at(8));
    gs.writeRegister(GS_REG_PABE, u64at(9));
    gs.writeRegister(GS_REG_BITBLTBUF, u64at(10));
    for (uint32_t c = 0; c < 2; ++c)
    {
        const uint32_t base = 15u + c * 12u;
        gs.writeRegister(uint8_t(GS_REG_XYOFFSET_1 + c), u64at(base + 0));
        gs.writeRegister(uint8_t(GS_REG_TEX0_1 + c), u64at(base + 1) & ~(7ull << 61)); // no CLUT reload
        gs.writeRegister(uint8_t(GS_REG_TEX1_1 + c), u64at(base + 2));
        gs.writeRegister(uint8_t(GS_REG_CLAMP_1 + c), u64at(base + 3));
        gs.writeRegister(uint8_t(GS_REG_MIPTBP1_1 + c), u64at(base + 4));
        gs.writeRegister(uint8_t(GS_REG_MIPTBP2_1 + c), u64at(base + 5));
        gs.writeRegister(uint8_t(GS_REG_SCISSOR_1 + c), u64at(base + 6));
        gs.writeRegister(uint8_t(GS_REG_ALPHA_1 + c), u64at(base + 7));
        gs.writeRegister(uint8_t(GS_REG_TEST_1 + c), u64at(base + 8));
        gs.writeRegister(uint8_t(GS_REG_FBA_1 + c), u64at(base + 9));
        gs.writeRegister(uint8_t(GS_REG_FRAME_1 + c), u64at(base + 10));
        gs.writeRegister(uint8_t(GS_REG_ZBUF_1 + c), u64at(base + 11));
    }
    gs.writeRegister(GS_REG_PRIM, u64at(0));
    gs.writeRegister(GS_REG_RGBAQ, u64at(39));
    gs.writeRegister(GS_REG_ST, u64at(40));
    gs.writeRegister(GS_REG_UV, u64at(41));

    if (images)
    {
        const Frame init = present(*backend, priv);
        writePng(out + "_init.png", init.rgb, init.w, init.h);
        compare(init, ref, shotW, shotH, out + "_diff_init.png", "init (dumped memory, PCRTC only)");
    }

    uint32_t packetIndex = 0; // GIF packets fed so far in this pass
    uint32_t tracePath = 2;   // dump path byte of the transfer being fed: 0/3 PATH1, 1 PATH2, 2 PATH3
    static FILE *trace = std::getenv("PS2X_REPLAY_TRACE") ? std::fopen(std::getenv("PS2X_REPLAY_TRACE"), "w") : nullptr;
    auto traceAd = [&](const uint8_t *d, uint32_t n)
    {
        // A+D (PACKED, REGS=0xE) register writes, for reading a frame's draw setup.
        if (!trace || loop != 0)
            return;
        std::fprintf(trace, "pkt %u path %u\n", packetIndex, tracePath);
        const uint64_t lo = rd64(d), hi = rd64(d + 8);
        const uint32_t nloop = uint32_t(lo & 0x7FFF), flg = uint32_t((lo >> 58) & 3);
        uint32_t nreg = uint32_t((lo >> 60) & 0xF);
        if (nreg == 0)
            nreg = 16;
        // GIF tag: PRE (bit 46) loads PRIM from bits 47-57 before the data.
        std::fprintf(trace, "tag flg=%u nloop=%u pre=%u prim=%03x nreg=%u regs=%016llx\n", flg, nloop, unsigned((lo >> 46) & 1),
                     unsigned((lo >> 47) & 0x7FF), nreg, (unsigned long long)hi);
        if (flg == 2)
        {
            // IMAGE payload: FNV-1a hash, so uploads can be matched between dumps.
            uint64_t h = 0xcbf29ce484222325ull;
            for (uint32_t i = 16; i < n; ++i)
                h = (h ^ d[i]) * 0x100000001b3ull;
            std::fprintf(trace, "img bytes=%u hash=%016llx\n", n - 16u, (unsigned long long)h);
            // PS2X_REPLAY_IMGDIR=dir: also save each IMAGE payload as <dir>/<hash>.bin.
            if (const char *dir = std::getenv("PS2X_REPLAY_IMGDIR"))
            {
                char name[64];
                std::snprintf(name, sizeof name, "/%016llx.bin", (unsigned long long)h);
                std::ofstream(std::string(dir) + name, std::ios::binary).write(reinterpret_cast<const char *>(d + 16), n - 16u);
            }
        }
        if (flg != 0)
            return;
        for (uint32_t i = 0; i < nloop * nreg && 16 + i * 16 + 16 <= n; ++i)
        {
            const uint32_t desc = uint32_t((hi >> ((i % nreg) * 4)) & 0xF);
            const uint8_t *q = d + 16 + i * 16;
            if (desc == 0xE)
                std::fprintf(trace, "ad %02x %016llx\n", unsigned(q[8]), (unsigned long long)rd64(q));
            else
                std::fprintf(trace, "pk %x %016llx %016llx\n", desc, (unsigned long long)rd64(q), (unsigned long long)rd64(q + 8));
        }
    };
    // PS2X_REPLAY_SNAP=fbp,fbw,every[,first,last]: write the CT32 buffer at FBP (hex, in 2048-word units; 640x448)
    // as a PNG after every `every` GIF packets of the first pass (packet counts first..last), to see a frame being built.
    uint32_t snapFbp = 0, snapFbw = 10, snapEvery = 0, snapFirst = 0, snapLast = ~0u;
    if (const char *snapEnv = std::getenv("PS2X_REPLAY_SNAP"))
        std::sscanf(snapEnv, "%x,%u,%u,%u,%u", &snapFbp, &snapFbw, &snapEvery, &snapFirst, &snapLast);
    auto snapshot = [&]()
    {
        if (snapEvery == 0 || !images || (packetIndex % snapEvery) != 0 || packetIndex < snapFirst || packetIndex > snapLast)
            return;
        backend->Flush();
        std::vector<uint8_t> rgb(640u * 448u * 3u);
        for (uint32_t y = 0; y < 448u; ++y)
            for (uint32_t x = 0; x < 640u; ++x)
            {
                const uint32_t a = GSPSMCT32::addrPSMCT32(snapFbp * 32u, snapFbw, x, y) & (kVramSize - 1u);
                for (int c = 0; c < 3; ++c)
                    rgb[(size_t(y) * 640u + x) * 3u + c] = vram[a + c];
            }
        char name[64];
        std::snprintf(name, sizeof name, "_snap%06u.png", packetIndex);
        writePng(out + name, rgb, 640u, 448u);
        if (std::getenv("PS2X_REPLAY_SNAPRAW"))
        {
            // Raw RGB plus the 32-bit Z buffer at PS2X_REPLAY_SNAPRAW (hex ZBP, Z24/Z32 addressing = CT32).
            uint32_t zbp = 0;
            std::sscanf(std::getenv("PS2X_REPLAY_SNAPRAW"), "%x", &zbp);
            std::vector<uint32_t> z(640u * 448u);
            for (uint32_t y = 0; y < 448u; ++y)
                for (uint32_t x = 0; x < 640u; ++x)
                {
                    // Z32/Z24 use the CT32 layout with the block number inside the page XORed with 24.
                    const uint32_t a = (GSPSMCT32::addrPSMCT32(zbp * 32u, snapFbw, x, y) ^ (24u << 8)) & (kVramSize - 1u);
                    std::memcpy(&z[size_t(y) * 640u + x], &vram[a], 4);
                }
            std::ofstream(out + name + ".rgb", std::ios::binary).write(reinterpret_cast<const char *>(rgb.data()), std::streamsize(rgb.size()));
            std::ofstream(out + name + ".z", std::ios::binary).write(reinterpret_cast<const char *>(z.data()), std::streamsize(z.size() * 4));
        }
    };
    GifSplitter paths[5];
    size_t p = regsOff + 8192u;
    uint32_t vsync = 0, transfers = 0;
    Frame last;
    auto frameStart = std::chrono::steady_clock::now();
    while (p < b.size())
    {
        const uint8_t id = b[p];
        if (id == 0)
        {
            const uint8_t path = b[p + 1];
            tracePath = path;
            const uint32_t size = rd32(b, p + 2);
            paths[std::min<uint32_t>(path, 4u)].push(b.data() + p + 6, size, [&](const uint8_t *d, uint32_t n)
                                                     { traceAd(d, n); gs.processGIFPacket(d, n); ++packetIndex; snapshot(); });
            ++transfers;
            p += 6u + size;
        }
        else if (id == 1)
        {
            backend->Flush();
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStart).count();
            frameMs.push_back(ms);
            std::printf("pass %d vsync %u: gs %.3f ms, vram hash %016llx\n", loop, vsync, ms, (unsigned long long)hashVram(vram));
            if (images)
            {
                last = present(*backend, priv);
                writePng(out + "_vs" + std::to_string(vsync) + ".png", last.rgb, last.w, last.h);
                compare(last, ref, shotW, shotH, out + "_diff_vs" + std::to_string(vsync) + ".png", ("vsync " + std::to_string(vsync)).c_str());
            }
            ++vsync;
            p += 2;
            frameStart = std::chrono::steady_clock::now();
        }
        else if (id == 2)
            p += 5;
        else if (id == 3)
        {
            priv.load(b.data() + p + 1);
            p += 1u + 8192u;
        }
        else
        {
            std::cerr << "bad packet id " << int(id) << " at " << p << '\n';
            return 1;
        }
    }
    backend->Flush();
    std::printf("pass %d end: vram hash %016llx\n", loop, (unsigned long long)hashVram(vram));
    if (std::getenv("PS2X_GS_STATS"))
    {
        std::fflush(stdout);
        std::fprintf(stderr, "[gsstats] pass %d (%u vsyncs): rates per second of this pass\n", loop, vsync);
        ps2xGsStatsReportNow();
    }
    if (!images)
        continue;
    std::printf("replayed %u transfers, %u vsyncs; PMODE=%llx DISPFB2=%llx\n", transfers, vsync,
                (unsigned long long)priv.pmode, (unsigned long long)priv.dispfb2);
    if (vsync == 0)
        last = present(*backend, priv);
    {
        GSFrameReg src{};
        uint32_t dest = 0;
        if (gs.getPreferredDisplaySource(src, dest))
            std::printf("runtime display heuristic: preferred source fbp(block)=%u fbw=%u psm=0x%x replaces dest fbp=%u\n", src.fbp, src.fbw, src.psm, dest);
        else
            std::printf("runtime display heuristic: no preferred source\n");
    }
    compare(last, ref, shotW, shotH, out + "_diff_last.png", "replayed (last vsync)");
    }
    if (!frameMs.empty())
    {
        // Frames after the first pass are timed warm; the first pass also pays for page faults and images.
        std::vector<double> warm(frameMs.begin() + (loops > 1 ? frameMs.size() / loops : 0), frameMs.end());
        std::sort(warm.begin(), warm.end());
        double sum = 0.0;
        for (double v : warm)
            sum += v;
        std::printf("gs time per frame over %zu frames (threads=%u): mean %.3f ms, median %.3f ms, min %.3f ms\n", warm.size(),
                    threads, sum / double(warm.size()), warm[warm.size() / 2], warm.front());
    }
    return 0;
}
