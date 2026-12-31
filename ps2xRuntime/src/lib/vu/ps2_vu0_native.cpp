#include "ps2_vu0_native.h"

#include "ps2_vu1_capture.h"
#include "ps2_vu1_hle_impl.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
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

    // Program 0x3A0 (sphere against triangle) once more, with the operations alone. fmac asks after each one whether it is one
    // of the VU's special cases, which took two thirds of the time; with the numbers of this program that is known beforehand:
    //   - corners are 16 bits / 128 and normals 16 bits / 4096, and sphereFits has looked at the sphere: {0} or [2^-14, 2^16).
    //     So no result is near the upper end, and what is multiplied or added is 0 or at least 2^-70, except
    //   - squares of a distance (vf3 yz, vf26 yz) and the part of an edge (vf24 x), looked at after the run,
    //   - and a sum of 0 from products that are not 0, whose sign is asked for: looked at where the flags are made.
    // In such a case nothing is written, and the run is done the long way.
    // {0} or 2^-14 <= |x| < 2^16, and a radius in the same range.
    bool sphereFits(V sphere)
    {
        const __m128i a = _mm_and_si128(_mm_castps_si128(sphere), _mm_set1_epi32(0x7FFFFFFF));
        const __m128i in = _mm_and_si128(_mm_cmpgt_epi32(a, _mm_set1_epi32(((127 - 14) << 23) - 1)), _mm_cmplt_epi32(a, _mm_set1_epi32((127 + 16) << 23)));
        const int ok = _mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(in, _mm_cmpeq_epi32(_mm_castps_si128(sphere), _mm_setzero_si128()))));
        return ok == 15 && _mm_movemask_ps(sphere) < 8 && _mm_extract_epi32(a, 3) != 0;
    }

