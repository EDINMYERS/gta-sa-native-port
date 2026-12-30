#include "ps2_vu0_native.h"

#include "ps2_vu1_capture.h"
#include "ps2_vu1_hle_impl.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

namespace ps2vu
{
namespace
{
    using namespace hle;
    using V = __m128;

    // The host mode of RunMode without fesetround: it costs as much as a third of a program.
    class FloatMode
    {
    public:
#if !defined(USE_SSE2NEON)
        FloatMode() : m_csr(_mm_getcsr()) { _mm_setcsr(m_csr | kCsrFtzDaz | 0x6000u); }
        ~FloatMode() { _mm_setcsr(m_csr); }

    private:
        uint32_t m_csr;
#else
    private:
        RunMode m_mode;
#endif
    };

    template <uint32_t M>
    VU_INLINE V pick(V a, V b)
    {
        return _mm_blend_ps(a, b, static_cast<int>(M));
    }

    VU_INLINE V vabs(V v) { return _mm_and_ps(normPs(v), _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))); }

    VU_INLINE float floatBits(uint32_t bits)
    {
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }

    // CLIPw.xyz: the six bits of one instruction (+x -x +y -y +z -z).
    VU_INLINE uint32_t clipBits(V v, V t)
    {
        static constexpr uint8_t kSpread[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
        const uint32_t w = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(_mm_shuffle_ps(t, t, 0xFF))));
        const __m128i limit = _mm_set1_epi32((w & 0x7F800000u) != 0u ? static_cast<int32_t>(w & 0x7FFFFFFFu) : 0x007FFFFF);
        const __m128i bits = _mm_castps_si128(v);
        const __m128i negated = _mm_xor_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        const int above = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(bits, limit))) & 7;
        const int below = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(negated, limit))) & 7;
        return kSpread[above] | (static_cast<uint32_t>(kSpread[below]) << 1);
    }

    VU_INLINE float vuSqrt(float raw, uint32_t &di)
    {
        const float v = normalizeOperand(raw);
        di = v < 0.0f ? 0x10u : 0u;
        return std::sqrt(std::fabs(v));
    }

    VU_INLINE float vuRsqrt(float numRaw, float radRaw, uint32_t &di)
    {
        const float num = normalizeOperand(numRaw);
        const float rad = normalizeOperand(radRaw);
        const float den = std::sqrt(std::fabs(rad));
        di = rad < 0.0f ? 0x10u : 0u;
        if (den != 0.0f)
            return normalizeResult(num / den);
        di = num == 0.0f ? 0x10u : 0x20u;
        return normalizeResult(std::signbit(num) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max());
    }

#if defined(PS2X_VU0_PROGRAMS)
    // The registers in R5900Context with the names the programs use.
    struct InPlace
    {
        struct IntegerRegisters
        {
            struct Register
            {
                uint16_t &bits;
                operator int32_t() const { return static_cast<int16_t>(bits); }
                void operator=(int32_t value) { bits = static_cast<uint16_t>(value); }
            };
            uint16_t *first;
            Register operator[](size_t i) const { return {first[i]}; }
        };
        explicit InPlace(R5900Context &ctx)
            : vf(ctx.vu0_vf), vi{ctx.vi}, acc(ctx.vu0_acc), q(ctx.vu0_q), i(ctx.vu0_i), clip(ctx.vu0_clip_flags), mac(ctx.vu0_mac_flags),
              status(ctx.vu0_status), pc(ctx.vu0_pc) {}
        __m128 *vf;
        IntegerRegisters vi;
        __m128 &acc;
        float &q, &i;
        uint32_t &clip, &mac;
        uint32_t status;
        uint32_t &pc;
    };
    using hle::ld;
    using hle::st;
    VU_INLINE V ld(const __m128 &v) { return v; }
    VU_INLINE void st(__m128 &to, V v) { to = v; }

