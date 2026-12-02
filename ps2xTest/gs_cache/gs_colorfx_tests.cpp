#include "gs_test_support.h"
#include "runtime/ps2_memory.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

using namespace GSTest;

// PCRTC read-out modes, 16-bit clears and the PCSX2-format GS dump recorder.
namespace
{
    uint64_t display(uint32_t dw, uint32_t dh, uint32_t magh)
    {
        return (uint64_t(magh) << 23) | (uint64_t(dw) << 32) | (uint64_t(dh) << 44);
    }

    // SMODE2 INT=1 FFMD=1 (frame mode): DH counts both fields, the buffer holds (DH+1)/2 lines and every
    // buffer line is shown twice (GTA SA intro credits, 640x240 CT32 buffer, DH=479).
    void frameModeLineDouble()
    {
        std::vector<uint8_t> vram(kVramSize, 0u);
        GSCpuBackend backend;
        backend.Initialize(vram.data(), kVramSize);
        for (uint32_t y = 0; y < 240u; ++y)
            backend.WriteVram(GS_PSM_CT32, 0u, 10u, 5u, y, 0x80000000u | y);
        GSPresentationRequest request{};
        request.pmode = 0x66u; // circuit 2 only
        request.dispfb2 = 10ull << 9;
        request.display2 = display(2559u, 479u, 3u);
        request.smode2 = 3u; // INT=1, FFMD=1
        PresentationFrame frame = backend.Present(request);
        expectEqual(frame.height, 480u, "frame-mode output height");
        for (uint32_t y = 0; y < 480u; ++y)
            expectEqual(frame.pixels[(y * 640u + 5u) * 4u], y / 2u, "frame-mode line y shows buffer line y/2");

        // Field mode (FFMD=0, GTA SA in game: DH=447) presents the 448-line buffer as it is.
        for (uint32_t y = 240u; y < 448u; ++y)
            backend.WriteVram(GS_PSM_CT32, 0u, 10u, 5u, y, 0x80000000u | (y & 0xFFu));
        request.smode2 = 1u;
        request.display2 = display(2559u, 447u, 3u);
        frame = backend.Present(request);
        expectEqual(frame.height, 448u, "field-mode output height");
        for (uint32_t y = 0; y < 448u; ++y)
            expectEqual(frame.pixels[(y * 640u + 5u) * 4u], y & 0xFFu, "field-mode line y shows buffer line y");
    }

    // A clear of a 16-bit frame stores alpha bit 7 in bit 15, as a 16-bit draw does (it used A >= 0x40).
    void clear16AlphaBit()
    {
        std::vector<uint8_t> vram(kVramSize, 0u);
        GS gs;
        gs.init(vram.data(), kVramSize, nullptr);
        gs.writeRegister(GS_REG_FRAME_1, (100ull) | (1ull << 16) | (uint64_t(GS_PSM_CT16S) << 24));
        gs.writeRegister(GS_REG_SCISSOR_1, (7ull << 16) | (7ull << 48));
        require(gs.clearFramebufferContext(0u, 0x7FF8F8F8u), "clear 1");
        expectEqual(gs.ReadVram(GS_PSM_CT16S, 100u * 32u, 1u, 3u, 3u), 0x7FFFu, "A=0x7F clears bit 15");
        require(gs.clearFramebufferContext(0u, 0x80F8F8F8u), "clear 2");
        expectEqual(gs.ReadVram(GS_PSM_CT16S, 100u * 32u, 1u, 3u, 3u), 0xFFFFu, "A=0x80 sets bit 15");
    }

    void setEnv(const char *name, const char *value)
    {
#ifdef _WIN32
        _putenv_s(name, value);
#else
        setenv(name, value, 1);
#endif
    }

    uint32_t rd32(const std::vector<uint8_t> &b, size_t o)
    {
        uint32_t v;
        std::memcpy(&v, b.data() + o, 4);
        return v;
    }

    std::vector<uint8_t> adPacket(std::initializer_list<std::pair<uint8_t, uint64_t>> writes)
    {
        std::vector<uint8_t> p(16u + writes.size() * 16u, 0u);
        const uint64_t tag = 0x1000000000008000ull | writes.size();
        const uint64_t regs = 0x0Eull;
        std::memcpy(p.data(), &tag, 8);
        std::memcpy(p.data() + 8, &regs, 8);
        size_t o = 16;
        for (const auto &w : writes)
        {
            std::memcpy(p.data() + o, &w.second, 8);
            const uint64_t reg = w.first;
            std::memcpy(p.data() + o + 8, &reg, 8);
            o += 16;
        }
        return p;
    }

