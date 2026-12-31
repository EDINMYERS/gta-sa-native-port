// Differential tests: the fast and trace VU engines (vu/ps2_vu1_fast.cpp) against the reference
// VU1Interpreter on random microprograms (every decodable instruction, odd operands, budget cut-offs,
// MSCNT resumes, reruns of cached blocks) and on an RW-style vertex transform loop, which also reports
// microseconds per program.

#include "MiniTest.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "vu/ps2_vu1_fast.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace
{
    constexpr uint32_t kUpperNop = 0x000002FFu;

    uint32_t lowerSpecial(uint8_t op, uint8_t is, uint8_t it = 0, uint8_t id = 0, uint8_t dest = 0)
    {
        return (0x40u << 25) | (uint32_t(dest & 0xF) << 21) | (uint32_t(it & 0x1F) << 16) | (uint32_t(is & 0x1F) << 11) |
               (uint32_t(id & 0x1F) << 6) | (uint32_t(op & 0x7C) << 4) | uint32_t(op & 3) | 0x3Cu;
    }
    uint32_t upper(uint8_t op, uint8_t dest, uint8_t ft, uint8_t fs, uint8_t fd)
    {
        return (uint32_t(dest & 0xF) << 21) | (uint32_t(ft & 0x1F) << 16) | (uint32_t(fs & 0x1F) << 11) |
               (uint32_t(fd & 0x1F) << 6) | uint32_t(op & 0x3F);
    }
    uint32_t upperSpecial(uint8_t op, uint8_t dest, uint8_t ft, uint8_t fs)
    {
        return (uint32_t(dest & 0xF) << 21) | (uint32_t(ft & 0x1F) << 16) | (uint32_t(fs & 0x1F) << 11) |
               (uint32_t(op & 0x7C) << 4) | uint32_t(op & 3) | 0x3Cu;
    }

    struct Sink
    {
        std::vector<uint8_t> bytes;
        static void fn(void *ctx, const uint8_t *data, uint32_t size)
        {
            auto *s = static_cast<Sink *>(ctx);
            const size_t o = s->bytes.size();
            s->bytes.resize(o + 4u + size);
            std::memcpy(s->bytes.data() + o, &size, 4);
            std::memcpy(s->bytes.data() + o + 4u, data, size);
        }
    };

    struct Machine
    {
        VU1Interpreter vu{VU1Interpreter::Unit::VU1};
        std::vector<uint8_t> code = std::vector<uint8_t>(PS2_VU1_CODE_SIZE);
        std::vector<uint8_t> data = std::vector<uint8_t>(PS2_VU1_DATA_SIZE);
        Sink sink;
    };

    // Compares every architectural field and reports the first difference.
    std::string diffState(const VU1State &a, const VU1State &b)
    {
        char buf[160];
        for (int r = 0; r < 32; ++r)
            for (int c = 0; c < 4; ++c)
                if (std::memcmp(&a.vf[r][c], &b.vf[r][c], 4) != 0)
                {
                    uint32_t x, y;
                    std::memcpy(&x, &a.vf[r][c], 4);
                    std::memcpy(&y, &b.vf[r][c], 4);
                    std::snprintf(buf, sizeof(buf), "vf%d[%d] %08x vs %08x", r, c, x, y);
                    return buf;
                }
        for (int r = 0; r < 16; ++r)
            if (a.vi[r] != b.vi[r])
            {
                std::snprintf(buf, sizeof(buf), "vi%d %d vs %d", r, a.vi[r], b.vi[r]);
                return buf;
            }
        if (std::memcmp(a.acc, b.acc, sizeof(a.acc)) != 0)
            return "acc";
#define CMP(field)                                                                                              \
    if (std::memcmp(&a.field, &b.field, sizeof(a.field)) != 0)                                                  \
    {                                                                                                           \
        std::snprintf(buf, sizeof(buf), #field " %llx vs %llx", (unsigned long long)a.field, (unsigned long long)b.field); \
        return buf;                                                                                             \
    }
        CMP(r) CMP(pc) CMP(mac) CMP(clip) CMP(status) CMP(cycles) CMP(ebit) CMP(haltAfterDelaySlot) CMP(stoppedByD)
        CMP(stoppedByT) CMP(branchPending) CMP(branchTarget) CMP(branchDelay)
#undef CMP
        uint32_t x, y;
        std::memcpy(&x, &a.q, 4); std::memcpy(&y, &b.q, 4);
        if (x != y) return "q";
        std::memcpy(&x, &a.p, 4); std::memcpy(&y, &b.p, 4);
        if (x != y) return "p";
        std::memcpy(&x, &a.i, 4); std::memcpy(&y, &b.i, 4);
        if (x != y) return "i";
        return {};
    }

    // One random number per statement: C++ leaves the order inside an expression open, and each compiler would test other programs.
    float randomFloat(std::mt19937 &rng)
    {
        const uint32_t pick = rng() % 16u;
        uint32_t bits;
        const auto withSign = [&rng](uint32_t exponent)
        {
            const uint32_t sign = rng() & 0x80000000u;
            return sign | exponent | (rng() & 0x7FFFFFu);
        };
        switch (pick)
        {
        case 0: bits = 0u; break;
        case 1: bits = 0x80000000u; break;
        case 2: bits = rng() & 0x807FFFFFu; break;              // denormal
        case 3: bits = withSign(0x7F800000u); break; // inf/nan
        case 4: bits = withSign(0xF0u << 23); break; // huge
        case 5: bits = withSign(0x05u << 23); break; // tiny normal
        case 6: bits = rng(); break;                             // anything
        case 7: bits = rng() & 0x3FF; break;                     // small integer bits (ITOF)
        default:
        {
            const float numerator = static_cast<float>(static_cast<int32_t>(rng() % 2001u) - 1000);
            const float f = numerator / static_cast<float>(1 + rng() % 64u);
            std::memcpy(&bits, &f, 4);
            break;
        }
        }
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }

    uint32_t randomUpper(std::mt19937 &rng)
    {
        const uint8_t dest = static_cast<uint8_t>(rng() % 8u == 0 ? 0u : rng() & 0xFu);
        auto reg = [&rng]() { return static_cast<uint8_t>(rng() % 6u == 0 ? 0u : 1u + rng() % 12u); };
        const uint32_t pick = rng() % 10u;
        if (pick == 0)
            return kUpperNop;
        if (pick <= 6)
        {
            const uint8_t op = static_cast<uint8_t>(rng() % 0x30u), r1 = reg(), r2 = reg(), r3 = reg();
            return upper(op, dest, r1, r2, r3);
        }
        static constexpr uint8_t specials[] = {0x00, 0x05, 0x0A, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                                               0x18, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24,
                                               0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2C, 0x2D, 0x2E, 0x2F, 0x30};
        const uint8_t op = specials[rng() % sizeof(specials)], r1 = reg(), r2 = reg();
        return upperSpecial(op, dest, r1, r2);
    }

    uint32_t randomLower(std::mt19937 &rng, uint32_t pairIndex, uint32_t pairCount)
    {
        const uint8_t dest = static_cast<uint8_t>(rng() & 0xFu);
        auto vf = [&rng]() { return static_cast<uint8_t>(rng() % 6u == 0 ? 0u : 1u + rng() % 12u); };
        auto vi = [&rng]() { return static_cast<uint8_t>(rng() % 16u); };
        const uint32_t imm11 = rng() & 0x7FFu;
        const uint32_t pick = rng() % 64u;
        if (pick < 10)
            return 0u; // NOP
        if (pick < 30)
        {
            static constexpr uint8_t s[] = {0x30, 0x31, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D,
                                            0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x64, 0x68, 0x69, 0x70, 0x71, 0x72,
                                            0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x7B, 0x7C, 0x7D, 0x6C};
            const uint8_t op = s[rng() % sizeof(s)];
            const bool viOperands = op == 0x34 || op == 0x36 || op == 0x3D || op == 0x3E || op == 0x3F || op == 0x6C;
            const bool viTarget = op == 0x35 || op == 0x37 || op == 0x3C || op == 0x3E || op == 0x3F || op == 0x68 || op == 0x69;
            const uint8_t r1 = viOperands ? vi() : vf(), r2 = viTarget ? vi() : vf();
            return lowerSpecial(op, r1, r2, 0, dest);
        }
        if (pick < 36)
        {
            static constexpr uint8_t d[] = {0x30, 0x31, 0x32, 0x34, 0x35};
            const uint32_t t = vi(), s = vi(), to = rng() % 16u;
            return (0x40u << 25) | (t << 16) | (s << 11) | (to << 6) | d[rng() % 5u];
        }
        if (pick < 44)
        {
            // LQ / SQ / ILW / ISW / IADDIU / ISUBIU
            static constexpr uint8_t ops[] = {0x00, 0x01, 0x04, 0x05, 0x08, 0x09};
            const uint8_t op = ops[rng() % 6u];
            uint8_t t = op == 0x00 ? vf() : vi(), s = op == 0x01 ? vf() : vi();
            return (uint32_t(op) << 25) | (uint32_t(dest) << 21) | (uint32_t(t) << 16) | (uint32_t(s) << 11) | (imm11 & 0x3Fu);
        }
        if (pick < 54)
        {
            // flag ops
            static constexpr uint8_t ops[] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x1A, 0x1B, 0x1C};
            const uint8_t op = ops[rng() % sizeof(ops)];
            return (uint32_t(op) << 25) | (rng() & 0x01FFFFFFu);
        }
        // branches: short forward hops (or a rare backward one); keep inside the program
        static constexpr uint8_t ops[] = {0x20, 0x21, 0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F, 0x24, 0x25};
        const uint8_t op = ops[rng() % sizeof(ops)];
        int32_t off = static_cast<int32_t>(rng() % 6u);
        if (rng() % 8u == 0 && pairIndex > 4)
            off = -static_cast<int32_t>(rng() % 4u) - 1;
        if (static_cast<int32_t>(pairIndex) + 1 + off >= static_cast<int32_t>(pairCount))
            off = 0;
        const uint32_t t = vi(), s = vi();
        return (uint32_t(op) << 25) | (t << 16) | (s << 11) | (static_cast<uint32_t>(off) & 0x7FFu);
    }

    void runBoth(Machine &ref, Machine &fast, bool resume, uint32_t startPC, uint32_t maxCycles, GS &gs,
                 ps2vu::Engine engine = ps2vu::Engine::Fast)
    {
        ps2vu::setEngineOverride(ps2vu::Engine::Reference);
        ps2vu::setGifSinkOverride(Sink::fn, &ref.sink);
        if (resume)
            ref.vu.resume(ref.code.data(), PS2_VU1_CODE_SIZE, ref.data.data(), PS2_VU1_DATA_SIZE, gs, nullptr, 0x10, 0x20, maxCycles);
        else
            ref.vu.execute(ref.code.data(), PS2_VU1_CODE_SIZE, ref.data.data(), PS2_VU1_DATA_SIZE, gs, nullptr, startPC, 0x10, 0x20, maxCycles);
        ps2vu::setEngineOverride(engine);
        ps2vu::setGifSinkOverride(Sink::fn, &fast.sink);
        if (resume)
            fast.vu.resume(fast.code.data(), PS2_VU1_CODE_SIZE, fast.data.data(), PS2_VU1_DATA_SIZE, gs, nullptr, 0x10, 0x20, maxCycles);
        else
            fast.vu.execute(fast.code.data(), PS2_VU1_CODE_SIZE, fast.data.data(), PS2_VU1_DATA_SIZE, gs, nullptr, startPC, 0x10, 0x20, maxCycles);
        ps2vu::setGifSinkOverride(nullptr, nullptr);
        ps2vu::setEngineOverride(ps2vu::Engine::Default);
    }

    // RW-style transform: 64 vertices, 4x4 matrix, perspective divide, FTOI4, CLIP, one XGKICK.
    void writeTransformProgram(uint8_t *code)
    {
        std::vector<std::pair<uint32_t, uint32_t>> p;
        p.push_back({lowerSpecial(0x34, 1, 1, 0, 0xF), kUpperNop});                    // 0 LQI vf1,(vi1++)
        p.push_back({0u, upperSpecial(0x18, 0xF, 1, 10)});                              // 1 MULAx ACC, vf10, vf1x
        p.push_back({0u, upperSpecial(0x09, 0xF, 1, 11)});                              // 2 MADDAy ACC, vf11, vf1y
        p.push_back({0u, upperSpecial(0x0A, 0xF, 1, 12)});                              // 3 MADDAz ACC, vf12, vf1z
        p.push_back({0u, upper(0x0B, 0xF, 0, 13, 2)});                                  // 4 MADDw vf2, vf13, vf0w
        p.push_back({lowerSpecial(0x38, 0, 2, 0, static_cast<uint8_t>((3u << 2) | 3u)), kUpperNop}); // 5 DIV Q, vf0w, vf2w
        p.push_back({lowerSpecial(0x3B, 0), kUpperNop});                                // 6 WAITQ
        p.push_back({0u, upper(0x1C, 0xE, 0, 2, 3)});                                   // 7 MULq.xyz vf3, vf2, Q
        p.push_back({0u, upperSpecial(0x15, 0xF, 4, 3)});                               // 8 FTOI4 vf4, vf3
        p.push_back({lowerSpecial(0x35, 4, 2, 0, 0xF), upperSpecial(0x1F, 0xE, 2, 2)}); // 9 SQI vf4,(vi2++) | CLIP
        p.push_back({(0x09u << 25) | (3u << 16) | (3u << 11) | 1u, kUpperNop});         // 10 ISUBIU vi3, vi3, 1
        p.push_back({(0x29u << 25) | (0u << 16) | (3u << 11) | (static_cast<uint32_t>(-12) & 0x7FFu), kUpperNop}); // 11 IBNE vi3, vi0, 0
        p.push_back({0u, kUpperNop});                                                   // 12 delay slot
        p.push_back({lowerSpecial(0x6C, 4), kUpperNop});                                // 13 XGKICK vi4
        p.push_back({0u, kUpperNop | 0x40000000u});                                     // 14 E
        p.push_back({0u, kUpperNop});                                                   // 15
        for (size_t i = 0; i < p.size(); ++i)
        {
            std::memcpy(code + i * 8u, &p[i].first, 4);
            std::memcpy(code + i * 8u + 4u, &p[i].second, 4);
        }
    }

    void setupTransform(VU1Interpreter &vu, uint8_t *data, uint32_t seed)
    {
        std::mt19937 rng(seed);
        for (uint32_t v = 0; v < 64u; ++v)
        {
            const float pos[4] = {static_cast<float>(rng() % 2000u) * 0.25f - 250.0f, static_cast<float>(rng() % 2000u) * 0.25f - 250.0f,
                                  static_cast<float>(rng() % 2000u) * 0.25f + 1.0f, 1.0f};
            std::memcpy(data + v * 16u, pos, 16);
        }
        const uint64_t tag = 64ull | (1ull << 15) | (1ull << 60);
        const uint64_t regs = 0x5ull;
        std::memcpy(data + 0xFFu * 16u, &tag, 8);
        std::memcpy(data + 0xFFu * 16u + 8u, &regs, 8);
        VU1State &s = vu.state();
        const float m[4][4] = {{0.9f, 0.1f, 0.0f, 0.0f}, {-0.1f, 0.9f, 0.2f, 0.0f}, {0.0f, -0.2f, 0.95f, 0.01f}, {320.0f, 224.0f, 10.0f, 1.0f}};
        for (int r = 0; r < 4; ++r)
            std::memcpy(s.vf[10 + r], m[r], 16);
        s.vi[1] = 0;
        s.vi[2] = 0x100;
        s.vi[3] = 64;
        s.vi[4] = 0xFF;
    }

    // One OPMSUB / OPMULA right behind the ADD that writes a lane it reads: (3 + 2) * 7 with the new value, -100 * 7 with the old one.
    // The product lands in lane `lane`, so vfs is read in the next lane and vft in the one after it.
    float crossProductBehindWrite(ps2vu::Engine engine, bool toAcc, bool writeFs, uint32_t lane, uint8_t dest, uint64_t &cycles)
    {
        static constexpr uint32_t left[3] = {1u, 2u, 0u}, right[3] = {2u, 0u, 1u};
        GS gs;
        Machine m;
        VU1State &s = m.vu.state();
        for (int c = 0; c < 4; ++c)
        {
            s.vf[1][c] = 3.0f, s.vf[2][c] = 2.0f, s.acc[c] = 1000.0f;
            s.vf[8][c] = writeFs ? -100.0f : 7.0f;
            s.vf[9][c] = writeFs ? 7.0f : -100.0f;
        }
        const uint32_t p[4] = {upper(0x28, static_cast<uint8_t>(8u >> (writeFs ? left : right)[lane]), 2, 1, writeFs ? 8 : 9),
                               toAcc ? upperSpecial(0x2E, dest, 9, 8) : upper(0x2E, dest, 9, 8, 10), kUpperNop | 0x40000000u, kUpperNop};
        for (uint32_t i = 0; i < 4u; ++i)
            std::memcpy(m.code.data() + i * 8u + 4u, &p[i], 4);
        ps2vu::setEngineOverride(engine);
        m.vu.execute(m.code.data(), PS2_VU1_CODE_SIZE, m.data.data(), PS2_VU1_DATA_SIZE, gs, nullptr, 0u, 0u, 0u, 1000u);
        ps2vu::setEngineOverride(ps2vu::Engine::Default);
        cycles = s.cycles;
        return toAcc ? s.acc[lane] : s.vf[10][lane];
    }

    // Random microprograms run on the reference and on `engine`, compared after every call. With
    // `rerun`, each program is also run again from the start (and cut and resumed again), so the
    // trace engine replays the blocks and links it compiled on the first run.
    size_t fuzzPrograms(ps2vu::Engine engine, uint32_t seed, uint32_t kPrograms, bool rerun, const char *label, size_t stopAfter = 5u)
    {
        GS gs;
        std::mt19937 rng(seed);
        Machine ref, fast;
        size_t failures = 0;
        uint64_t pairsRun = 0;
        for (uint32_t prog = 0; prog < kPrograms && failures < stopAfter; ++prog)
        {
            const uint32_t pairs = 16u + rng() % 48u;
            std::fill(ref.code.begin(), ref.code.end(), uint8_t(0));
            for (uint32_t i = 0; i < pairs; ++i)
            {
                uint32_t up = randomUpper(rng);
                uint32_t lo = randomLower(rng, i, pairs);
                if (rng() % 24u == 0)
                {
                    up |= 0x80000000u; // I bit: lower is the immediate
                    const float imm = randomFloat(rng);
                    std::memcpy(&lo, &imm, 4);
                }
                if (rng() % 64u == 0)
                    up |= (rng() & 1u) ? 0x10000000u : 0x08000000u; // D or T
                if (i + 2u == pairs)
                    up |= 0x40000000u; // E
                std::memcpy(ref.code.data() + i * 8u, &lo, 4);
                std::memcpy(ref.code.data() + i * 8u + 4u, &up, 4);
            }
            fast.code = ref.code;
            for (size_t w = 0; w < ref.data.size(); w += 4)
            {
                const float f = randomFloat(rng);
                std::memcpy(ref.data.data() + w, &f, 4);
            }
            // A valid GIF packet at qword 0x80 for XGKICKs that land there.
            const uint64_t tag = 3ull | (1ull << 15) | (1ull << 60);
            std::memcpy(ref.data.data() + 0x80u * 16u, &tag, 8);
            fast.data = ref.data;

            VU1State init{};
            for (int r = 1; r < 32; ++r)
                for (int c = 0; c < 4; ++c)
                    init.vf[r][c] = randomFloat(rng);
            init.vf[0][3] = 1.0f;
            for (int r = 1; r < 16; ++r)
                init.vi[r] = static_cast<int16_t>(rng() % 4u == 0 ? 0x80 : rng() % 1024u);
            for (int c = 0; c < 4; ++c)
                init.acc[c] = randomFloat(rng);
            init.q = randomFloat(rng);
            init.p = randomFloat(rng);
            init.i = randomFloat(rng);
            init.r = 0x3F800000u | (rng() & 0x7FFFFFu);
            init.status = rng() & 0xFFFu;
            init.mac = rng() & 0xFFFFu;
            init.clip = rng() & 0xFFFFFFu;
            init.dBitEnabled = (rng() & 1u) != 0u;
            init.tBitEnabled = (rng() & 1u) != 0u;
            // Fresh pipelines every program, but keep the cycle counters running.
            const uint64_t refCycles = ref.vu.state().cycles, fastCycles = fast.vu.state().cycles;
            ref.vu.state() = init;
            fast.vu.state() = init;
            ref.vu.state().cycles = refCycles;
            fast.vu.state().cycles = fastCycles;
            ref.sink.bytes.clear();
            fast.sink.bytes.clear();

            const uint32_t budgets[5] = {static_cast<uint32_t>(1u + rng() % 40u), static_cast<uint32_t>(1u + rng() % 200u), 4000u,
                                         rerun ? static_cast<uint32_t>(1u + rng() % 300u) : 0u, 4000u};
            const int calls = rerun ? 5 : 3;
            // PS2X_VU1_FUZZ_SHOW=<n>: program n of every list and its registers after each call, for a difference another compiler found.
            static const char *const s_show = std::getenv("PS2X_VU1_FUZZ_SHOW");
            const bool show = s_show != nullptr && std::strtoul(s_show, nullptr, 10) == prog;
            const auto registers = [&](const VU1State &s)
            {
                for (int r = 0; r < 33; ++r)
                {
                    uint32_t b[4];
                    std::memcpy(b, r < 32 ? s.vf[r] : s.acc, 16);
                    std::printf("  %s%02d %08x %08x %08x %08x\n", r < 32 ? "vf" : "acc", r, b[0], b[1], b[2], b[3]);
                }
                uint32_t q[2];
                std::memcpy(q, &s.q, 4), std::memcpy(q + 1, &s.i, 4);
                std::printf("  q %08x i %08x pc %u\n", q[0], q[1], s.pc);
            };
            if (show)
            {
                std::printf("[%s] program %u, budgets %u %u %u\n", label, prog, budgets[0], budgets[1], budgets[2]);
                for (uint32_t i = 0; i < pairs; ++i)
                {
                    uint32_t lo, up;
                    std::memcpy(&lo, ref.code.data() + i * 8u, 4);
                    std::memcpy(&up, ref.code.data() + i * 8u + 4u, 4);
                    std::printf("  %02u: %08x %08x\n", i, up, lo);
                }
                registers(init);
            }
            for (int call = 0; call < calls; ++call)
            {
                runBoth(ref, fast, call != 0 && call != 3, 0u, budgets[call], gs, engine);
                if (show)
                    std::printf(" after call %d\n", call), registers(ref.vu.state());
                std::string d = diffState(ref.vu.state(), fast.vu.state());
                if (d.empty() && ref.data != fast.data)
                    d = "VU data memory";
                if (d.empty() && ref.sink.bytes != fast.sink.bytes)
                    d = "PATH1 output";
                if (!d.empty())
                {
                    std::printf("[%s] program %u call %d differs: %s\n", label, prog, call, d.c_str());
                    if (std::getenv("PS2X_VU1_FUZZ_DUMP")) // print the failing program
                    {
                        for (uint32_t i = 0; i < pairs; ++i)
                        {
                            uint32_t lo, up;
                            std::memcpy(&lo, ref.code.data() + i * 8u, 4);
                            std::memcpy(&up, ref.code.data() + i * 8u + 4u, 4);
                            std::printf("  %02u: %08x %08x\n", i, up, lo);
                        }
                        std::printf("  budgets %u %u %u; pc ref %u fast %u\n", budgets[0], budgets[1], budgets[2], ref.vu.state().pc, fast.vu.state().pc);
                    }
                    ++failures;
                    break;
                }
            }
            pairsRun += pairs;
        }
        std::printf("[%s] %u random programs compared (%llu pairs)\n", label, kPrograms, static_cast<unsigned long long>(pairsRun));
        return failures;
    }
}