#include "ps2_vu0_native_programs.inc"

    // The image the programs were taken from (GTA SA, SLUS_209.46), by the hash of all 4 KB.
    constexpr uint64_t kCollisionImage = 0x9073e08442b0e318ull;
    constexpr uint32_t kImageBytes = 4096u;

    struct
    {
        uint8_t code[kImageBytes];
        bool known = false, ours = false;
        const uint8_t *at = nullptr;
        uint64_t generation = 0; // of the last comparison, see PS2Memory::getVU0CodeGeneration; 0: compare each time
    } s_image;

    // Whether `code` is that image. The code can be loaded anew at any time, so it is compared with a copy before each run.
    bool isCollisionImage(const uint8_t *code, uint64_t generation)
    {
        if (generation != 0u && generation == s_image.generation && code == s_image.at)
            return s_image.ours;
        s_image.generation = generation;
        s_image.at = code;
        if (s_image.known && std::memcmp(s_image.code, code, s_image.ours ? kProgramBytes : kImageBytes) == 0)
            return s_image.ours;
        std::memcpy(s_image.code, code, kImageBytes);
        s_image.ours = hash64(code, kImageBytes) == kCollisionImage;
        s_image.known = true;
        return s_image.ours;
    }
#endif
}

uint32_t vu0NativeMode() noexcept
{
    static const uint32_t s_mode = []() -> uint32_t
    {
        const char *e = std::getenv("PS2X_VU0_NATIVE");
        return e && e[0] >= '0' && e[0] <= '2' ? static_cast<uint32_t>(e[0] - '0') : 1u;
    }();
    return s_mode;
}

bool runVu0Native(VU1State &state, const uint8_t *code, uint32_t codeSize, uint32_t startPC, uint64_t *cycles, uint64_t generation)
{
#if defined(PS2X_VU0_PROGRAMS)
    if (codeSize != kImageBytes || (startPC != 0x20u && startPC != 0x68u && startPC != 0x3A0u) || !isCollisionImage(code, generation))
        return false;
    const FloatMode mode;
    const uint32_t ran = startPC == 0x3A0u ? run03a0(state) : startPC == 0x20u ? run0020(state) : run0068(state);
    if (cycles)
        *cycles = ran;
    return true;
#else
    (void)state, (void)code, (void)codeSize, (void)startPC, (void)cycles;
    return false;
#endif
}

bool runVu0InPlace(R5900Context &ctx, const uint8_t *code, uint32_t codeSize, uint32_t startPC, uint64_t generation)
{
#if defined(PS2X_VU0_PROGRAMS_IN_PLACE)
    static const bool s_on = []() { const char *e = std::getenv("PS2X_VU0_IN_PLACE"); return e == nullptr || e[0] != '0'; }();
    if (!s_on || codeSize != kImageBytes || (startPC != 0x20u && startPC != 0x68u && startPC != 0x3A0u) || !isCollisionImage(code, generation))
        return false;
    ctx.vu0_vf[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
    ctx.vi[0] = 0u;
    {
        const FloatMode mode;
        InPlace registers(ctx);
        startPC == 0x3A0u ? run03a0(registers) : startPC == 0x20u ? run0020(registers) : run0068(registers);
    }
    // What the copy back from an engine's state does besides (copyVu0StateToContext in ps2_runtime.cpp).
    ctx.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(0x3F800000u | (static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(ctx.vu0_r))) & 0x007FFFFFu))));
    ctx.vu0_clip_flags2 = ctx.vu0_clip_flags;
    ctx.vu0_tpc = ctx.vu0_pc;
    ctx.vu0_vpu_stat &= 0xFF00u;
    ctx.vu0_vpu_stat2 = 0u;
    return true;
#else
    (void)ctx, (void)code, (void)codeSize, (void)startPC, (void)generation;
    return false;
#endif
}