    // Records a frame with every kind of GS input the runtime uses, then replays the dump into fresh memory:
    // local memory must come out identical.
    void dumpRoundTrip()
    {
        const std::string path = "gs_colorfx_roundtrip.gs";
        std::remove(path.c_str());
        setEnv("PS2X_GS_DUMP", path.c_str());
        setEnv("PS2X_GS_DUMP_AT", "1");
        setEnv("PS2X_GS_DUMP_FRAMES", "1");

        std::vector<uint8_t> vram(kVramSize, 0u);
        GSRegisters regs{};
        regs.pmode = 0x66u;
        regs.dispfb2 = 10ull << 9;
        auto gsOwner = std::make_unique<GS>();
        GS &gs = *gsOwner;
        gs.init(vram.data(), kVramSize, &regs);
        auto send = [&](const std::vector<uint8_t> &p) { gs.processGIFPacket(p.data(), uint32_t(p.size())); };
        const uint64_t frame = 100ull | (1ull << 16);
        send(adPacket({{GS_REG_FRAME_1, frame}, {GS_REG_SCISSOR_1, (63ull << 16) | (63ull << 48)}, {GS_REG_TEST_1, 0x30000u},
                       {GS_REG_ZBUF_1, 200ull | (1ull << 32)}, {GS_REG_PRIM, GS_PRIM_SPRITE}, {GS_REG_RGBAQ, 0x80102030u},
                       {GS_REG_XYZ2, 0u}, {GS_REG_XYZ2, (16ull << 4) | ((16ull << 4) << 16)}}));
        regs.vsyncTick.store(1u);
        // Recorded from here on.
        send(adPacket({{GS_REG_RGBAQ, 0x80405060u}, {GS_REG_XYZ2, (8ull << 4) | ((8ull << 4) << 16)},
                       {GS_REG_XYZ2, (40ull << 4) | ((40ull << 4) << 16)}}));
        gs.writeRegister(GS_REG_RGBAQ, 0x80706050u);
        gs.writeRegister(GS_REG_XYZ2, (30ull << 4) | ((2ull << 4) << 16));
        gs.writeRegister(GS_REG_XYZ2, (50ull << 4) | ((20ull << 4) << 16));
        gs.writeRegister(GS_REG_SCISSOR_1, (63ull << 16) | (3ull << 48));
        require(gs.clearFramebufferContext(0u, 0x80010203u), "clear");
        gs.writeRegister(GS_REG_SCISSOR_1, (63ull << 16) | (63ull << 48));
        std::vector<uint8_t> image(8u * 8u * 4u);
        for (size_t i = 0; i < image.size(); ++i)
            image[i] = uint8_t(i * 7u);
        gs.uploadImageNative((uint64_t(120u * 32u) << 32) | (1ull << 48), 0u, 8ull | (8ull << 32), 0u, image.data(),
                             uint32_t(image.size()));
        regs.vsyncTick.store(2u);
        send(adPacket({{GS_REG_RGBAQ, 0x80FFFFFFu}})); // ends the recording (1 vblank)
        (void)gs.ReadVram(GS_PSM_CT32, 0u, 1u, 0u, 0u);

        std::ifstream in(path, std::ios::binary);
        std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        require(b.size() > 4u * 1024u * 1024u, "dump written");
        expectEqual(rd32(b, 0), 0xFFFFFFFFu, "magic");
        const size_t state = 8u + rd32(b, 4);
        const uint32_t stateSize = rd32(b, 12);
        expectEqual(rd32(b, state), 9u, "freeze version");
        const size_t mem = state + stateSize - kVramSize - 84u;
        std::vector<uint8_t> replayVram(b.begin() + mem, b.begin() + mem + kVramSize);
        auto replayOwner = std::make_unique<GS>();
        GS &replay = *replayOwner;
        replay.init(replayVram.data(), kVramSize, nullptr);
        // Context state from the freeze (index layout as PCSX2's GSState::Freeze).
        auto u64at = [&](uint32_t index)
        {
            uint64_t v;
            std::memcpy(&v, b.data() + state + 4u + index * 8u, 8);
            return v;
        };
        replay.writeRegister(GS_REG_XYOFFSET_1, u64at(15));
        replay.writeRegister(GS_REG_SCISSOR_1, u64at(21));
        replay.writeRegister(GS_REG_TEST_1, u64at(23));
        replay.writeRegister(GS_REG_FRAME_1, u64at(25));
        replay.writeRegister(GS_REG_ZBUF_1, u64at(26));
        replay.writeRegister(GS_REG_PRIM, u64at(0));
        size_t p = state + stateSize + 8192u;
        uint32_t vsyncs = 0;
        while (p < b.size())
        {
            if (b[p] == 0u)
            {
                const uint32_t size = rd32(b, p + 2);
                replay.processGIFPacket(b.data() + p + 6, size);
                p += 6u + size;
            }
            else if (b[p] == 1u)
            {
                ++vsyncs;
                p += 2u;
            }
            else if (b[p] == 3u)
                p += 1u + 8192u;
            else
                throw std::runtime_error("bad packet id");
        }
        expectEqual(vsyncs, 1u, "one vblank recorded");
        (void)replay.ReadVram(GS_PSM_CT32, 0u, 1u, 0u, 0u);
        require(std::memcmp(vram.data(), replayVram.data(), kVramSize) == 0, "replayed memory equals live memory");
        in.close();
        std::remove(path.c_str());
    }
}

int main(int argc, char **argv)
{
    return run(argc, argv, {{"frame_mode_line_double", frameModeLineDouble},
                            {"clear16_alpha_bit", clear16AlphaBit},
                            {"dump_round_trip", dumpRoundTrip}});
}
