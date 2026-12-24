// ps2x_vif1_async_check: A/B check of PS2X_VU1_ASYNC on a captured VU1 workload.
//
//   ps2x_vif1_async_check <vu1CaptureDir> [--limit N] [--ee-us U] [--iters N] [--no-gs] [--vblank-every K] [--ee-first] [--no-sync-points] [--kicks-per-job N] [--engine ref|trace|fast]
//
// Every record of a PS2X_VU1_CAPTURE directory becomes one VIF1 DMA kick (normal mode, from RDRAM) holding
// MPG (when the microprogram changes), BASE/OFFSET/ITOP, UNPACK of the record's VU data memory and MSCAL or
// MSCNT. Every 16th kick is followed by a PATH3 GIF DMA (an IMAGE packet) and every 8th by an EE read of
// VIF1_STAT, so the GifDma and VifRegister sync points are exercised. The same kicks run through the real
// PS2Memory DMA path with async off and on; the tool compares
//   - the GIF packet stream the arbiter hands to the GS (bytes, PATH id and order),
//   - VU1 data memory and VU1 registers at the end,
//   - GS local memory after a FINISH (the CPU rasteriser output),
// Every --vblank-every kicks (default 100) it raises a VBlank as EeScheduler does (ps2vif1async::onVBlank, tick,
// then a DISPFB1 flip) and records, in the stream, where the GS backend would capture the frame and with which
// display registers. Modes: sync, async 1/2, each with the full VBlank drain and with PS2X_VU1_ASYNC_VBLANK=lag.
// and reports wall time. Modes: 0 sync, 1 one worker, 2 VIF1/VU1 + GS stages. --ee-us simulates EE work between kicks (busy-wait), which is what async overlaps.
// Mode a2poll is a2lag with PS2X_VU1_ASYNC_POLL_DEPTH=1. Every 16th kick (offset 4) runs GTA SA's upload pattern: idle
// check (VIF1_STAT, GIF_STAT), MSKPATH3 through the VIF1 FIFO, wait for GIF_STAT.M3P, GIF_MODE.IMT, PATH3 DMA, wait for
// GIF_STAT.FQC, unmask through the FIFO.
// Packets also go into a real GS frontend + CPU rasteriser unless --no-gs.

#include "ps2_runtime.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "ps2_vif1_async.h"
#include "vu/ps2_vu1_capture.h"
#include "vu/ps2_vu1_fast.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

extern const uint32_t g_ps2RecompiledFunctionTableBase = 0x00000000u;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = PS2_RAM_SIZE;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = (g_ps2RecompiledFunctionTableEnd - g_ps2RecompiledFunctionTableBase) >> 2;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[g_ps2RecompiledFunctionTableSlotCount] = {};

extern uint8_t g_ps2GifCurrentPath;

namespace
{
    struct Record
    {
        ps2vu::Vu1CaptureRunHeader header{};
        std::vector<uint8_t> data;
    };

    bool loadRecords(const std::filesystem::path &dir, std::vector<Record> &records, size_t limit)
    {
        std::ifstream in(dir / "vu1_capture.bin", std::ios::binary);
        if (!in)
            return false;
        while (records.size() < limit)
        {
            Record r;
            if (!in.read(reinterpret_cast<char *>(&r.header), sizeof(r.header)))
                break;
            if (std::memcmp(r.header.magic, "PS2XVU1R", 8) != 0)
                return false;
            in.seekg(r.header.stateBytes, std::ios::cur);
            r.data.resize(r.header.dataSize);
            ps2vu::Vu1CaptureRunTrailer trailer{};
            if (!in.read(reinterpret_cast<char *>(r.data.data()), r.data.size()) ||
                !in.read(reinterpret_cast<char *>(&trailer), sizeof(trailer)))
                break;
            in.seekg(trailer.gifStoredBytes, std::ios::cur);
            records.push_back(std::move(r));
        }
        return !records.empty();
    }

    void put32(std::vector<uint8_t> &out, uint32_t v)
    {
        const size_t o = out.size();
        out.resize(o + 4u);
        std::memcpy(out.data() + o, &v, 4u);
    }