#if defined(PS2X_VU0_PROGRAMS_IN_PLACE)
namespace
{
    // The loops of CCollision::ProcessColModels (SLUS_209.46) that take one sphere through a list of triangles. Each turn loads the
    // next triangle, looks at the result for the one before and starts program 0x3A0. Known by their code.
    struct TriangleLoop
    {
        uint32_t callPc;    // the VCALLMS in the loop
        uint32_t index;     // register: number of the triangle, times `step`
        int32_t step;
        bool listed;        // a list of [vertex, vertex, vertex, triangle] with 32 bits each, else the faces of the model with 16 bits
        uint32_t face, vertices, planes, count; // registers, for the faces; count 32: 16 bits at 4 behind s4
        std::array<std::array<uint32_t, 2>, 8> code; // address, instruction
    };
    constexpr TriangleLoop kTriangleLoops[] = {
        {0x124A60u, 19u, 4, true, 0u, 0u, 0u, 0u,
         {{{0x124800u, 0x8FA70190u}, {0x124804u, 0x00134080u}, {0x12480Cu, 0x8D07000Cu}, {0x124820u, 0x8FA70140u},
           {0x12483Cu, 0x8FA80150u}, {0x124A64u, 0x26730004u}, {0x124A68u, 0x8FA70120u}, {0x124A70u, 0x14E0FF63u}}}},
        {0x1258ACu, 18u, 4, true, 0u, 0u, 0u, 0u,
         {{{0x125598u, 0x00121880u}, {0x12559Cu, 0x8FA20190u}, {0x1255A4u, 0x8C62000Cu}, {0x1255B8u, 0x8FA20140u},
           {0x1255D4u, 0x8FA30150u}, {0x1258B0u, 0x26520004u}, {0x1258B8u, 0x8FA20120u}, {0x1258C0u, 0x1440FF33u}}}},
        {0x123964u, 7u, 1, false, 13u, 6u, 24u, 15u, // seven of ten runs
         {{{0x123860u, 0x01A0602Du}, {0x123864u, 0x25AD0008u}, {0x123868u, 0x95AB0004u}, {0x1238A0u, 0x00C84821u},
           {0x1238ECu, 0x000740C0u}, {0x1238F0u, 0x03085821u}, {0x123980u, 0x24E70001u}, {0x12398Cu, 0x1500FFB4u}}}},
        {0x1265FCu, 19u, 1, false, 6u, 23u, 13u, 32u,
         {{{0x1264E8u, 0x00C0282Du}, {0x1264ECu, 0x24C60008u}, {0x1264F0u, 0x94C90004u}, {0x126514u, 0x02E75821u},
           {0x126574u, 0x001310C0u}, {0x126578u, 0x01A21021u}, {0x126610u, 0x26730001u}, {0x126620u, 0x1440FFB1u}}}},
    };

    // -1: not one of the loops.
    int triangleLoopAt(uint32_t pc, const uint8_t *rdram)
    {
        static std::array<int8_t, std::size(kTriangleLoops)> s_known{}; // 0: not looked at, 1: this code, -1: other code
        for (size_t n = 0; n < std::size(kTriangleLoops); ++n)
        {
            if (kTriangleLoops[n].callPc != pc)
                continue;
            if (s_known[n] == 0)
            {
                bool same = true;
                for (const auto &[address, instruction] : kTriangleLoops[n].code)
                    same = same && std::memcmp(rdram + address, &instruction, 4u) == 0;
                s_known[n] = same ? 1 : -1;
            }
            return s_known[n] > 0 ? static_cast<int>(n) : -1;
        }
        return -1;
    }

    // LH, LH, LH and two PEXTLW: x, y, z and the sign of y.
    VU_INLINE V packedVertex(const uint8_t *at)
    {
        int16_t v[3];
        std::memcpy(v, at, sizeof(v));
        return _mm_castsi128_ps(_mm_setr_epi32(v[0], v[1], v[2], v[1] < 0 ? -1 : 0));
    }
}
#endif

