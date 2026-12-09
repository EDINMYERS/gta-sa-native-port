// gs_gpu_compare: replays a PCSX2 (2.x) GS dump through the CPU backend and the GPU (OpenGL) backend, and
// reports for every vsync the difference between the two displayed frames (PSNR, share of pixels that differ)
// and the time each backend needed for the frame. A third pass with a backend that draws nothing measures
// the frontend (GIF parsing and primitive setup) alone.
//
// Usage: ps2_gs_gpu_compare <dump.gs (decompressed)> <out_prefix>
// Writes <out_prefix>_vsN.png: CPU | GPU | |difference| x4, side by side.
// Options (environment):
//   PS2X_REPLAY_LOOPS=N    passes per backend (default 3); timing uses passes after the first
//   PS2X_REPLAY_THREADS=N  CPU raster participants (default 1, as ps2_gs_dump_replay; 0 = runtime default)
//   PS2X_REPLAY_NOPNG=1    no images
// Dump layout: see gs_dump_replay.cpp.
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_gpu_backend.h"

#include <algorithm>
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
        std::vector<uint8_t> rgb;
        uint32_t w = 0, h = 0;
    };

    // Draws nothing: what is left is the frontend's own cost.
    class NullBackend final : public GSRasterBackend
    {
    public:
        void Initialize(uint8_t *, uint32_t) override {}
        void Reset() override {}
        void Submit(const GSPrimitiveBatch &) override {}
        void LoadClut(const GSTex0Reg &, const GSTexClutReg &) override {}
        void BeginTransfer(const GSTransferCommand &) override {}
        void UploadImage(const uint8_t *, uint32_t) override {}
        void Flush() override {}
        void TextureFlush() override {}
        void Sync(GSSyncReason) override {}
        PresentationFrame Present(const GSPresentationRequest &) override { return {}; }
        bool ClearFramebuffer(const GSContext &, uint32_t) override { return false; }
        uint32_t ConsumeLocalToHostBytes(uint8_t *, uint32_t) override { return 0u; }
        uint32_t ReadVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) const override { return 0u; }
        void WriteVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
        void SnapshotVram(std::vector<uint8_t> &out) const override { out.clear(); }
        GSTransferSnapshot GetTransferSnapshot() const override { return {}; }
    };

    enum class Kind
    {
        Null,
        Cpu,
        Gpu
    };

    struct Run
    {
        std::vector<Frame> frames;    // first pass, one per vsync
        std::vector<double> frameMs;  // warm passes
        GSGpuBackend::Stats gpuStats{};
        bool ok = true;
    };

    Frame toFrame(const PresentationFrame &pf)
    {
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

    Run replay(Kind kind, const std::vector<uint8_t> &b, size_t memOff, size_t regsOff, const uint8_t *st, int loops, uint32_t threads)
    {
        Run run;
        for (int loop = 0; loop < loops; ++loop)
        {
            std::vector<uint8_t> vram(b.begin() + memOff, b.begin() + memOff + kVramSize);
            PrivRegs priv;
            priv.load(b.data() + regsOff);
            GSRasterBackend *backend = nullptr;
            GSGpuBackend *gpu = nullptr;
            GSCpuBackend *cpu = nullptr;
            std::unique_ptr<GSRasterBackend> owner;
            if (kind == Kind::Gpu)
            {
                auto g = GSGpuBackend::Create();
                if (!g)
                {
                    run.ok = false;
                    return run;
                }
                gpu = g.get();
                owner = std::move(g);
            }
            else if (kind == Kind::Cpu)
            {
                auto c = std::make_unique<GSCpuBackend>();
                c->SetRasterThreads(threads);
                cpu = c.get();
                owner = std::move(c);
            }
            else
                owner = std::make_unique<NullBackend>();
            backend = owner.get();
            GS gs;
            gs.setRasterBackend(std::move(owner));
            gs.init(vram.data(), kVramSize, nullptr);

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
                gs.writeRegister(uint8_t(GS_REG_TEX0_1 + c), u64at(base + 1) & ~(7ull << 61));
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
            if (gpu)
                gpu->WaitIdle();

            auto finish = [&]()
            {
                if (gpu)
                    gpu->WaitIdle();
                else
                    backend->Flush();
            };
            auto present = [&]() -> Frame
            {
                GSPresentationRequest req{};
                req.pmode = priv.pmode;
                req.smode2 = priv.smode2;
                req.dispfb1 = priv.dispfb1;
                req.display1 = priv.display1;
                req.dispfb2 = priv.dispfb2;
                req.display2 = priv.display2;
                req.bgcolor = priv.bgcolor;
                return toFrame(backend->Present(req));
            };

            GifSplitter paths[5];
            size_t p = regsOff + 8192u;
            auto frameStart = std::chrono::steady_clock::now();
            while (p < b.size())
            {
                const uint8_t id = b[p];
                if (id == 0)
                {
                    const uint8_t path = b[p + 1];
                    const uint32_t size = rd32(b, p + 2);
                    paths[std::min<uint32_t>(path, 4u)].push(b.data() + p + 6, size, [&](const uint8_t *d, uint32_t n)
                                                             { gs.processGIFPacket(d, n); });
                    p += 6u + size;
                }
                else if (id == 1)
                {
                    finish();
                    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStart).count();
                    if (loop > 0 || loops == 1)
                        run.frameMs.push_back(ms);
                    if (loop == 0 && kind != Kind::Null)
                        run.frames.push_back(present());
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
                    run.ok = false;
                    return run;
                }
            }
            finish();
            if (loop == 0 && kind != Kind::Null && run.frames.empty())
                run.frames.push_back(present());
            if (gpu && loop == loops - 1)
                run.gpuStats = gpu->GetStats();
            (void)cpu;
        }
        return run;
    }

    struct Stat
    {
        double mean = 0, median = 0, min = 0;
    };
    Stat stats(std::vector<double> v)
    {
        Stat s;
        if (v.empty())
            return s;
        std::sort(v.begin(), v.end());
        double sum = 0;
        for (double x : v)
            sum += x;
        s.mean = sum / double(v.size());
        s.median = v[v.size() / 2];
        s.min = v.front();
        return s;
    }
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::cerr << "usage: ps2_gs_gpu_compare <dump.gs> <out_prefix>\n";
        return 2;
    }
    initCrc();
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
    const uint32_t stateSize = rd32(b, hdr + 4);
    const size_t state = hdr + headerSize;
    const size_t memOff = state + stateSize - kVramSize - 84u;
    const size_t regsOff = state + stateSize;
    const uint8_t *st = b.data() + state;

    const char *loopsEnv = std::getenv("PS2X_REPLAY_LOOPS");
    const int loops = loopsEnv ? std::max(1, std::atoi(loopsEnv)) : 3;
    const char *threadsEnv = std::getenv("PS2X_REPLAY_THREADS");
    const uint32_t threads = threadsEnv ? uint32_t(std::max(0, std::atoi(threadsEnv))) : 1u;
    const bool noPng = std::getenv("PS2X_REPLAY_NOPNG") != nullptr;

    const Run nul = replay(Kind::Null, b, memOff, regsOff, st, loops, threads);
    const Run cpu = replay(Kind::Cpu, b, memOff, regsOff, st, loops, threads);
    const Run gpu = replay(Kind::Gpu, b, memOff, regsOff, st, loops, threads);
    if (!gpu.ok || !cpu.ok)
    {
        std::cerr << "replay failed\n";
        return 1;
    }

    const size_t n = std::min(cpu.frames.size(), gpu.frames.size());
    double worstPsnr = 1e9;
    for (size_t i = 0; i < n; ++i)
    {
        const Frame &a = cpu.frames[i];
        const Frame &g = gpu.frames[i];
        if (a.w != g.w || a.h != g.h || a.w == 0)
        {
            std::printf("vsync %zu: size mismatch cpu %ux%u gpu %ux%u\n", i, a.w, a.h, g.w, g.h);
            continue;
        }
        double se = 0;
        uint64_t any = 0, big = 0;
        std::vector<uint8_t> side(size_t(a.w) * 3 * a.h * 3);
        for (uint32_t y = 0; y < a.h; ++y)
            for (uint32_t x = 0; x < a.w; ++x)
            {
                int worst = 0;
                for (int c = 0; c < 3; ++c)
                {
                    const size_t k = (size_t(y) * a.w + x) * 3 + c;
                    const int d = std::abs(int(a.rgb[k]) - int(g.rgb[k]));
                    se += double(d) * d;
                    worst = std::max(worst, d);
                    const size_t row = size_t(y) * a.w * 3 * 3;
                    side[row + size_t(x) * 3 + c] = a.rgb[k];
                    side[row + size_t(a.w + x) * 3 + c] = g.rgb[k];
                    side[row + size_t(2 * a.w + x) * 3 + c] = uint8_t(std::min(255, d * 4));
                }
                any += worst > 0 ? 1 : 0;
                big += worst > 16 ? 1 : 0;
            }
        const double px = double(a.w) * a.h;
        const double mse = se / (px * 3.0);
        const double psnr = mse > 0 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 99.0;
        worstPsnr = std::min(worstPsnr, psnr);
        std::printf("vsync %zu (%ux%u): PSNR %.2f dB, pixels differing %.2f%%, by more than 16: %.2f%%\n", i, a.w, a.h, psnr,
                    100.0 * double(any) / px, 100.0 * double(big) / px);
        if (!noPng)
            writePng(out + "_vs" + std::to_string(i) + ".png", side, a.w * 3, a.h);
    }
    const Stat sn = stats(nul.frameMs), sc = stats(cpu.frameMs), sg = stats(gpu.frameMs);
    std::printf("frames compared: %zu, worst PSNR %.2f dB\n", n, n ? worstPsnr : 0.0);
    std::printf("ms/frame over %zu warm frames  (mean / median / min)\n", sc.mean > 0 ? cpu.frameMs.size() : size_t(0));
    std::printf("  frontend only (null backend): %8.3f %8.3f %8.3f\n", sn.mean, sn.median, sn.min);
    std::printf("  CPU backend (threads=%u):      %8.3f %8.3f %8.3f\n", threads, sc.mean, sc.median, sc.min);
    std::printf("  GPU backend (OpenGL):          %8.3f %8.3f %8.3f\n", sg.mean, sg.median, sg.min);
    const auto &gs = gpu.gpuStats;
    std::printf("GPU last pass: %llu prims, %llu draw calls, %llu kicks, %llu RT flushes, %llu RT loads, %llu CLUT loads, "
                "%llu pages up, %llu pages down, %llu approximated blends/overlaps\n",
                (unsigned long long)gs.primitives, (unsigned long long)gs.drawCalls, (unsigned long long)gs.kicks,
                (unsigned long long)gs.rtFlushes, (unsigned long long)gs.rtLoads, (unsigned long long)gs.clutLoads,
                (unsigned long long)gs.pagesUploaded, (unsigned long long)gs.pagesDownloaded,
                (unsigned long long)gs.unsupportedBlends);
    return 0;
}