    // One VIF1 packet per record, padded to whole quadwords.
    std::vector<uint8_t> buildKick(const Record &r, const std::vector<uint8_t> *code)
    {
        std::vector<uint8_t> s;
        if (code)
        {
            for (uint32_t block = 0; block < PS2_VU1_CODE_SIZE / 2048u; ++block)
            {
                put32(s, 0x4A000000u | (block * 256u)); // MPG num=0 (256 instructions) at block*256
                const size_t o = s.size();
                s.resize(o + 2048u, 0u);
                const size_t src = block * 2048u;
                if (src < code->size())
                    std::memcpy(s.data() + o, code->data() + src, std::min<size_t>(2048u, code->size() - src));
            }
        }
        put32(s, 0x01000101u);                              // STCYCL cl=1 wl=1
        put32(s, 0x05000000u);                              // STMOD 0
        put32(s, 0x03000000u | (r.header.top & 0x3FFu));   // BASE = top
        put32(s, 0x02000000u);                              // OFFSET 0 (TOPS = BASE, DBF = 0)
        put32(s, 0x04000000u | (r.header.itop & 0x3FFu));   // ITOP
        const uint32_t qws = std::min<uint32_t>(r.header.dataSize, PS2_VU1_DATA_SIZE) / 16u;
        for (uint32_t q = 0; q < qws; q += 256u)
        {
            const uint32_t n = std::min<uint32_t>(256u, qws - q);
            put32(s, 0x6C000000u | ((n & 0xFFu) << 16) | q); // UNPACK V4-32
            const size_t o = s.size();
            s.resize(o + n * 16u);
            std::memcpy(s.data() + o, r.data.data() + q * 16u, n * 16u);
        }
        if (r.header.kind == 1u)
            put32(s, 0x17000000u);                                      // MSCNT
        else
            put32(s, 0x14000000u | ((r.header.startPC / 8u) & 0xFFFFu)); // MSCAL
        while (s.size() % 16u)
            put32(s, 0u); // NOP
        return s;
    }

    // A recording of the game's VIF1 transfers (PS2X_VIF1_RECORD, vif1_NN.bin): the first kick loads the start state.
    bool loadRecording(const std::filesystem::path &file, std::vector<std::vector<uint8_t>> &kicks, uint32_t &spanMs)
    {
        std::ifstream in(file, std::ios::binary);
        char magic[8];
        uint32_t head[6]; // CYCLE, TOP, TOPS, BASE, OFST, STAT
        Record r;
        r.header.dataSize = PS2_VU1_DATA_SIZE;
        r.data.resize(PS2_VU1_DATA_SIZE);
        std::vector<uint8_t> code(PS2_VU1_CODE_SIZE);
        if (!in.read(magic, 8) || std::memcmp(magic, "VIF1REC1", 8) != 0 || !in.read(reinterpret_cast<char *>(head), sizeof(head)) ||
            !in.read(reinterpret_cast<char *>(r.data.data()), PS2_VU1_DATA_SIZE) || !in.read(reinterpret_cast<char *>(code.data()), PS2_VU1_CODE_SIZE))
            return false;
        std::vector<uint8_t> first = buildKick(r, &code);
        first.resize(first.size() & ~size_t(15u));
        for (size_t o = first.size() - 16u; o < first.size(); o += 4u) // no program: MSCAL and padding become NOP
        {
            uint32_t v;
            std::memcpy(&v, first.data() + o, 4u);
            if ((v >> 24) == 0x14u || (v >> 24) == 0x17u)
                std::memset(first.data() + o, 0, 4u);
        }
        put32(first, 0x01000000u | (head[0] & 0xFFFFu));
        put32(first, 0x03000000u | (head[3] & 0x3FFu));
        put32(first, 0x02000000u | (head[4] & 0x3FFu));
        put32(first, 0u);
        kicks.push_back(std::move(first));
        uint32_t item[2], from = 0u;
        while (in.read(reinterpret_cast<char *>(item), sizeof(item)))
        {
            std::vector<uint8_t> k(item[0]);
            if (!in.read(reinterpret_cast<char *>(k.data()), item[0]))
                break;
            k.resize((k.size() + 15u) & ~size_t(15u), 0u); // each transfer is read on its own: VIF NOPs at its end change nothing
            if ((item[0] & 3u) != 0u || k.size() > (15u << 20))
            {
                std::fprintf(stderr, "transfer of %u bytes: not a DMA transfer this tool can repeat\n", item[0]);
                return false;
            }
            if (kicks.size() == 1u)
                from = item[1];
            spanMs = item[1] - from;
            kicks.push_back(std::move(k));
        }
        return kicks.size() > 1u;
    }