uint32_t runVu0Ahead(R5900Context &ctx, uint8_t *rdram, PS2Runtime &runtime, bool charge)
{
#if defined(PS2X_VU0_PROGRAMS_IN_PLACE)
    if (ctx.vi[1] != 0u) // a hit: the game has to look at it
        return 0u;
    const int which = triangleLoopAt(ctx.pc, rdram);
    if (which < 0)
        return 0u;
    const TriangleLoop &loop = kTriangleLoops[which];
    const auto at = [&](uint32_t address, uint32_t bytes) -> const uint8_t * {
        return address <= PS2_RAM_SIZE - bytes ? rdram + address : Ps2ScratchpadAt(&runtime, address, bytes);
    };
    const auto word = [&](uint32_t address, uint32_t &value) {
        const uint8_t *from = (address & 3u) == 0u ? at(address, 4u) : nullptr;
        if (from)
            std::memcpy(&value, from, 4u);
        return from != nullptr;
    };
    const auto gpr = [&](uint32_t n) { return static_cast<uint32_t>(_mm_cvtsi128_si32(ctx.r[n])); };
    const auto setGpr = [&](uint32_t n, uint32_t value) {
        ctx.r[n] = _mm_unpacklo_epi64(_mm_cvtsi64_si128(static_cast<int32_t>(value)), _mm_unpackhi_epi64(ctx.r[n], ctx.r[n]));
    };

    const uint32_t sp = gpr(29u);
    uint32_t list = 0u, vertices = 0u, planes = 0u, face = 0u;
    int32_t count = 0;
    if (loop.listed)
    {
        uint32_t value = 0u;
        if (!word(sp + 0x190u, list) || !word(sp + 0x150u, vertices) || !word(sp + 0x140u, planes) || !word(sp + 0x120u, value))
            return 0u;
        count = static_cast<int32_t>(value);
    }
    else
    {
        if (loop.count < 32u)
            count = static_cast<int32_t>(gpr(loop.count));
        else
        {
            const uint8_t *number = (gpr(20u) & 1u) == 0u ? at(gpr(20u) + 4u, 2u) : nullptr;
            int16_t value = 0;
            if (!number)
                return 0u;
            std::memcpy(&value, number, 2u);
            count = value;
        }
        vertices = gpr(loop.vertices);
        planes = gpr(loop.planes);
        face = gpr(loop.face);
    }
    if (((vertices | planes | face) & 1u) != 0u)
        return 0u;

    int32_t index = static_cast<int32_t>(gpr(loop.index));
    uint32_t done = 0u;
    // One more turn is left to the game each time: it writes everything the skipped ones would have left behind.
    while (ctx.vi[1] == 0u && index < count - 2 * loop.step)
    {
        const int32_t next = index + loop.step;
        uint32_t corner[3], plane;
        if (loop.listed)
        {
            const uint32_t entry = list + static_cast<uint32_t>(next) * 4u;
            if (!word(entry, corner[0]) || !word(entry + 4u, corner[1]) || !word(entry + 8u, corner[2]) || !word(entry + 12u, plane))
                break;
        }
        else
        {
            const uint8_t *from = face <= PS2_RAM_SIZE - 16u ? rdram + face + 8u : nullptr;
            uint16_t number[3];
            if (!from)
                break;
            std::memcpy(number, from, sizeof(number));
            corner[0] = number[0], corner[1] = number[1], corner[2] = number[2];
            plane = static_cast<uint32_t>(next);
        }
        const uint32_t where[4] = {vertices + corner[0] * 6u, vertices + corner[1] * 6u, vertices + corner[2] * 6u, planes + plane * 8u};
        if (where[0] > PS2_RAM_SIZE - 8u || where[1] > PS2_RAM_SIZE - 8u || where[2] > PS2_RAM_SIZE - 8u || where[3] > PS2_RAM_SIZE - 8u)
            break;
        if (charge && runtime.eeCheckpointDue()) // the end of the turn; what is due stays due, and the game takes it at its next check
            break;
        index = next;
        face += 8u;
        ++done;
        ctx.vu0_vf[14] = packedVertex(rdram + where[0]);
        ctx.vu0_vf[15] = packedVertex(rdram + where[1]);
        ctx.vu0_vf[16] = packedVertex(rdram + where[2]);
        int16_t p[4];
        std::memcpy(p, rdram + where[3], sizeof(p));
        ctx.vu0_vf[17] = _mm_castsi128_ps(_mm_setr_epi32(p[0], p[1], p[2], p[3]));
        const FloatMode mode;
        InPlace registers(ctx);
        run03a0(registers);
    }
    if (done != 0u)
    {
        setGpr(loop.index, static_cast<uint32_t>(index));
        if (!loop.listed)
            setGpr(loop.face, face);
        ctx.vu0_clip_flags2 = ctx.vu0_clip_flags;
        ctx.vu0_tpc = ctx.vu0_pc;
    }
    return done;
#else
    (void)ctx, (void)rdram, (void)runtime, (void)charge;
    return 0u;
#endif
}