void register_ps2_vu1_fast_tests()
{
    MiniTest::Case("PS2VU1Fast", [](TestCase &tc)
    {
        tc.Run("fast engine matches the reference bit for bit on random microprograms", [](TestCase &t)
        {
            t.Equals(fuzzPrograms(ps2vu::Engine::Fast, 0x5EEDu, 1500u, false, "vu1fast"), size_t(0),
                     "fast and reference engines must agree");
        });

        tc.Run("trace engine matches the reference bit for bit on random microprograms", [](TestCase &t)
        {
            // Same programs as above, then other seeds with every program run again from its start
            // and cut/resumed again (cached blocks, variants and block links are used the second time).
            size_t failures = fuzzPrograms(ps2vu::Engine::Trace, 0x5EEDu, 1500u, false, "vu1trace");
            failures += fuzzPrograms(ps2vu::Engine::Trace, 0x7EACEu, 1500u, true, "vu1trace-rerun");
            failures += fuzzPrograms(ps2vu::Engine::Fast, 0x7EACEu, 300u, true, "vu1fast-rerun");
            t.Equals(failures, size_t(0), "trace and reference engines must agree");
        });

        tc.Run("aot engine falls back to trace on code it has no generated blocks for", [](TestCase &t)
        {
            // Random microcode never matches a generated fingerprint (with or without PS2X_VU1_AOT_DIR):
            // every block must run on the trace engine and still match the reference.
            size_t failures = fuzzPrograms(ps2vu::Engine::Aot, 0xA07u, 800u, false, "vu1aot");
            failures += fuzzPrograms(ps2vu::Engine::Aot, 0xA07Eu, 400u, true, "vu1aot-rerun");
            t.Equals(failures, size_t(0), "aot and reference engines must agree");
        });

        tc.Run("OPMSUB and OPMULA wait for the lanes they read, not for the lanes they write", [](TestCase &t)
        {
            static const char *const names[] = {"reference", "fast", "trace", "aot"};
            const ps2vu::Engine engines[] = {ps2vu::Engine::Reference, ps2vu::Engine::Fast, ps2vu::Engine::Trace, ps2vu::Engine::Aot};
            for (int e = 0; e < 4; ++e)
                for (int k = 0; k < 12; ++k)
                {
                    const bool toAcc = k >= 6, writeFs = (k / 3) % 2 == 0;
                    const uint32_t lane = static_cast<uint32_t>(k % 3);
                    uint64_t all = 0, one = 0;
                    const float vAll = crossProductBehindWrite(engines[e], toAcc, writeFs, lane, 0xE, all);
                    const float vOne = crossProductBehindWrite(engines[e], toAcc, writeFs, lane, static_cast<uint8_t>(8u >> lane), one);
                    const float want = toAcc ? 35.0f : 965.0f;
                    char buf[160];
                    std::snprintf(buf, sizeof(buf), "%s %s.%c, %s written before: %g in %llu cycles, .xyz %g in %llu cycles, expected %g", names[e],
                                  toAcc ? "OPMULA" : "OPMSUB", "xyz"[lane], writeFs ? "vfs" : "vft", vOne, static_cast<unsigned long long>(one), vAll,
                                  static_cast<unsigned long long>(all), want);
                    t.IsTrue(vAll == want && vOne == want && one == all, buf);
                }
        });

        // PS2X_VU1_FUZZ_SEEDS=<n>: every engine on seed 0xA07 and on n other seeds, all programs counted.
        tc.Run("every engine on more seeds (only with PS2X_VU1_FUZZ_SEEDS)", [](TestCase &t)
        {
            const char *const text = std::getenv("PS2X_VU1_FUZZ_SEEDS");
            if (text == nullptr)
                return;
            static const char *const names[] = {"seeds-fast", "seeds-trace", "seeds-aot"};
            const ps2vu::Engine engines[] = {ps2vu::Engine::Fast, ps2vu::Engine::Trace, ps2vu::Engine::Aot};
            const uint32_t extra = static_cast<uint32_t>(std::strtoul(text, nullptr, 10));
            size_t failures = 0;
            for (int e = 0; e < 3; ++e)
                for (uint32_t k = 0; k <= extra; ++k)
                {
                    const uint32_t seed = k == 0u ? 0xA07u : 0xB000u + k * 0x101u;
                    const size_t n = fuzzPrograms(engines[e], seed, 800u, k != 0u, names[e], 800u);
                    std::printf("[%s] seed 0x%X: %zu of 800 programs differ\n", names[e], seed, n);
                    failures += n;
                }
            t.Equals(failures, size_t(0), "every engine must agree with the reference on every seed");
        });

        tc.Run("per-pair cost report", [](TestCase &t)
        {
            GS gs;
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "memory");
            uint8_t *code = mem.getVU1Code();
            uint8_t *data = mem.getVU1Data();
            struct Kind
            {
                const char *name;
                uint32_t lower, upper;
            };
            const Kind kinds[] = {
                {"nop", 0u, kUpperNop},
                {"add-indep", 0u, upper(0x28, 0xF, 2, 1, 3)},
                {"madd-bc", 0u, upper(0x08, 0xF, 2, 1, 3)},
                {"lq+mul", (2u << 16) | (0u << 11) | (0xFu << 21) | 5u, upper(0x2A, 0xF, 6, 7, 8)},
                {"iaddiu", (0x08u << 25) | (5u << 16) | (6u << 11) | 1u, kUpperNop},
            };
            constexpr uint32_t kPairs = 2000u;
            for (const Kind &k : kinds)
            {
                for (uint32_t i = 0; i < kPairs; ++i)
                {
                    uint32_t up = k.upper | (i + 2u == kPairs ? 0x40000000u : 0u);
                    std::memcpy(code + i * 8u, &k.lower, 4);
                    std::memcpy(code + i * 8u + 4u, &up, 4);
                }
                mem.markVU1CodeModified();
                double ns[3] = {0, 0, 0};
                for (int e = 0; e < 3; ++e)
                {
                    ps2vu::setEngineOverride(static_cast<ps2vu::Engine>(e)); // Reference, Fast, Trace
                    VU1Interpreter vu(VU1Interpreter::Unit::VU1);
                    for (int c = 1; c < 16; ++c)
                        for (int l = 0; l < 4; ++l)
                            vu.state().vf[c][l] = 1.0f + c + l;
                    for (int rep = 0; rep < 6; ++rep)
                    {
                        const auto t0 = std::chrono::steady_clock::now();
                        vu.execute(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &mem, 0u, 0u, 0u, 65536u);
                        if (rep)
                            ns[e] += static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
                    }
                }
                ps2vu::setEngineOverride(ps2vu::Engine::Default);
                std::printf("[vu1bench] %-10s ref %.1f ns/pair, fast %.1f ns/pair (%.1fx), trace %.1f ns/pair (%.1fx)\n", k.name,
                            ns[0] / 5 / kPairs, ns[1] / 5 / kPairs, ns[0] / ns[1], ns[2] / 5 / kPairs, ns[0] / ns[2]);
            }
        });

        tc.Run("RW-style transform loop: identical output and speed report", [](TestCase &t)
        {
            GS gs;
            PS2Memory mem;
            t.IsTrue(mem.initialize(), "memory");
            uint8_t *code = mem.getVU1Code();
            uint8_t *data = mem.getVU1Data();
            writeTransformProgram(code);
            mem.markVU1CodeModified();

            constexpr int kPrograms = 400;
            double ns[3] = {0, 0, 0};
            std::vector<uint8_t> outData[3];
            std::vector<uint8_t> outGif[3];
            VU1State outState[3];
            for (int e = 0; e < 3; ++e)
            {
                ps2vu::setEngineOverride(static_cast<ps2vu::Engine>(e)); // Reference, Fast, Trace
                VU1Interpreter vu(VU1Interpreter::Unit::VU1);
                Sink sink;
                ps2vu::setGifSinkOverride(Sink::fn, &sink);
                for (int n = 0; n < kPrograms; ++n)
                {
                    setupTransform(vu, data, static_cast<uint32_t>(n));
                    const auto t0 = std::chrono::steady_clock::now();
                    vu.execute(code, PS2_VU1_CODE_SIZE, data, PS2_VU1_DATA_SIZE, gs, &mem, 0u, 0u, 0u, 65536u);
                    ns[e] += static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
                }
                ps2vu::setGifSinkOverride(nullptr, nullptr);
                outData[e].assign(data, data + PS2_VU1_DATA_SIZE);
                outGif[e] = sink.bytes;
                outState[e] = vu.state();
            }
            ps2vu::setEngineOverride(ps2vu::Engine::Default);
            const double refUs = ns[0] / kPrograms / 1000.0, fastUs = ns[1] / kPrograms / 1000.0, traceUs = ns[2] / kPrograms / 1000.0;
            std::printf("[vu1bench] transform 64 verts (~%llu cycles): ref %.2f us/program, fast %.2f (%.1fx), trace %.2f (%.1fx)\n",
                        static_cast<unsigned long long>(outState[0].cycles / kPrograms), refUs, fastUs, refUs / fastUs, traceUs,
                        refUs / traceUs);
            for (int e = 1; e < 3; ++e)
            {
                t.IsTrue(outData[0] == outData[e], "VU data must match");
                t.IsTrue(outGif[0] == outGif[e], "PATH1 output must match");
                t.IsTrue(diffState(outState[0], outState[e]).empty(), "registers must match");
            }
            t.IsTrue(!outGif[0].empty(), "the program kicks a packet");
        });
    });
}