    struct Outcome
    {
        std::vector<uint8_t> stream; // [u8 path][u32 size][bytes]...
        std::vector<uint8_t> vuData;
        std::vector<uint8_t> vuRegs;
        std::vector<uint8_t> vram; // GS local memory after FINISH (empty with --no-gs)
        double ms = 0.0;
        uint64_t packets = 0;
        uint64_t captures = 0;
        double vifBusyPct = 0.0; // busy time of the VIF1/VU1 stage (or the single worker) over the run
        double gsBusyPct = 0.0;  // busy time of the GS stage (async 2)
    };

    bool g_eeFirst = false;
    bool g_noSyncPoints = false;
    uint32_t g_warmPasses = 0u; // --warm N: runs of the whole list before the timed one (engine caches filled)

    void spinUs(double us)
    {
        if (us <= 0.0)
            return;
        const auto end = std::chrono::steady_clock::now() + std::chrono::nanoseconds(static_cast<int64_t>(us * 1000.0));
        while (std::chrono::steady_clock::now() < end)
        {
        }
    }

    bool waitForBits(PS2Memory &mem, uint32_t address, uint32_t bits)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while ((mem.read32(address) & bits) == 0u)
            if (std::chrono::steady_clock::now() > end)
            {
                std::printf("   register %08X never showed bits %08X\n", address, bits);
                return false;
            }
        return true;
    }

    Outcome runOnce(int asyncMode, bool lag, int pollDepth, const std::vector<std::vector<uint8_t>> &kicks, double eeUs, bool useGs,
                    uint32_t vblankEvery)
    {
        ps2vif1async::setPollDepth(pollDepth);
        ps2vif1async::setEnabledOverride(asyncMode);
        ps2vif1async::setVBlankLagOverride(lag ? 1 : 0);
        Outcome out;
        auto mem = std::make_unique<PS2Memory>();
        if (!mem->initialize())
        {
            std::fprintf(stderr, "PS2Memory init failed\n");
            std::exit(1);
        }
        auto gs = std::make_unique<GS>();
        gs->init(mem->getGSVRAM(), static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &mem->gs());
        auto vu1 = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
        // What the GS backend would read for its frame capture (shadow under lag, else live registers).
        const GSRegisters *displayRegs = nullptr;
        uint64_t seenTick = 0u;
        GifArbiter arbiter([&](const uint8_t *data, uint32_t size)
                           {
                               // A capture happens at the first GS command after the backend-visible tick moved: record
                               // the stream position, tick and display registers it would use.
                               const uint64_t tick = displayRegs->vsyncTick.load();
                               if (tick != seenTick)
                               {
                                   seenTick = tick;
                                   const uint64_t cap[4] = {~0ull, tick, displayRegs->dispfb1, displayRegs->pmode};
                                   const size_t c = out.stream.size();
                                   out.stream.resize(c + sizeof(cap));
                                   std::memcpy(out.stream.data() + c, cap, sizeof(cap));
                                   ++out.captures;
                               }
                               const size_t o = out.stream.size();
                               out.stream.resize(o + 5u + size);
                               out.stream[o] = g_ps2GifCurrentPath;
                               std::memcpy(out.stream.data() + o + 1u, &size, 4u);
                               std::memcpy(out.stream.data() + o + 5u, data, size);
                               ++out.packets;
                               if (useGs)
                                   gs->processGIFPacket(data, size); });
        mem->setGifArbiter(&arbiter);
        displayRegs = ps2vif1async::displayRegisters(mem.get(), &mem->gs());
        ps2vif1async::setFbrstProvider(mem.get(), []() -> uint32_t { return 0u; });
        auto run = [&](bool resume, uint32_t pc, uint32_t top, uint32_t itop)
        {
            if (resume)
                vu1->resume(mem->getVU1Code(), PS2_VU1_CODE_SIZE, mem->getVU1Data(), PS2_VU1_DATA_SIZE, *gs, mem.get(), top, itop, 65536);
            else
                vu1->execute(mem->getVU1Code(), PS2_VU1_CODE_SIZE, mem->getVU1Data(), PS2_VU1_DATA_SIZE, *gs, mem.get(), pc, top, itop, 65536);
        };
        mem->setVu1MscalCallback([&](uint32_t pc, uint32_t top, uint32_t itop) { run(false, pc, top, itop); });
        mem->setVu1MscntCallback([&](uint32_t top, uint32_t itop) { run(true, 0u, top, itop); });

        // PATH3 packet: a 1 qword IMAGE transfer (BITBLTBUF/TRXPOS/TRXREG/TRXDIR via A+D, then IMAGE).
        const uint64_t path3[] = {
            0x1000000000008004ull, 0x000000000000000Eull, // GIFtag A+D nloop=4 (no EOP)
            0x0000000000010000ull | (0x3000ull << 32), 0x50ull, // BITBLTBUF dbp=0x3000 dbw=1
            0x0ull, 0x51ull,                                  // TRXPOS
            0x0000000100000004ull, 0x52ull,                  // TRXREG 4x1
            0x0ull, 0x53ull,                                  // TRXDIR host->local
            0x0800000000008001ull, 0x0ull,                   // IMAGE nloop=1 EOP
            0x1111111122222222ull, 0x3333333344444444ull,
        };
        constexpr uint32_t kKickAddr = 0x00100000u;
        constexpr uint32_t kGifAddr = 0x01F00000u;
        std::memcpy(mem->getRDRAM() + kGifAddr, path3, sizeof(path3));

        uint64_t vifNs = 0u, gsNs = 0u;
        ps2vif1async::takeBusyNs(vifNs, gsNs);
        auto start = std::chrono::steady_clock::now();
        uint32_t ring = 0u;
        for (size_t n = 0; n < kicks.size() * (g_warmPasses + 1u); ++n)
        {
            const size_t i = n % kicks.size();
            if (g_warmPasses != 0u && n == kicks.size() * g_warmPasses)
            {
                ps2vif1async::sync(mem.get(), ps2vif1async::Reason::External);
                ps2vif1async::takeBusyNs(vifNs, gsNs);
                start = std::chrono::steady_clock::now();
            }
            // --ee-first: each frame does its EE work (game logic) first and kicks its packets after it.
            if (g_eeFirst && vblankEvery != 0u && (i % vblankEvery) == 0u)
                spinUs(eeUs * vblankEvery);
            const std::vector<uint8_t> &k = kicks[i];
            // Kicks rotate through a 16 MB ring, as RW's packet buffers do; async snapshots the bytes at kick.
            if (ring + k.size() > (16u << 20))
                ring = 0u;
            std::memcpy(mem->getRDRAM() + kKickAddr + ring, k.data(), k.size());
            if (k.size() / 16u > 0xFFFFu)
            {
                // More than one QWC can say: a source chain of REF tags (the last one REFE), as the game's lists.
                constexpr uint32_t kTagAddr = 0x01E00000u;
                uint32_t tag = kTagAddr;
                for (uint32_t o = 0u, left = static_cast<uint32_t>(k.size() / 16u); left != 0u; tag += 16u)
                {
                    const uint32_t n16 = std::min(left, 0xF000u);
                    left -= n16;
                    const uint32_t t[4] = {n16 | ((left != 0u ? 3u : 0u) << 28), kKickAddr + ring + o, 0u, 0u};
                    std::memcpy(mem->getRDRAM() + tag, t, sizeof(t));
                    o += n16 * 16u;
                }
                mem->writeIORegister(0x10009020u, 0u);       // QWC
                mem->writeIORegister(0x10009030u, kTagAddr); // TADR
                mem->writeIORegister(0x10009000u, 0x105u);   // CHCR: from memory, chain, STR
            }
            else
            {
                mem->writeIORegister(0x10009010u, kKickAddr + ring);                    // VIF1 MADR
                mem->writeIORegister(0x10009020u, static_cast<uint32_t>(k.size() / 16u)); // QWC
                mem->writeIORegister(0x10009000u, 0x101u);                              // CHCR: from memory, normal, STR
            }
            ring += static_cast<uint32_t>((k.size() + 127u) & ~127u);
            if (!g_noSyncPoints && (i % 16u) == 15u)
            {
                mem->writeIORegister(0x1000A010u, kGifAddr);
                mem->writeIORegister(0x1000A020u, static_cast<uint32_t>(sizeof(path3) / 16u));
                mem->writeIORegister(0x1000A000u, 0x101u);
            }
            if (!g_noSyncPoints && (i % 16u) == 4u)
            {
                const auto vifCode = [&](uint32_t code)
                { mem->write128(0x10005000u, _mm_setr_epi32(0, 0, 0, static_cast<int>(code))); };
                if (((mem->read32(0x10003C00u) & 0x1F000003u) | (mem->read32(0x10003020u) & 0xC00u)) != 0u)
                    std::printf("   idle check: busy\n");
                vifCode(0x06008000u); // MSKPATH3 on
                if (!waitForBits(*mem, 0x10003020u, 0x2u))
                    std::exit(1);
                mem->write32(0x10003010u, 0x4u); // GIF_MODE.IMT
                mem->writeIORegister(0x1000A010u, kGifAddr);
                mem->writeIORegister(0x1000A020u, static_cast<uint32_t>(sizeof(path3) / 16u));
                mem->writeIORegister(0x1000A000u, 0x101u);
                if (!waitForBits(*mem, 0x10003020u, 0x1F000000u))
                    std::exit(1);
                vifCode(0x06000000u); // MSKPATH3 off: PATH3 goes now
                if ((mem->read32(0x10003020u) & 0x6u) != 0x4u)
                    std::printf("   GIF_STAT: M3P or IMT wrong after the unmask\n");
            }
            if (!g_noSyncPoints && (i % 8u) == 7u)
                (void)mem->read32(0x10003C00u); // VIF1_STAT
            if (!g_eeFirst)
                spinUs(eeUs);
            if (vblankEvery != 0u && (i % vblankEvery) == vblankEvery - 1u)
            {
                // As EeScheduler at VBlankStart, then the game flips DISPFB1 (a GS privileged register write).
                const uint64_t tick = mem->gs().vsyncTick.load() + 1u;
                ps2vif1async::onVBlank(mem.get(), tick);
                mem->gs().vsyncTick.store(tick);
                mem->write64(0x12000070u, (tick & 1u) ? 0x0000000000002800ull : 0x0000000000000000ull);
            }
        }
        ps2vif1async::sync(mem.get(), ps2vif1async::Reason::External); // final sync point
        out.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        ps2vif1async::takeBusyNs(vifNs, gsNs);
        out.vifBusyPct = vifNs * 1e-6 / out.ms * 100.0;
        out.gsBusyPct = gsNs * 1e-6 / out.ms * 100.0;
        if (useGs)
        {
            gs->writeRegister(GS_REG_FINISH, 0u); // flushes and waits for the rasteriser
            out.vram.assign(mem->getGSVRAM(), mem->getGSVRAM() + PS2_GS_VRAM_SIZE);
        }
        out.vuData.assign(mem->getVU1Data(), mem->getVU1Data() + PS2_VU1_DATA_SIZE);
        const VU1State &st = vu1->state();
        out.vuRegs.resize(sizeof(st.vf) + sizeof(st.vi));
        std::memcpy(out.vuRegs.data(), &st.vf, sizeof(st.vf));
        std::memcpy(out.vuRegs.data() + sizeof(st.vf), &st.vi, sizeof(st.vi));
        ps2vif1async::shutdown(mem.get());
        ps2vif1async::setEnabledOverride(-1);
        ps2vif1async::setVBlankLagOverride(-1);
        ps2vif1async::setPollDepth(-1);
        return out;
    }
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s <vu1CaptureDir> [--limit N] [--ee-us U] [--iters N] [--no-gs] [--vblank-every K] [--ee-first] [--no-sync-points] [--kicks-per-job N] [--engine ref|trace|fast]\n", argv[0]);
        return 2;
    }
    const std::filesystem::path dir = argv[1];