#if defined(PS2X_VU0_PROGRAMS_IN_PLACE) && !defined(USE_SSE2NEON)
#define PS2X_VU0_PLAIN 1
    namespace plain
    {
        bool s_doubt = false; // guest thread only
        struct FmacFlags // of its own, so that the calls below find the fmac here
        {
            uint32_t mac = 0u;
        };

        template <uint32_t AR>
        VU_INLINE V fmac(V s, V t, V a, uint32_t destC, FmacFlags *flags = nullptr)
        {
            constexpr bool cross = AR == AR_OPMSUB || AR == AR_OPMULA;
            constexpr bool product = AR == AR_MADD || AR == AR_MSUB || AR == AR_OPMSUB;
            V left = s, right = t;
            if constexpr (cross)
            {
                left = _mm_shuffle_ps(s, s, _MM_SHUFFLE(3, 0, 2, 1));
                right = _mm_shuffle_ps(t, t, _MM_SHUFFLE(3, 1, 0, 2));
            }
            V r, p;
            if constexpr (AR == AR_ADD) r = _mm_add_ps(left, right);
            else if constexpr (AR == AR_SUB) r = _mm_sub_ps(left, right);
            else p = _mm_mul_ps(left, right);
            if constexpr (AR == AR_MUL || AR == AR_OPMULA) r = p;
            else if constexpr (AR == AR_MADD) r = _mm_add_ps(a, p);
            else if constexpr (AR == AR_MSUB || AR == AR_OPMSUB) r = _mm_sub_ps(a, p);
            if (flags) // the program looks at the signs only
            {
                if constexpr (product)
                {
                    const V zero = _mm_setzero_ps();
                    if ((static_cast<uint32_t>(_mm_movemask_ps(_mm_and_ps(_mm_cmpeq_ps(r, zero), _mm_cmpneq_ps(p, zero)))) & destC) != 0u) [[unlikely]]
                        s_doubt = true;
                }
                flags->mac = static_cast<uint32_t>(kRev4[static_cast<uint32_t>(_mm_movemask_ps(r)) & destC]) << 4;
            }
            return r;
        }

        // Reads the registers in R5900Context and writes beside them.
        struct Vector
        {
            const __m128 *from;
            __m128 *to;
        };
        VU_INLINE V ld(Vector v) { return *v.from; }
        VU_INLINE void st(Vector v, V value) { *v.to = value; }
        struct Registers
        {
            struct Vectors
            {
                const __m128 *from;
                __m128 *to;
                Vector operator[](size_t i) const { return {from + i, to + i}; }
            };
            struct Integers
            {
                struct Register
                {
                    const uint16_t *from;
                    uint16_t *to;
                    operator int32_t() const { return static_cast<int16_t>(*from); }
                    void operator=(int32_t value) { *to = static_cast<uint16_t>(value); }
                };
                const uint16_t *from;
                uint16_t *to;
                Register operator[](size_t i) const { return {from + i, to + i}; }
            };
            Vectors vf;
            Integers vi;
            Vector acc;
            float q, i;
            uint32_t clip, status, pc;
        };

#include "ps2_vu0_native_programs.inc"

        // False: a special case, nothing was changed. The sphere (vf12) fits.
        VU_INLINE bool run(R5900Context &ctx)
        {
            __m128 vf[32], acc;
            uint16_t vi[16];
            Registers registers{{ctx.vu0_vf, vf}, {ctx.vi, vi}, {&ctx.vu0_acc, &acc}, ctx.vu0_q, ctx.vu0_i, ctx.vu0_clip_flags, ctx.vu0_status, 0u};
            s_doubt = false;
            run03a0(registers);
            // Not 0 and too small: as the factor of a product, the VU's rules could give another result.
            const V squares = _mm_shuffle_ps(vf[3], vf[26], _MM_SHUFFLE(2, 1, 2, 1)); // yz of both; none is negative
            const V zero = _mm_setzero_ps();
            const int tooSmall = _mm_movemask_ps(_mm_and_ps(_mm_cmplt_ps(squares, _mm_castsi128_ps(_mm_set1_epi32((127 - 78) << 23))), _mm_cmpneq_ps(squares, zero)));
            const V part = _mm_unpacklo_ps(vf[24], _mm_shuffle_ps(vf[21], vf[21], 0xFF)); // how far along the edge, its length squared
            const int tooShort = _mm_movemask_ps(_mm_cmplt_ps(_mm_andnot_ps(_mm_set1_ps(-0.0f), part), _mm_castsi128_ps(_mm_set1_epi32((127 - 64) << 23)))) & 3;
            if (s_doubt || tooSmall != 0 || (tooShort != 0 && (tooShort != 1 || lane(vf[24], 0) != 0.0f))) [[unlikely]]
                return false;
            for (int i = 1; i <= 10; ++i)
                ctx.vu0_vf[i] = vf[i];
            for (int i = 13; i <= 26; ++i)
                ctx.vu0_vf[i] = vf[i];
            for (int i = 1; i <= 8; ++i)
                ctx.vi[i] = vi[i];
            ctx.vi[15] = vi[15];
            ctx.vu0_acc = acc;
            ctx.vu0_q = registers.q;
            ctx.vu0_i = registers.i;
            ctx.vu0_clip_flags = registers.clip;
            ctx.vu0_pc = registers.pc;
            return true;
        }
    }
#endif
    // PS2X_VU0_PLAIN: 1 (default), 0 never, 2 only for the turns done ahead (to compare them with the long way: PS2X_VU0_AHEAD=2).
    const int s_plain = []() { const char *e = std::getenv("PS2X_VU0_PLAIN"); return e && e[0] >= '0' && e[0] <= '2' ? e[0] - '0' : 1; }();

#if defined(PS2X_VU0_PROGRAMS_IN_PLACE)
    // One run of program 0x3A0 on the registers in R5900Context. In FloatMode.
    VU_INLINE void runSphereTriangle(R5900Context &ctx, bool fits)
    {
#if defined(PS2X_VU0_PLAIN)
        if (fits && plain::run(ctx))
            return;
#endif
        InPlace registers(ctx);
        run03a0(registers);
    }
