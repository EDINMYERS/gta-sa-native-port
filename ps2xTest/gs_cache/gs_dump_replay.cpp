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

#include <algorithm>
#include <array>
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
    std::vector<uint8_t> vram(b.begin() + memOff, b.begin() + memOff + kVramSize);
    const size_t regsOff = state + stateSize;
    PrivRegs priv;
    priv.load(b.data() + regsOff);
    std::printf("PMODE=%llx SMODE2=%llx DISPFB1=%llx DISPLAY1=%llx DISPFB2=%llx DISPLAY2=%llx BGCOLOR=%llx\n",
                (unsigned long long)priv.pmode, (unsigned long long)priv.smode2, (unsigned long long)priv.dispfb1,
                (unsigned long long)priv.display1, (unsigned long long)priv.dispfb2, (unsigned long long)priv.display2,
                (unsigned long long)priv.bgcolor);

    auto backendOwner = std::make_unique<GSCpuBackend>();
    GSCpuBackend *backend = backendOwner.get();
    backend->SetRasterThreads(1);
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

    const Frame init = present(*backend, priv);
    writePng(out + "_init.png", init.rgb, init.w, init.h);
    compare(init, ref, shotW, shotH, out + "_diff_init.png", "init (dumped memory, PCRTC only)");

    static FILE *trace = std::getenv("PS2X_REPLAY_TRACE") ? std::fopen(std::getenv("PS2X_REPLAY_TRACE"), "w") : nullptr;
    auto traceAd = [&](const uint8_t *d, uint32_t n)
    {
        // A+D (PACKED, REGS=0xE) register writes, for reading a frame's draw setup.
        if (!trace)
            return;
        const uint64_t lo = rd64(d), hi = rd64(d + 8);
        const uint32_t nloop = uint32_t(lo & 0x7FFF), flg = uint32_t((lo >> 58) & 3);
        uint32_t nreg = uint32_t((lo >> 60) & 0xF);
        if (nreg == 0)
            nreg = 16;
        if (flg != 0)
        {
            std::fprintf(trace, "tag flg=%u nloop=%u\n", flg, nloop);
            return;
        }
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
    GifSplitter paths[5];
    size_t p = regsOff + 8192u;
    uint32_t vsync = 0, transfers = 0;
    Frame last;
    while (p < b.size())
    {
        const uint8_t id = b[p];
        if (id == 0)
        {
            const uint8_t path = b[p + 1];
            const uint32_t size = rd32(b, p + 2);
            paths[std::min<uint32_t>(path, 4u)].push(b.data() + p + 6, size, [&](const uint8_t *d, uint32_t n)
                                                     { traceAd(d, n); gs.processGIFPacket(d, n); });
            ++transfers;
            p += 6u + size;
        }
        else if (id == 1)
        {
            last = present(*backend, priv);
            writePng(out + "_vs" + std::to_string(vsync) + ".png", last.rgb, last.w, last.h);
            compare(last, ref, shotW, shotH, out + "_diff_vs" + std::to_string(vsync) + ".png", ("vsync " + std::to_string(vsync)).c_str());
            ++vsync;
            p += 2;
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
    return 0;
}