#ifdef _WIN32
    _putenv("PS2X_VU1_ASYNC_STATS=1"); // stage busy counters
#endif
    size_t limit = 2000;
    double eeUs = 0.0;
    int iters = 3;
    bool useGs = true;
    uint32_t vblankEvery = 100u;
    size_t kicksPerJob = 1u;
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--limit" && i + 1 < argc)
            limit = std::strtoull(argv[++i], nullptr, 0);
        else if (a == "--ee-us" && i + 1 < argc)
            eeUs = std::strtod(argv[++i], nullptr);
        else if (a == "--iters" && i + 1 < argc)
            iters = std::max(1, std::atoi(argv[++i]));
        else if (a == "--vblank-every" && i + 1 < argc)
            vblankEvery = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 0));
        else if (a == "--no-sync-points")
            g_noSyncPoints = true; // no PATH3 kicks or VIF1_STAT reads (the game showed none waiting)
        else if (a == "--kicks-per-job" && i + 1 < argc)
            kicksPerJob = std::max<size_t>(1u, std::strtoull(argv[++i], nullptr, 0));
        else if (a == "--ee-first")
            g_eeFirst = true;
        else if (a == "--no-gs")
            useGs = false;
        else if (a == "--warm" && i + 1 < argc)
            g_warmPasses = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 0));
        else if (a == "--engine" && i + 1 < argc)
        {
            const std::string e = argv[++i];
            ps2vu::setEngineOverride(e == "ref" ? ps2vu::Engine::Reference : e == "fast" ? ps2vu::Engine::Fast
                                                                 : e == "aot"  ? ps2vu::Engine::Aot
                                                                               : ps2vu::Engine::Trace);
        }
    }

    std::vector<Record> records;
    std::vector<std::vector<uint8_t>> kicks;
    uint64_t kickBytes = 0;
    if (std::filesystem::is_regular_file(dir))
    {
        uint32_t spanMs = 0u;
        if (!loadRecording(dir, kicks, spanMs))
        {
            std::fprintf(stderr, "cannot read the recording %s\n", dir.string().c_str());
            return 1;
        }
        for (const auto &k : kicks)
            kickBytes += k.size();
        vblankEvery = std::max(1u, static_cast<uint32_t>(kicks.size() * 16.7 / std::max(1u, spanMs)));
        g_noSyncPoints = true; // the transfers must stay whole; the EE side reads are not in the recording
        std::printf("recording: %u ms of the game\n", spanMs);
    }
    else if (!loadRecords(dir, records, limit))
    {
        std::fprintf(stderr, "cannot read records from %s\n", dir.string().c_str());
        return 1;
    }
    std::map<uint64_t, std::vector<uint8_t>> code;
    uint64_t lastHash = ~0ull;
    for (const Record &r : records)
    {
        if (!code.count(r.header.codeHash))
        {
            char name[64];
            std::snprintf(name, sizeof(name), "code_%016llx.bin", static_cast<unsigned long long>(r.header.codeHash));
            std::ifstream in(dir / name, std::ios::binary);
            code[r.header.codeHash] = std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }
        kicks.push_back(buildKick(r, r.header.codeHash != lastHash ? &code[r.header.codeHash] : nullptr));
        kickBytes += kicks.back().size();
        lastHash = r.header.codeHash;
    }
    if (kicksPerJob > 1u)
    {
        // One VIF1 transfer for several kicks, as a game frame that is one DMA chain (one worker job).
        std::vector<std::vector<uint8_t>> merged;
        for (size_t i = 0; i < kicks.size(); i += kicksPerJob)
        {
            std::vector<uint8_t> job;
            for (size_t k = i; k < std::min(kicks.size(), i + kicksPerJob); ++k)
                job.insert(job.end(), kicks[k].begin(), kicks[k].end());
            merged.push_back(std::move(job));
        }
        kicks = std::move(merged);
    }
    std::printf("records=%zu kicks=%zu kickMB=%.1f ee_us_per_kick=%.0f gs=%d iters=%d\n", records.size(), kicks.size(),
                kickBytes / 1048576.0, eeUs, useGs ? 1 : 0, iters);

    bool identical = true;
    struct Mode
    {
        const char *name;
        int async;
        bool lag;
        int poll;
    };
    const Mode modes[] = {{"sync", 0, false, 0}, {"a1", 1, false, 0}, {"a1lag", 1, true, 0}, {"a2", 2, false, 0}, {"a2lag", 2, true, 0}, {"a1poll", 1, true, 1}, {"a2poll", 2, true, 1}};
    constexpr int kModes = static_cast<int>(sizeof(modes) / sizeof(modes[0]));
    std::vector<double> ms[kModes];
    Outcome ref;
    for (int it = 0; it < iters; ++it)
    {
        Outcome o[kModes];
        for (int m = 0; m < kModes; ++m)
            o[m] = runOnce(modes[m].async, modes[m].lag, modes[m].poll, kicks, eeUs, useGs, vblankEvery);
        if (it == 0)
        {
            ref = o[0];
            // To compare two builds of this tool: the output of the sync mode.
            const auto hash = [](const std::vector<uint8_t> &v)
            {
                uint64_t h = 1469598103934665603ull;
                for (uint8_t b : v)
                    h = (h ^ b) * 1099511628211ull;
                return static_cast<unsigned long long>(h);
            };
            std::printf("hashes: stream %016llx vu data %016llx registers %016llx\n", hash(ref.stream), hash(ref.vuData), hash(ref.vuRegs));
        }
        std::printf("iter %d: packets %llu captures %llu streamMB %.2f vramMB %.1f\n", it, static_cast<unsigned long long>(o[0].packets),
                    static_cast<unsigned long long>(o[0].captures), o[0].stream.size() / 1048576.0, o[0].vram.size() / 1048576.0);
        for (int m = 0; m < kModes; ++m)
        {
            const bool same = o[m].stream == ref.stream && o[m].vuData == ref.vuData && o[m].vuRegs == ref.vuRegs &&
                              o[m].vram == ref.vram;
            identical = identical && same;
            std::printf("   %-6s %8.1f ms  busy vif/vu1 %5.1f%% gs %5.1f%%  stream+captures %s  vu %s  vram %s\n",
                        modes[m].name, o[m].ms, o[m].vifBusyPct, o[m].gsBusyPct,
                        o[m].stream == ref.stream ? "same" : "DIFF",
                        (o[m].vuData == ref.vuData && o[m].vuRegs == ref.vuRegs) ? "same" : "DIFF",
                        o[m].vram == ref.vram ? "same" : "DIFF");
            ms[m].push_back(o[m].ms);
        }
    }
    std::printf("median:");
    double med0 = 0.0;
    for (int m = 0; m < kModes; ++m)
    {
        std::sort(ms[m].begin(), ms[m].end());
        const double med = ms[m][ms[m].size() / 2];
        if (m == 0)
            med0 = med;
        std::printf(" %s %.1f ms (%.2fx)", modes[m].name, med, med0 / med);
    }
    std::printf("; GIF stream + capture points + GS VRAM %s\n", identical ? "IDENTICAL" : "DIFFERENT");
    return identical ? 0 : 1;
}