#endif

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
        if (startPC == 0x3A0u)
            runSphereTriangle(ctx, s_plain == 1 && sphereFits(ctx.vu0_vf[12]));
        else
            startPC == 0x20u ? run0020(registers) : run0068(registers);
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

    // Four turns of a triangle loop looked at together: which way program 0x3A0 goes for each, by the same operations on the
    // same numbers (rounding toward zero, one lane for each turn). All numbers lie in ranges where fmac needs none of its
    // special cases: vertices are 16 bits / 128, normals 16 bits / 4096, and sphereFits has looked at the sphere. What
    // could come too close to such a case is Unsure and runs one by one.
    struct FourTurns
    {
        enum Way : uint32_t
        {
            Far,    // the sphere does not reach the plane: ends at 0x468
            Corner, // nearest is a corner, too far away: 0x648
            Before, // nearest is an edge, before its start, too far away: 0x350
            Edge,   // nearest is an edge, too far away: 0x2c0
            Unsure, // a hit, or a special case
        };

        V px, py, pz, r;

        explicit FourTurns(V sphere)
            : px(_mm_shuffle_ps(sphere, sphere, 0x00)), py(_mm_shuffle_ps(sphere, sphere, 0x55)), pz(_mm_shuffle_ps(sphere, sphere, 0xAA)),
              r(_mm_shuffle_ps(sphere, sphere, 0xFF)) {}

        struct Three
        {
            V x, y, z;
        };
        static VU_INLINE Three minus(const Three &a, const Three &b) { return {_mm_sub_ps(a.x, b.x), _mm_sub_ps(a.y, b.y), _mm_sub_ps(a.z, b.z)}; }
        static VU_INLINE V select(V mask, V yes, V no) { return _mm_blendv_ps(no, yes, mask); }
        static VU_INLINE Three select(V mask, const Three &yes, const Three &no) { return {select(mask, yes.x, no.x), select(mask, yes.y, no.y), select(mask, yes.z, no.z)}; }
        static VU_INLINE V magnitude(V v) { return _mm_and_ps(v, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))); }
        static VU_INLINE V sumOfSquares(const Three &v)
        {
            return _mm_add_ps(_mm_add_ps(_mm_mul_ps(v.x, v.x), _mm_mul_ps(v.y, v.y)), _mm_mul_ps(v.z, v.z));
        }
        // Not 0, but so small that its square is no safe product (2^-78).
        static VU_INLINE V tiny(V v) { return _mm_and_ps(_mm_cmplt_ps(magnitude(v), _mm_set1_ps(1.0f / 274877906944.0f)), _mm_cmpneq_ps(v, _mm_setzero_ps())); }

        // Four times 16 bits from each address; x, y, z and the fourth of all four in a row.
        static VU_INLINE void load(const uint8_t *const at[4], V scaleXyz, V scaleW, Three &xyz, V *w)
        {
            const __m128i a = _mm_unpacklo_epi16(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(at[0])), _mm_loadl_epi64(reinterpret_cast<const __m128i *>(at[2])));
            const __m128i b = _mm_unpacklo_epi16(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(at[1])), _mm_loadl_epi64(reinterpret_cast<const __m128i *>(at[3])));
            const __m128i low = _mm_unpacklo_epi16(a, b), high = _mm_unpackhi_epi16(a, b); // x x x x y y y y; z z z z w w w w
            xyz.x = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepi16_epi32(low)), scaleXyz);
            xyz.y = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepi16_epi32(_mm_srli_si128(low, 8))), scaleXyz);
            xyz.z = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepi16_epi32(high)), scaleXyz);
            if (w)
                *w = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepi16_epi32(_mm_srli_si128(high, 8))), scaleW);
        }

        // Signs of the cross product (p - a) x side on the axes in `axes` against those of the normal: all the same?
        static VU_INLINE V inside(const Three &p, const Three &side, const Three &axes, const Three &n, V &unsure)
        {
            const V x = _mm_sub_ps(_mm_mul_ps(p.y, side.z), _mm_mul_ps(side.y, p.z));
            const V y = _mm_sub_ps(_mm_mul_ps(p.z, side.x), _mm_mul_ps(side.z, p.x));
            const V z = _mm_sub_ps(_mm_mul_ps(p.x, side.y), _mm_mul_ps(side.x, p.y));
            const V zero = _mm_setzero_ps();
            unsure = _mm_or_ps(unsure, _mm_or_ps(_mm_or_ps(_mm_and_ps(axes.x, _mm_cmpeq_ps(x, zero)), _mm_and_ps(axes.y, _mm_cmpeq_ps(y, zero))), _mm_and_ps(axes.z, _mm_cmpeq_ps(z, zero))));
            const V differs = _mm_or_ps(_mm_or_ps(_mm_and_ps(axes.x, _mm_xor_ps(x, n.x)), _mm_and_ps(axes.y, _mm_xor_ps(y, n.y))), _mm_and_ps(axes.z, _mm_xor_ps(z, n.z)));
            return _mm_castsi128_ps(_mm_cmpgt_epi32(_mm_castps_si128(differs), _mm_set1_epi32(-1))); // sign bit clear
        }

        // at[0..2]: the corners of the four triangles, at[3]: their planes.
        VU_INLINE void look(const uint8_t *at[4][4], uint32_t way[4]) const
        {
            const V scale = _mm_set1_ps(0.0078125f), zero = _mm_setzero_ps(), rr = _mm_mul_ps(r, r);
            Three n;
            V nw;
            load(at[3], _mm_castsi128_ps(_mm_set1_epi32(0x397fffd5)), scale, n, &nw);
            // 03e8, 0408 to 0420: the distance from the plane
            const V d = _mm_sub_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(px, n.x), _mm_mul_ps(py, n.y)), _mm_mul_ps(pz, n.z)), nw);
            const V reached = _mm_cmpgt_ps(r, magnitude(d)); // 0440
            const int nearBits = _mm_movemask_ps(reached);
            if (nearBits == 0)
            {
                way[0] = way[1] = way[2] = way[3] = Far;
                return;
            }
            Three a, b, c;
            load(at[0], scale, scale, a, nullptr);
            load(at[1], scale, scale, b, nullptr);
            load(at[2], scale, scale, c, nullptr);
            // 0448: the axes on which the normal is longer than 0.1
            const V limit = _mm_castsi128_ps(_mm_set1_epi32(0x3dcccccd));
            const Three axes{_mm_cmpgt_ps(magnitude(n.x), limit), _mm_cmpgt_ps(magnitude(n.y), limit), _mm_cmpgt_ps(magnitude(n.z), limit)};
            // 0458: the point of the plane below the sphere
            const Three foot{_mm_sub_ps(px, _mm_mul_ps(n.x, d)), _mm_sub_ps(py, _mm_mul_ps(n.y, d)), _mm_sub_ps(pz, _mm_mul_ps(n.z, d))};
            const Three ab = minus(b, a), bc = minus(c, b), ca = minus(a, c);
            V unsure = zero;
            const V in1 = inside(minus(foot, a), ab, axes, n, unsure); // 04c8, 04d0, 0520
            const V in2 = inside(minus(foot, b), bc, axes, n, unsure); // 0538
            const V in3 = inside(minus(foot, c), ca, axes, n, unsure); // 0550
            const V two = _mm_or_ps(_mm_or_ps(_mm_and_ps(in1, in2), _mm_and_ps(in2, in3)), _mm_and_ps(in1, in3));
            const V one = _mm_or_ps(_mm_or_ps(in1, in2), in3);
            const V all = _mm_and_ps(_mm_and_ps(in1, in2), in3);
            unsure = _mm_or_ps(unsure, _mm_or_ps(all, _mm_andnot_ps(one, _mm_castsi128_ps(_mm_set1_epi32(-1))))); // inside, or outside of all three
            // One: the corner (0530, 0548, 0560) and its distance (0648 to 06b8).
            const Three p{px, py, pz};
            const Three corner = select(in1, c, select(in2, a, b));
            const V cornerFar = _mm_cmple_ps(rr, sumOfSquares(minus(corner, p)));
            // Two: the edge that is left (05a0, 05d8), from 0228 on.
            const Three from = select(in1, select(in2, c, b), a), side = select(in1, select(in2, ca, bc), ab);
            const Three to = minus(p, from);
            const V along = _mm_add_ps(_mm_add_ps(_mm_mul_ps(to.x, side.x), _mm_mul_ps(to.y, side.y)), _mm_mul_ps(to.z, side.z)); // 0280
            const V length = sumOfSquares(side);
            const V before = _mm_cmplt_ps(along, zero);
            const V t = _mm_div_ps(along, length); // 02a8
            const Three on{_mm_add_ps(from.x, _mm_mul_ps(side.x, t)), _mm_add_ps(from.y, _mm_mul_ps(side.y, t)), _mm_add_ps(from.z, _mm_mul_ps(side.z, t))};
            const Three between = minus(on, p);
            const V behind = _mm_cmpgt_ps(t, _mm_set1_ps(1.0f)); // 02f0
            const Three end{_mm_sub_ps(_mm_add_ps(from.x, side.x), px), _mm_sub_ps(_mm_add_ps(from.y, side.y), py), _mm_sub_ps(_mm_add_ps(from.z, side.z), pz)};
            const Three nearest = select(before, to, select(behind, end, between));
            const V edgeFar = _mm_cmple_ps(rr, sumOfSquares(nearest)); // 0740
            // 02c8 and 0328: products that may be too small, or no edge at all
            const V tooSmall = _mm_or_ps(_mm_or_ps(tiny(between.x), tiny(between.y)), _mm_or_ps(tiny(between.z), _mm_cmplt_ps(t, _mm_set1_ps(1.0f / 1099511627776.0f))));
            const V edgeUnsure = _mm_or_ps(_mm_or_ps(_mm_cmpeq_ps(along, zero), _mm_cmpeq_ps(length, zero)), _mm_andnot_ps(before, tooSmall));
            unsure = _mm_or_ps(unsure, select(two, _mm_or_ps(edgeUnsure, _mm_andnot_ps(edgeFar, two)), _mm_andnot_ps(cornerFar, _mm_castsi128_ps(_mm_set1_epi32(-1)))));
            const int unsureBits = _mm_movemask_ps(unsure), twoBits = _mm_movemask_ps(two), beforeBits = _mm_movemask_ps(before);
            for (int i = 0; i < 4; ++i)
                way[i] = ((nearBits >> i) & 1) == 0 ? Far : ((unsureBits >> i) & 1) != 0 ? Unsure : ((twoBits >> i) & 1) == 0 ? Corner : ((beforeBits >> i) & 1) != 0 ? Before : Edge;
        }
    };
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
    struct Turn
    {
        const uint8_t *at[4]; // three corners, plane
    };
    // The next turn's numbers in memory, `ahead` turns after `index`; false: not all there.
    const auto find = [&](int32_t ahead, Turn &turn) {
        const int32_t next = index + ahead * loop.step;
        uint32_t corner[3], plane;
        if (loop.listed)
        {
            const uint32_t entry = list + static_cast<uint32_t>(next) * 4u;
            if (!word(entry, corner[0]) || !word(entry + 4u, corner[1]) || !word(entry + 8u, corner[2]) || !word(entry + 12u, plane))
                return false;
        }
        else
        {
            const uint32_t behind = face + static_cast<uint32_t>(ahead - 1) * 8u;
            uint16_t number[3];
            if (behind > PS2_RAM_SIZE - 16u)
                return false;
            std::memcpy(number, rdram + behind + 8u, sizeof(number));
            corner[0] = number[0], corner[1] = number[1], corner[2] = number[2];
            plane = static_cast<uint32_t>(next);
        }
        const uint32_t where[4] = {vertices + corner[0] * 6u, vertices + corner[1] * 6u, vertices + corner[2] * 6u, planes + plane * 8u};
        for (int i = 0; i < 4; ++i)
        {
            if (where[i] > PS2_RAM_SIZE - 8u)
                return false;
            turn.at[i] = rdram + where[i];
        }
        return true;
    };
    const V sphere = ctx.vu0_vf[12];
    const bool fits = sphereFits(sphere);
    const auto runTurn = [&](const Turn &turn) {
        ctx.vu0_vf[14] = packedVertex(turn.at[0]);
        ctx.vu0_vf[15] = packedVertex(turn.at[1]);
        ctx.vu0_vf[16] = packedVertex(turn.at[2]);
        ctx.vu0_vf[17] = _mm_castsi128_ps(_mm_cvtepi16_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(turn.at[3]))));
        runSphereTriangle(ctx, fits && s_plain != 0);
    };

    // Turns without a hit need not run: looking at four at a time says so. What they would have left in the registers comes from
    // running a few of them after all, in their order. A turn writes the same registers each time it goes the same way:
    //   - every way writes what Far writes; Edge writes what Before writes; Corner and the edges have some of their own;
    //   - the last two turns make up all of the clip flags, and vf4 takes over vf3 of the turn before.
    // So the last one of each way (Before only if after the last Edge) and the last two leave the registers as all of them would.
    Turn last[4], before{}, latest{};
    uint32_t lastAt[4] = {}, waiting = 0u; // turns put off, counted from 1; 0: none of this way
    const auto catchUp = [&]() {
        if (waiting == 0u)
            return;
        const FloatMode mode;
        struct
        {
            uint32_t at;
            const Turn *turn;
        } old[3];
        uint32_t olds = 0u;
        const auto add = [&](uint32_t way) {
            if (lastAt[way] == 0u || lastAt[way] + 1u >= waiting)
                return;
            uint32_t to = olds++;
            for (; to != 0u && old[to - 1u].at > lastAt[way]; --to)
                old[to] = old[to - 1u];
            old[to] = {lastAt[way], &last[way]};
        };
        add(FourTurns::Corner);
        add(FourTurns::Edge);
        if (lastAt[FourTurns::Before] > lastAt[FourTurns::Edge])
            add(FourTurns::Before);
        for (uint32_t i = 0u; i < olds; ++i)
            runTurn(*old[i].turn);
        if (waiting > 1u)
            runTurn(before);
        runTurn(latest);
        lastAt[0] = lastAt[1] = lastAt[2] = lastAt[3] = 0u;
        waiting = 0u;
    };

    static const bool s_four = []() { const char *e = std::getenv("PS2X_VU0_FOUR"); return e == nullptr || e[0] != '0'; }();
    const bool four = s_four && fits;
    const FourTurns turns(sphere);
    // One more turn is left to the game each time: it writes everything the skipped ones would have left behind.
    bool open = true;
    while (open && ctx.vi[1] == 0u && index < count - 2 * loop.step)
    {
        Turn next[4];
        const int32_t most = std::min(4, (count - 2 * loop.step - index + loop.step - 1) / loop.step);
        int32_t found = 0;
        while (found < most && find(found + 1, next[found]))
            ++found;
        open = found == most;
        if (found == 0)
            break;
        uint32_t way[4] = {FourTurns::Unsure, FourTurns::Unsure, FourTurns::Unsure, FourTurns::Unsure};
        if (four && found > 1)
        {
            const uint8_t *at[4][4];
            for (int32_t t = 0; t < 4; ++t)
                for (int i = 0; i < 4; ++i)
                    at[i][t] = next[std::min(t, found - 1)].at[i];
            const FloatMode mode;
            turns.look(at, way);
        }
        for (int32_t t = 0; t < found; ++t)
        {
            if (charge && runtime.eeCheckpointDue()) // the end of the turn; what is due stays due, and the game takes it at its next check
            {
                open = false;
                break;
            }
            index += loop.step;
            face += 8u;
            ++done;
            before = latest;
            latest = next[t];
            ++waiting;
            if (way[t] != FourTurns::Unsure)
            {
                last[way[t]] = latest;
                lastAt[way[t]] = waiting;
                continue;
            }
            catchUp();
            if (ctx.vi[1] != 0u)
                break;
        }
    }
    catchUp();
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