void compareVu0Ahead(const R5900Context &ctx, uint8_t *rdram, PS2Runtime &runtime)
{
    static struct
    {
        R5900Context end;
        uint32_t pc = 0u, sp = 0u, left = 0u;
    } s_expected;
    static uint64_t s_loops = 0u, s_turns = 0u, s_differ = 0u, s_dropped = 0u;
    const uint32_t sp = static_cast<uint32_t>(_mm_cvtsi128_si32(ctx.r[29]));
    if (s_expected.left != 0u)
    {
        if (s_expected.pc != ctx.pc || s_expected.sp != sp)
        {
            ++s_dropped; // the game did something else first
            s_expected.left = 0u;
        }
        else if (--s_expected.left == 0u)
        {
            const R5900Context &e = s_expected.end;
            const auto low = [](__m128i v) { return _mm_cvtsi128_si64(v); };
            const bool same = std::memcmp(e.vu0_vf, ctx.vu0_vf, sizeof(ctx.vu0_vf)) == 0 && std::memcmp(e.vi, ctx.vi, sizeof(ctx.vi)) == 0 &&
                              std::memcmp(&e.vu0_acc, &ctx.vu0_acc, 16) == 0 && std::memcmp(&e.vu0_q, &ctx.vu0_q, 4) == 0 &&
                              std::memcmp(&e.vu0_i, &ctx.vu0_i, 4) == 0 && e.vu0_clip_flags == ctx.vu0_clip_flags &&
                              low(e.r[18]) == low(ctx.r[18]) && low(e.r[19]) == low(ctx.r[19]) && low(e.r[6]) == low(ctx.r[6]) &&
                              low(e.r[13]) == low(ctx.r[13]) && (ctx.pc != 0x123964u || low(e.r[7]) == low(ctx.r[7])); // a3 is a scratch register elsewhere
            ++s_loops;
            if (!same && ++s_differ <= 10u)
                std::fprintf(stderr, "[vu0:ahead] differs at %x: s2 %x/%x s3 %x/%x a2 %x/%x vi1 %x/%x\n", ctx.pc, (unsigned)low(e.r[18]), (unsigned)low(ctx.r[18]),
                             (unsigned)low(e.r[19]), (unsigned)low(ctx.r[19]), (unsigned)low(e.r[6]), (unsigned)low(ctx.r[6]), e.vi[1], ctx.vi[1]);
            if (s_loops % 50'000u == 0u)
                std::fprintf(stderr, "[vu0:ahead] %llu loops with %llu turns compared, %llu differ, %llu dropped\n", static_cast<unsigned long long>(s_loops),
                             static_cast<unsigned long long>(s_turns), static_cast<unsigned long long>(s_differ), static_cast<unsigned long long>(s_dropped));
        }
    }
    if (s_expected.left == 0u)
    {
        s_expected.end = ctx;
        s_expected.pc = ctx.pc;
        s_expected.sp = sp;
        s_expected.left = runVu0Ahead(s_expected.end, rdram, runtime, false);
        s_turns += s_expected.left;
    }
}

void compareVu0InPlace(const R5900Context &engine, const R5900Context &inPlace, bool taken)
{
    static uint64_t s_runs = 0u, s_taken = 0u, s_differ = 0u;
    ++s_runs;
    if (taken)
    {
        ++s_taken;
        const bool same = std::memcmp(engine.vu0_vf, inPlace.vu0_vf, sizeof(engine.vu0_vf)) == 0 && std::memcmp(engine.vi, inPlace.vi, sizeof(engine.vi)) == 0 &&
                          std::memcmp(&engine.vu0_acc, &inPlace.vu0_acc, 16) == 0 && std::memcmp(&engine.vu0_r, &inPlace.vu0_r, 16) == 0 &&
                          std::memcmp(&engine.vu0_i, &inPlace.vu0_i, 4) == 0 && std::memcmp(&engine.vu0_q, &inPlace.vu0_q, 4) == 0 &&
                          engine.vu0_clip_flags == inPlace.vu0_clip_flags &&
                          engine.vu0_clip_flags2 == inPlace.vu0_clip_flags2 && engine.vu0_pc == inPlace.vu0_pc &&
                          engine.vu0_tpc == inPlace.vu0_tpc && engine.vu0_vpu_stat == inPlace.vu0_vpu_stat && engine.vu0_vpu_stat2 == inPlace.vu0_vpu_stat2;
        if (!same && ++s_differ <= 10u)
        {
            std::fprintf(stderr, "[vu0:in place] differs, run %llu:", static_cast<unsigned long long>(s_runs));
            for (int i = 0; i < 32; ++i)
                if (std::memcmp(&engine.vu0_vf[i], &inPlace.vu0_vf[i], 16) != 0)
                    std::fprintf(stderr, " vf%d", i);
            for (int i = 0; i < 16; ++i)
                if (engine.vi[i] != inPlace.vi[i])
                    std::fprintf(stderr, " vi%d %x/%x", i, engine.vi[i], inPlace.vi[i]);
            std::fprintf(stderr, " mac %x/%x clip %x/%x status %x/%x pc %x/%x\n", engine.vu0_mac_flags, inPlace.vu0_mac_flags, engine.vu0_clip_flags,
                         inPlace.vu0_clip_flags, engine.vu0_status, inPlace.vu0_status, engine.vu0_pc, inPlace.vu0_pc);
        }
    }
    if ((s_runs % 1'000'000u) == 0u)
        std::fprintf(stderr, "[vu0:in place] %llu runs, %llu in place, %llu differ\n", static_cast<unsigned long long>(s_runs),
                     static_cast<unsigned long long>(s_taken), static_cast<unsigned long long>(s_differ));
}

bool compareVu0Runs(const VU1State &engine, const VU1State &native, uint32_t startPC)
{
    static uint64_t s_runs = 0u, s_differ = 0u;
    ++s_runs;
    const bool same = std::memcmp(engine.vf, native.vf, sizeof(engine.vf)) == 0 && std::memcmp(engine.vi, native.vi, sizeof(engine.vi)) == 0 &&
                      std::memcmp(engine.acc, native.acc, sizeof(engine.acc)) == 0 && std::memcmp(&engine.q, &native.q, 4) == 0 &&
                      std::memcmp(&engine.p, &native.p, 4) == 0 && std::memcmp(&engine.i, &native.i, 4) == 0 && engine.r == native.r &&
                      engine.clip == native.clip &&
                      engine.pc == native.pc && !engine.stoppedByD && !engine.stoppedByT;
    if (!same && ++s_differ <= 20u)
        std::fprintf(stderr, "[vu0:native] differs: program 0x%x, run %llu\n", startPC, static_cast<unsigned long long>(s_runs));
    if ((s_runs % 1'000'000u) == 0u)
        std::fprintf(stderr, "[vu0:native] %llu runs compared, %llu differ\n", static_cast<unsigned long long>(s_runs),
                     static_cast<unsigned long long>(s_differ));
    return same;
}
}
