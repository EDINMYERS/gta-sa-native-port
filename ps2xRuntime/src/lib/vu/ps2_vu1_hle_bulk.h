#ifndef PS2_VU1_HLE_BULK_H
#define PS2_VU1_HLE_BULK_H

// Internal: whole-loop versions of the hot stages of the RenderWare pipelines, for the VU1 HLE programs.
//
// The programs are transcribed pair by pair, so that every register ends as on the VU. Here the same arithmetic is done
// directly on local vectors, for the first vertices of a batch only: the transcription then does the last 4 or more, which is
// a whole round of each of its loops, so it leaves the registers exactly as if it had done all. (The callers that know
// which registers count set those themselves and do every vertex here.)
//
// Exactness (host in RunMode: round toward zero, FTZ, DAZ). With finite operands each step gives the VU's result unless
// it overflows, underflows or divides by zero, and those leave their mark in MXCSR: Guard checks it once per stage. The
// remaining case is a MADD / MSUB whose product is non-zero but below 2^-102 (its rounding error could decide the sign
// of a cancelled sum, see fmac): excluded by the range of the constants (checked on entry) times integers / 1024, or
// tested (cull). When a check fails the stage returns false, and the run is started over without this file.

#include "ps2_vu1_hle_impl.h"

#include <cstdlib>

namespace ps2vu
{
namespace hle
{
namespace bulk
{
    // Vertices the bulk loops may take of n: a multiple of 4, leaving at least 4; 0 when there are too few.
    VU_INLINE int32_t count(const Ctx &ctx, int32_t n) { return ctx.bulk && n >= 8 ? (n - 4) & ~3 : 0; }

    class Guard
    {
    public:
#if !defined(USE_SSE2NEON)
        Guard() { _mm_setcsr(_mm_getcsr() & ~0x3Fu); }
        bool ok() const { return (_mm_getcsr() & 0x1Cu) == 0u; } // underflow, overflow, divide by zero
#else
        bool ok() const { return false; }
#endif
    };

    // Every lane in compMask is 0 (or denormal, read as 0) or of a magnitude in [2^lo, 2^hi).
    VU_INLINE bool inRange(__m128 v, uint32_t compMask, int32_t lo, int32_t hi)
    {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7FFFFFFF));
        const __m128i zero = _mm_cmplt_epi32(a, _mm_set1_epi32(0x00800000));
        const __m128i in = _mm_andnot_si128(_mm_cmplt_epi32(a, _mm_set1_epi32((127 + lo) << 23)),
                                            _mm_cmplt_epi32(a, _mm_set1_epi32((127 + hi) << 23)));
        const uint32_t good = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(zero, in))));
        return (good & compMask) == compMask;
    }
    VU_INLINE bool matrixOk(const __m128 *m, uint32_t compMask)
    {
        return inRange(m[0], compMask, -60, 60) && inRange(m[1], compMask, -60, 60) && inRange(m[2], compMask, -60, 60) &&
               inRange(m[3], compMask, -60, 60);
    }
    VU_INLINE uint32_t bitsOf(__m128 v, uint32_t c)
    {
        alignas(16) uint32_t t[4];
        _mm_store_ps(reinterpret_cast<float *>(t), v);
        return t[c];
    }
    // The whole vertex range is contiguous in data memory (no wrap at its end).
    VU_INLINE bool contiguous(const Ctx &ctx, int32_t qword, int32_t qwords)
    {
        return qword >= 0 && qwords >= 0 && static_cast<uint32_t>(qword + qwords) * 16u <= ctx.dataSize;
    }

    // dst.xyz (or the lanes of m) = src, the rest kept.
    VU_INLINE void storeMasked(float *p, __m128 v, __m128 m) { _mm_storeu_ps(p, _mm_or_ps(_mm_and_ps(m, v), _mm_andnot_ps(m, _mm_loadu_ps(p)))); }

    // ---- decompression ------------------------------------------------------------------------------------------
    //
    // buildingDN: 3 qwords a vertex, in place: position / 128, uv / 4096, two 8-bit colours per component blended by t,
    // times scale plus ambient, clamped to 255.
    VU_NOINLINE inline void decompressDayNightLoop(float *p, int32_t verts, __m128 t, __m128 ambient, __m128 scale)
    {
        const __m128 xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)), xy = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, 0, 0));
        const __m128 posScale = _mm_set1_ps(1.0f / 128.0f), uvScale = _mm_set1_ps(1.0f / 4096.0f);
        const __m128 k256 = _mm_set1_ps(256.0f), kInv256 = _mm_set1_ps(1.0f / 256.0f), k255 = _mm_set1_ps(255.0f);
        const auto ints = [](const float *q) { return _mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(q))); };
        for (int32_t i = 0; i < verts; ++i, p += 12)
        {
            storeMasked(p, _mm_mul_ps(ints(p), posScale), xyz);
            storeMasked(p + 4, _mm_mul_ps(ints(p + 4), uvScale), xy);
            const __m128 c = ints(p + 8);
            const __m128 hi = _mm_cvtepi32_ps(_mm_cvttps_epi32(_mm_mul_ps(c, kInv256)));
            const __m128 lo = _mm_sub_ps(c, _mm_mul_ps(hi, k256));
            __m128 r = _mm_add_ps(_mm_sub_ps(lo, _mm_mul_ps(lo, t)), _mm_mul_ps(hi, t));
            r = _mm_add_ps(ambient, _mm_mul_ps(r, scale));
            _mm_storeu_ps(p + 8, _mm_min_ps(r, k255));
        }
    }
    VU_INLINE bool decompressDayNight(Ctx &ctx, int32_t qword, int32_t verts)
    {
        const __m128 zero = _mm_setzero_ps();
        const __m128 k974 = ctx.load(974), scale = ctx.load(1019), k975 = ctx.load(975), k1020 = ctx.load(1020);
        if (!contiguous(ctx, qword, verts * 3) || !inRange(k974, 0x3u, -30, 30) || !inRange(scale, 0xFu, -30, 30) ||
            !inRange(k975, 0x7u, -30, 30) || !inRange(k1020, 0x1u, -30, 30))
            return false;
        Guard guard;
        ctx.willWrite(qword, verts * 3);
        const __m128 t = blend(_mm_add_ps(zero, bc(k974, 0)), _mm_mul_ps(bc(k974, 1), _mm_set1_ps(1.0f)), 0x8u);
        const __m128 ambient = blend(zero, _mm_mul_ps(k975, bc(k1020, 0)), 0x7u);
        decompressDayNightLoop(ctx.qf(qword), verts, t, ambient, scale);
        return guard.ok();
    }

    // worldA: the same vertices with one colour.
    VU_NOINLINE inline void decompressColourLoop(float *p, int32_t verts, __m128 ambient, __m128 scale)
    {
        const __m128 xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)), xy = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, 0, 0));
        const __m128 posScale = _mm_set1_ps(1.0f / 128.0f), uvScale = _mm_set1_ps(1.0f / 4096.0f), k255 = _mm_set1_ps(255.0f);
        const auto ints = [](const float *q) { return _mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(q))); };
        for (int32_t i = 0; i < verts; ++i, p += 12)
        {
            storeMasked(p, _mm_mul_ps(ints(p), posScale), xyz);
            storeMasked(p + 4, _mm_mul_ps(ints(p + 4), uvScale), xy);
            _mm_storeu_ps(p + 8, _mm_min_ps(_mm_add_ps(ambient, _mm_mul_ps(ints(p + 8), scale)), k255));
        }
    }
    VU_INLINE bool decompressColour(Ctx &ctx, int32_t qword, int32_t verts)
    {
        const __m128 scale = ctx.load(1019), k975 = ctx.load(975), k1020 = ctx.load(1020);
        if (!contiguous(ctx, qword, verts * 3) || !inRange(scale, 0xFu, -30, 30) || !inRange(k975, 0x7u, -30, 30) || !inRange(k1020, 0x1u, -30, 30))
            return false;
        Guard guard;
        ctx.willWrite(qword, verts * 3);
        decompressColourLoop(ctx.qf(qword), verts, blend(_mm_setzero_ps(), _mm_mul_ps(k975, bc(k1020, 0)), 0x7u), scale);
        return guard.ok();
    }

    // Lit pipelines: 4 qwords a vertex, in place: position / 1024, uv / 4096, colour = (0, 0, 0, 255), normal / 128.
    VU_NOINLINE inline void decompressLitLoop(float *p, int32_t verts)
    {
        const __m128 xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
        const __m128 posScale = _mm_set1_ps(1.0f / 1024.0f), uvScale = _mm_set1_ps(1.0f / 4096.0f), nrmScale = _mm_set1_ps(1.0f / 128.0f);
        const __m128 black = _mm_setr_ps(0.0f, 0.0f, 0.0f, 255.0f);
        const auto ints = [](const float *q) { return _mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(q))); };
        for (int32_t i = 0; i < verts; ++i, p += 16)
        {
            storeMasked(p, _mm_mul_ps(ints(p), posScale), xyz);
            _mm_storeu_ps(p + 4, _mm_mul_ps(ints(p + 4), uvScale));
            _mm_storeu_ps(p + 8, black);
            _mm_storeu_ps(p + 12, _mm_mul_ps(ints(p + 12), nrmScale));
        }
    }
    VU_INLINE bool decompressLit(Ctx &ctx, int32_t qword, int32_t verts)
    {
        if (!contiguous(ctx, qword, verts * 4))
            return false;
        ctx.willWrite(qword, verts * 4);
        decompressLitLoop(ctx.qf(qword), verts); // integers / 2^n: always exact
        return true;
    }

    // ---- skinning -----------------------------------------------------------------------------------------------
    //
    // 4 qwords a vertex, in place: position, uv, normal (integers) and 4 weights whose low 16 bits are the offsets of
    // the bones' matrices (rows at 716-719 + offset). See ps2_vu1_hle_skin.cpp for the output.
    VU_NOINLINE inline bool skinLoop(const Ctx &ctx, int32_t qword, int32_t verts)
    {
        const __m128 xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)), xy = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, 0, 0));
        const __m128 posScale = _mm_set1_ps(1.0f / 1024.0f), uvScale = _mm_set1_ps(1.0f / 4096.0f), nrmScale = _mm_set1_ps(1.0f / 128.0f);
        const __m128 black = _mm_setr_ps(0.0f, 0.0f, 0.0f, 255.0f);
        const __m128i absMask = _mm_set1_epi32(0x7FFFFFFF);
        const __m128i tinyEnd = _mm_set1_epi32(static_cast<int32_t>(0x80000000u + ((127u - 90u) << 23)));
        const auto ints = [](const float *q) { return _mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(q))); };
        const float *data = reinterpret_cast<const float *>(ctx.data);
        float *p = reinterpret_cast<float *>(ctx.data) + qword * 4;
        uint8_t boneOk[1024] = {};
        __m128i tiny = _mm_setzero_si128();
        // Half of the vertices have the bones and weights of the one before them, bit by bit: the same blended matrix.
        static const bool reuse = []() { const char *v = std::getenv("PS2X_VU1_SKIN_REUSE"); return !(v && v[0] == '0'); }();
        __m128i lastWeights = _mm_setzero_si128();
        __m128 r0 = _mm_setzero_ps(), r1 = r0, r2 = r0, r3 = r0;
        const auto blendMatrix = [&](__m128 w) -> bool
        {
            const float *m[4];
            for (uint32_t c = 0; c < 4u; ++c)
            {
                // Addresses wrap at 1024 qwords: the upper bits of the 16 are the weight's mantissa.
                uint16_t offset;
                std::memcpy(&offset, p + 12 + c, 2);
                const int32_t row = (716 + offset) & 0x3FF;
                if (row > 1020)
                    return false;
                m[c] = data + row * 4;
                // An unused weight is 0 and points anywhere: 0 * anything but Inf / NaN is 0.
                uint32_t bits;
                std::memcpy(&bits, p + 12 + c, 4);
                const bool used = (bits & 0x7F800000u) != 0u;
                if (boneOk[row] < (used ? 2 : 1))
                {
                    // Not in the vertices (the microcode interleaves its reads and stores) and of sane magnitude.
                    if (row + 4 > qword && row < qword + 4 * verts)
                        return false;
                    for (int32_t r = 0; r < 4; ++r)
                        if (!inRange(_mm_loadu_ps(m[c] + 4 * r), 0xFu, used ? -60 : -126, used ? 60 : 127))
                            return false;
                    boneOk[row] = used ? 2 : 1;
                }
            }
            if (!inRange(w, 0xFu, -40, 20))
                return false;
            const __m128 w0 = bc(w, 0), w1 = bc(w, 1), w2 = bc(w, 2), w3 = bc(w, 3);
            const auto row = [&](uint32_t r)
            {
                __m128 a = _mm_mul_ps(_mm_loadu_ps(m[0] + 4 * r), w0);
                a = _mm_add_ps(a, _mm_mul_ps(_mm_loadu_ps(m[1] + 4 * r), w1));
                a = _mm_add_ps(a, _mm_mul_ps(_mm_loadu_ps(m[2] + 4 * r), w2));
                return _mm_add_ps(a, _mm_mul_ps(_mm_loadu_ps(m[3] + 4 * r), w3));
            };
            r0 = row(0);
            r1 = row(1);
            r2 = row(2);
            r3 = row(3);
            const auto test = [&](__m128 v)
            { tiny = _mm_or_si128(tiny, _mm_cmplt_epi32(_mm_add_epi32(_mm_and_si128(_mm_castps_si128(v), absMask), absMask), tinyEnd)); };
            test(r0);
            test(r1);
            test(r2);
            return true;
        };
        for (int32_t i = 0; i < verts; ++i, p += 16)
        {
            const __m128 w = _mm_loadu_ps(p + 12);
            const __m128i weights = _mm_castps_si128(w);
            if (i == 0 || !reuse || _mm_movemask_epi8(_mm_cmpeq_epi32(weights, lastWeights)) != 0xFFFF)
            {
                if (!blendMatrix(w))
                    return false;
                lastWeights = weights;
            }
            const __m128 pos = _mm_mul_ps(ints(p), posScale), nrm = _mm_mul_ps(ints(p + 8), nrmScale);
            __m128 a = _mm_add_ps(r3, _mm_mul_ps(r0, bc(pos, 0)));
            a = _mm_add_ps(a, _mm_mul_ps(r1, bc(pos, 1)));
            storeMasked(p, _mm_add_ps(a, _mm_mul_ps(r2, bc(pos, 2))), xyz);
            storeMasked(p + 4, _mm_mul_ps(ints(p + 4), uvScale), xy);
            _mm_storeu_ps(p + 8, black);
            a = _mm_add_ps(_mm_mul_ps(r0, bc(nrm, 0)), _mm_mul_ps(r1, bc(nrm, 1)));
            _mm_storeu_ps(p + 12, _mm_add_ps(a, _mm_mul_ps(r2, bc(nrm, 2))));
        }
        return _mm_movemask_epi8(tiny) == 0;
    }
    VU_INLINE bool skin(Ctx &ctx, int32_t qword, int32_t verts)
    {
        if (!contiguous(ctx, qword, verts * 4))
            return false;
        Guard guard;
        ctx.willWrite(qword, verts * 4);
        return skinLoop(ctx, qword, verts) && guard.ok();
    }

    // ---- lights (blocks of 4 vertices of 4 qwords: colour at 2, normal at 3) ------------------------------------
    VU_NOINLINE inline void ambientLoop(float *p, int32_t verts, __m128 colour)
    {
        const __m128 xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
        for (int32_t i = 0; i < verts; ++i, p += 16)
            storeMasked(p + 8, _mm_add_ps(_mm_loadu_ps(p + 8), colour), xyz);
    }
    // colour += light * max(normal . dir, 0); the order of the sum depends on the vertex's place in the block.
    VU_NOINLINE inline bool directionalLoop(float *p, int32_t verts, __m128 light, __m128 dir)
    {
        const __m128 xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)), zero = _mm_setzero_ps();
        const __m128i absMask = _mm_set1_epi32(0x7FFFFFFF);
        const __m128i tinyEnd = _mm_set1_epi32(static_cast<int32_t>(0x80000000u + ((127u - 102u) << 23)));
        const __m128 dx = bc(dir, 0), dy = bc(dir, 1), dz = bc(dir, 2);
        __m128 tiny = zero;
        for (int32_t i = 0; i < verts; i += 4, p += 64)
        {
            const __m128 n0 = _mm_loadu_ps(p + 12), n1 = _mm_loadu_ps(p + 28), n2 = _mm_loadu_ps(p + 44), n3 = _mm_loadu_ps(p + 60);
            const __m128 xy01 = _mm_unpacklo_ps(n0, n1), xy23 = _mm_unpacklo_ps(n2, n3);
            const __m128 x = _mm_mul_ps(_mm_movelh_ps(xy01, xy23), dx), y = _mm_mul_ps(_mm_movehl_ps(xy23, xy01), dy);
            const __m128 z = _mm_mul_ps(_mm_movelh_ps(_mm_unpackhi_ps(n0, n1), _mm_unpackhi_ps(n2, n3)), dz);
            // (x + z) + y, (y + x) + z, (z + y) + x, x + (y + z)
            const __m128 a = _mm_shuffle_ps(_mm_shuffle_ps(x, y, _MM_SHUFFLE(1, 1, 0, 0)), _mm_shuffle_ps(z, y, _MM_SHUFFLE(3, 3, 2, 2)), _MM_SHUFFLE(2, 0, 2, 0));
            const __m128 b = _mm_shuffle_ps(_mm_shuffle_ps(z, x, _MM_SHUFFLE(1, 1, 0, 0)), _mm_shuffle_ps(y, z, _MM_SHUFFLE(3, 3, 2, 2)), _MM_SHUFFLE(2, 0, 2, 0));
            const __m128 c = _mm_shuffle_ps(_mm_shuffle_ps(y, z, _MM_SHUFFLE(1, 1, 0, 0)), _mm_shuffle_ps(x, x, _MM_SHUFFLE(3, 3, 2, 2)), _MM_SHUFFLE(2, 0, 2, 0));
            const __m128 d = _mm_max_ps(_mm_add_ps(_mm_add_ps(a, b), c), zero);
            const __m128 ds[4] = {bc(d, 0), bc(d, 1), bc(d, 2), bc(d, 3)};
            for (uint32_t j = 0; j < 4u; ++j)
            {
                float *q = p + 16u * j + 8u;
                const __m128 m = _mm_mul_ps(light, ds[j]);
                tiny = _mm_or_ps(tiny, _mm_castsi128_ps(_mm_cmplt_epi32(
                                           _mm_add_epi32(_mm_and_si128(_mm_castps_si128(m), absMask), absMask), tinyEnd)));
                storeMasked(q, _mm_add_ps(_mm_add_ps(_mm_loadu_ps(q), zero), m), xyz);
            }
        }
        return (_mm_movemask_ps(tiny) & 7) == 0;
    }
    VU_NOINLINE inline void clampLoop(float *p, int32_t verts, __m128 scale)
    {
        const __m128 k255 = _mm_set1_ps(255.0f);
        for (int32_t i = 0; i < verts; ++i, p += 16)
            _mm_storeu_ps(p + 8, _mm_mul_ps(_mm_min_ps(_mm_loadu_ps(p + 8), k255), scale));
    }
    enum class Light
    {
        Ambient,     // k0 = colour
        Directional, // k0 = colour, k1 = direction
        Clamp,       // end of the list: min(colour, 255) * k0
    };
    VU_INLINE bool light(Ctx &ctx, int32_t qword, int32_t verts, Light type, __m128 k0, __m128 k1 = _mm_setzero_ps())
    {
        const uint32_t lanes = type == Light::Clamp ? 0xFu : 0x7u;
        if (!contiguous(ctx, qword, verts * 4) || !inRange(k0, lanes, -60, 60) || !inRange(k1, 0x7u, -60, 60))
            return false;
        Guard guard;
        ctx.willWrite(qword, verts * 4);
        bool ok = true;
        if (type == Light::Ambient)
            ambientLoop(ctx.qf(qword), verts, k0);
        else if (type == Light::Directional)
            ok = directionalLoop(ctx.qf(qword), verts, k0, k1);
        else
            clampLoop(ctx.qf(qword), verts, k0);
        return ok && guard.ok();
    }

    // ---- back-face cull of a strip ------------------------------------------------------------------------------
    //
    // Positions (xyz, ADC flag in the int16 of w) every `stride` qwords from p, transformed by the columns m[0..2] and
    // m[3] (xyz). For each vertex c from the third on, with a, b before it: the sign of ((c x b) . a) (even c) or
    // ((b x c) . a) (odd c), summed z + x + y, is ORed into bit 15 of w. allCulled is
    // cleared when a triangle faces the camera. Returns false on a suspicious product (see above).
    template <int32_t Stride>
    VU_NOINLINE bool cullLoop(float *p, int32_t verts, const __m128 *m, bool &allCulled)
    {
        const __m128 zero = _mm_setzero_ps();
        const __m128 odd = _mm_castsi128_ps(_mm_setr_epi32(0, -1, 0, -1));
        const __m128i absMask = _mm_set1_epi32(0x7FFFFFFF);
        const __m128i tinyEnd = _mm_set1_epi32(static_cast<int32_t>(0x80000000u + ((127u - 102u) << 23)));
        __m128 col[4][3];
        for (uint32_t i = 0; i < 4u; ++i)
            for (uint32_t c = 0; c < 3u; ++c)
                col[i][c] = bc(m[i], c);
        __m128 px = zero, py = zero, pz = zero;
        __m128i tiny = _mm_setzero_si128();
        uint32_t front = 0u;
        for (int32_t i = 0; i < verts; i += 4, p += 16 * Stride)
        {
            const int32_t last = std::min(verts - i, 4) - 1; // of the last group: its last vertex fills it up
            const __m128 v0 = _mm_loadu_ps(p), v1 = _mm_loadu_ps(p + std::min(last, 1) * 4 * Stride);
            const __m128 v2 = _mm_loadu_ps(p + std::min(last, 2) * 4 * Stride), v3 = _mm_loadu_ps(p + last * 4 * Stride);
            const __m128 xy01 = _mm_unpacklo_ps(v0, v1), xy23 = _mm_unpacklo_ps(v2, v3);
            const __m128 zw01 = _mm_unpackhi_ps(v0, v1), zw23 = _mm_unpackhi_ps(v2, v3);
            const __m128 x = _mm_movelh_ps(xy01, xy23), y = _mm_movehl_ps(xy23, xy01), z = _mm_movelh_ps(zw01, zw23);
            const auto xf = [&](uint32_t c)
            {
                __m128 a = _mm_add_ps(col[3][c], _mm_mul_ps(col[0][c], x));
                a = _mm_add_ps(a, _mm_mul_ps(col[1][c], y));
                return _mm_add_ps(a, _mm_mul_ps(col[2][c], z));
            };
            const __m128 cx = xf(0), cy = xf(1), cz = xf(2);
            if (i == 0)
            {
                px = cx;
                py = cy;
                pz = cz;
            }
            const __m128 ax = _mm_shuffle_ps(px, cx, _MM_SHUFFLE(1, 0, 3, 2)), bx = _mm_shuffle_ps(ax, cx, _MM_SHUFFLE(2, 1, 2, 1));
            const __m128 ay = _mm_shuffle_ps(py, cy, _MM_SHUFFLE(1, 0, 3, 2)), by = _mm_shuffle_ps(ay, cy, _MM_SHUFFLE(2, 1, 2, 1));
            const __m128 az = _mm_shuffle_ps(pz, cz, _MM_SHUFFLE(1, 0, 3, 2)), bz = _mm_shuffle_ps(az, cz, _MM_SHUFFLE(2, 1, 2, 1));
            px = cx;
            py = cy;
            pz = cz;
            // Cross component from the two products; odd triangles: the products the other way round.
            const auto cross = [&](__m128 s, __m128 t)
            {
                const auto test = [&](__m128 v)
                {
                    const __m128i a = _mm_and_si128(_mm_castps_si128(v), absMask);
                    tiny = _mm_or_si128(tiny, _mm_cmplt_epi32(_mm_add_epi32(a, absMask), tinyEnd));
                };
                test(s);
                test(t);
                return _mm_or_ps(_mm_andnot_ps(odd, _mm_sub_ps(s, t)), _mm_and_ps(odd, _mm_sub_ps(t, s)));
            };
            const __m128 dx = _mm_mul_ps(cross(_mm_mul_ps(cy, bz), _mm_mul_ps(by, cz)), ax);
            const __m128 dy = _mm_mul_ps(cross(_mm_mul_ps(cz, bx), _mm_mul_ps(bz, cx)), ay);
            const __m128 dz = _mm_mul_ps(cross(_mm_mul_ps(cx, by), _mm_mul_ps(bx, cy)), az);
            uint32_t back = static_cast<uint32_t>(_mm_movemask_ps(_mm_add_ps(_mm_add_ps(dz, dx), dy)));
            uint32_t *w = reinterpret_cast<uint32_t *>(p) + 3;
            uint32_t first = 0u;
            if (i == 0)
            {
                back |= 3u;
                first = 2u;
            }
            back |= ~(2u << last) + 1u; // the filled up ones
            for (uint32_t k = first; k <= static_cast<uint32_t>(last); ++k)
                w[k * 4u * Stride] = (w[k * 4u * Stride] & 0xFFFFu) | (((back >> k) & 1u) << 15);
            front |= ~back;
        }
        if (front)
            allCulled = false;
        return _mm_movemask_epi8(tiny) == 0;
    }

    template <int32_t Stride>
    VU_INLINE bool cull(Ctx &ctx, int32_t qword, int32_t verts, const __m128 *m, bool &allCulled)
    {
        if (!contiguous(ctx, qword, verts * Stride) || !matrixOk(m, 0x7u))
            return false;
        Guard guard;
        ctx.willWrite(qword, verts * Stride);
        return cullLoop<Stride>(ctx.qf(qword), verts, m, allCulled) && guard.ok();
    }

    // ---- extra passes of the lit pipeline -----------------------------------------------------------------------
    //
    // Vertices of 4 qwords (uv, colour and normal at 1, 2, 3), the packet already built (3 qwords a vertex, Q in z of the
    // first one) and the new one, whose positions are there already.
    struct FxRows
    {
        __m128 r5, r6, r7, r3, r4; // as the transcriptions name them
        __m128i colour;
    };
    // The reflection from the normal (and, with Uv, the second uv): (N.x r5 + N.y r6 + N.z r7 - r3) in x and y, times r4 Q.
    template <bool Uv>
    VU_NOINLINE void environmentLoop(const float *p, const float *packet, float *out, int32_t verts, const FxRows &k)
    {
        const __m128 zero = _mm_setzero_ps();
        const __m128 r5 = _mm_movelh_ps(k.r5, zero), r6 = _mm_movelh_ps(k.r6, zero), r7 = _mm_movelh_ps(k.r7, zero);
        const __m128 r3 = _mm_movelh_ps(k.r3, zero), r4 = _mm_movelh_ps(k.r4, zero), scale = _mm_unpacklo_ps(_mm_set_ss(1.0f), bc(k.r3, 1));
        for (int32_t i = 0; i < verts; ++i, p += 16, packet += 12, out += 12)
        {
            const __m128 n = _mm_loadu_ps(p + 12), q = _mm_loadu_ps(packet);
            __m128 a = _mm_add_ps(_mm_mul_ps(r5, bc(n, 0)), _mm_mul_ps(r6, bc(n, 1)));
            a = _mm_sub_ps(_mm_add_ps(a, _mm_mul_ps(r7, bc(n, 2))), r3);
            if constexpr (Uv)
                a = _mm_add_ps(_mm_movehl_ps(zero, _mm_loadu_ps(p + 4)), _mm_mul_ps(_mm_movelh_ps(a, zero), _mm_movelh_ps(scale, zero)));
            else
                a = _mm_add_ps(a, zero);
            a = _mm_mul_ps(a, _mm_mul_ps(r4, bc(q, 2)));
            _mm_storeu_ps(out, _mm_shuffle_ps(a, q, _MM_SHUFFLE(3, 2, 1, 0)));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 4), k.colour);
        }
    }
    // v = N.x r5 + N.y r6 + N.z r7, d = v . r3: (r4 - v d) Q in x and y, Q in z; the colour (alpha: the vertex's) where the z of
    // it is negative, else (0, 0, 0, 1.0). verts is a multiple of 4.
    VU_NOINLINE inline void specularLoop(const float *p, const float *packet, float *out, int32_t verts, const FxRows &k)
    {
        __m128 row[3][3], r3[3], r4[3];
        for (uint32_t c = 0; c < 3u; ++c)
        {
            row[0][c] = bc(k.r5, c);
            row[1][c] = bc(k.r6, c);
            row[2][c] = bc(k.r7, c);
            r3[c] = bc(k.r3, c);
            r4[c] = bc(k.r4, c);
        }
        const __m128i rgb = _mm_and_si128(k.colour, _mm_setr_epi32(-1, -1, -1, 0)), w1 = _mm_castps_si128(_mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f));
        const __m128 big = _mm_set1_ps(2147483648.0f), xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
        for (int32_t i = 0; i < verts; i += 4, p += 64, packet += 48, out += 48)
        {
            const __m128 n0 = _mm_loadu_ps(p + 12), n1 = _mm_loadu_ps(p + 28), n2 = _mm_loadu_ps(p + 44), n3 = _mm_loadu_ps(p + 60);
            const __m128 xy01 = _mm_unpacklo_ps(n0, n1), xy23 = _mm_unpacklo_ps(n2, n3);
            const __m128 x = _mm_movelh_ps(xy01, xy23), y = _mm_movehl_ps(xy23, xy01);
            const __m128 z = _mm_movelh_ps(_mm_unpackhi_ps(n0, n1), _mm_unpackhi_ps(n2, n3));
            const auto turn = [&](uint32_t c)
            { return _mm_add_ps(_mm_add_ps(_mm_mul_ps(row[0][c], x), _mm_mul_ps(row[1][c], y)), _mm_mul_ps(row[2][c], z)); };
            const __m128 vx = turn(0), vy = turn(1), vz = turn(2);
            const __m128 d = _mm_add_ps(_mm_add_ps(_mm_mul_ps(vx, r3[0]), _mm_mul_ps(vz, r3[2])), _mm_mul_ps(vy, r3[1]));
            const __m128 q01 = _mm_unpackhi_ps(_mm_loadu_ps(packet), _mm_loadu_ps(packet + 12));
            const __m128 q = _mm_movelh_ps(q01, _mm_unpackhi_ps(_mm_loadu_ps(packet + 24), _mm_loadu_ps(packet + 36)));
            const auto result = [&](__m128 v, uint32_t c) { return _mm_sub_ps(_mm_mul_ps(r4[c], q), _mm_mul_ps(_mm_mul_ps(v, d), q)); };
            const __m128 rx = result(vx, 0), ry = result(vy, 1), rz = result(vz, 2);
            const __m128 a01 = _mm_unpackhi_ps(_mm_loadu_ps(p + 8), _mm_loadu_ps(p + 24)), a23 = _mm_unpackhi_ps(_mm_loadu_ps(p + 40), _mm_loadu_ps(p + 56));
            const __m128 alpha = _mm_movehl_ps(a23, a01);
            const __m128i ia = _mm_xor_si128(_mm_cvttps_epi32(alpha), _mm_castps_si128(_mm_cmpge_ps(alpha, big)));
            const __m128i lit = _mm_srai_epi32(_mm_castps_si128(rz), 31);
            const __m128 lo = _mm_unpacklo_ps(rx, ry), hi = _mm_unpackhi_ps(rx, ry), qlo = _mm_unpacklo_ps(q, q), qhi = _mm_unpackhi_ps(q, q);
            storeMasked(out, _mm_movelh_ps(lo, qlo), xyz);
            storeMasked(out + 12, _mm_movehl_ps(qlo, lo), xyz);
            storeMasked(out + 24, _mm_movelh_ps(hi, qhi), xyz);
            storeMasked(out + 36, _mm_movehl_ps(qhi, hi), xyz);
            const auto colour = [&](float *o, __m128i a, __m128i m)
            { _mm_storeu_si128(reinterpret_cast<__m128i *>(o), _mm_blendv_epi8(w1, _mm_or_si128(rgb, a), m)); };
            colour(out + 4, _mm_slli_si128(ia, 12), _mm_shuffle_epi32(lit, 0x00));
            colour(out + 16, _mm_slli_si128(_mm_srli_si128(ia, 4), 12), _mm_shuffle_epi32(lit, 0x55));
            colour(out + 28, _mm_slli_si128(_mm_srli_si128(ia, 8), 12), _mm_shuffle_epi32(lit, 0xAA));
            colour(out + 40, _mm_slli_si128(_mm_srli_si128(ia, 12), 12), _mm_shuffle_epi32(lit, 0xFF));
        }
    }
    enum class Fx
    {
        Chrome,
        Environment,
        Specular,
    };
    // Whether extraPass may do it (nothing is written). The specular pass that follows another one works in the packet itself.
    VU_INLINE bool extraPassUsable(const Ctx &ctx, int32_t qword, int32_t packet, int32_t out, int32_t verts, Fx type, const FxRows &k)
    {
        const auto apart = [&](int32_t from, int32_t qwords) { return out + verts * 3 <= from || out >= from + qwords; };
        const uint32_t lanes = type == Fx::Specular ? 0x7u : 0x3u;
        const int32_t least = type == Fx::Specular ? -40 : -60;
        return contiguous(ctx, qword, verts * 4) && contiguous(ctx, packet, verts * 3) && contiguous(ctx, out, verts * 3) && apart(qword, verts * 4) &&
               (packet == out || apart(packet, verts * 3)) && inRange(k.r5, lanes, least, 30) && inRange(k.r6, lanes, least, 30) &&
               inRange(k.r7, lanes, least, 30) && inRange(k.r3, lanes, -30, 30) && inRange(k.r4, lanes, -30, 30);
    }
    VU_INLINE bool extraPass(Ctx &ctx, int32_t qword, int32_t packet, int32_t out, int32_t verts, Fx type, const FxRows &k)
    {
        Guard guard;
        ctx.willWrite(out, verts * 3);
        if (type == Fx::Specular)
            specularLoop(ctx.qf(qword), ctx.qf(packet), ctx.qf(out), verts, k);
        else if (type == Fx::Environment)
            environmentLoop<true>(ctx.qf(qword), ctx.qf(packet), ctx.qf(out), verts, k);
        else
            environmentLoop<false>(ctx.qf(qword), ctx.qf(packet), ctx.qf(out), verts, k);
        return guard.ok();
    }

    // ---- projection without clipping ----------------------------------------------------------------------------
    //
    // Per vertex, from position (ADC flag in w), uv and colour: ST and Q, colour as integers, and XYZF2/3 with the fog
    // clamped, 3 qwords from out (and colour and XYZF again from out2, when given).
    struct Projection
    {
        __m128 m[4];      // columns; z is taken from m[2] and m[3] only
        float num;        // Q = num / w
        __m128 sub, subAdc; // subtracted from (xyz * Q, clamped w); subAdc when the vertex has ADC set
        float fogMin, fogMax;
    };
    template <int32_t Stride, bool Copy>
    VU_NOINLINE void projectLoop(const float *p, float *out, float *out2, int32_t verts, const Projection &k)
    {
        const __m128 noZ = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, 0, -1));
        const __m128 xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
        const __m128 m0 = _mm_and_ps(k.m[0], noZ), m1 = _mm_and_ps(k.m[1], noZ), m2 = k.m[2], m3 = k.m[3];
        const __m128 num = _mm_set1_ps(k.num), fogMin = _mm_set1_ps(k.fogMin), fogMax = _mm_set1_ps(k.fogMax);
        const __m128 s16 = _mm_set1_ps(16.0f), big = _mm_set1_ps(2147483648.0f);
        const __m128 unitZ = _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f);
        const __m128 sub[2] = {k.sub, k.subAdc};
        for (int32_t i = 0; i < verts; i += 4)
        {
            __m128 v[4];
            const int32_t here = std::min(verts - i, 4); // of the last group: its last vertex fills it up
            for (int32_t j = 0; j < 4; ++j)
            {
                const __m128 s = _mm_loadu_ps(p + std::min(j, here - 1) * 4 * Stride);
                __m128 a = _mm_add_ps(m3, _mm_mul_ps(m0, bc(s, 0)));
                a = _mm_add_ps(a, _mm_mul_ps(m1, bc(s, 1)));
                v[j] = _mm_add_ps(a, _mm_mul_ps(m2, bc(s, 2)));
            }
            const __m128 w = _mm_movehl_ps(_mm_unpackhi_ps(v[2], v[3]), _mm_unpackhi_ps(v[0], v[1]));
            const __m128 q = _mm_div_ps(num, w);
            const __m128 fog = _mm_min_ps(_mm_max_ps(w, fogMin), fogMax);
            const __m128 qs[4] = {bc(q, 0), bc(q, 1), bc(q, 2), bc(q, 3)};
            const __m128 fogs[4] = {bc(fog, 0), bc(fog, 1), bc(fog, 2), bc(fog, 3)};
            for (int32_t j = 0; j < here; ++j, p += 4 * Stride, out += 12)
            {
                uint16_t adc;
                std::memcpy(&adc, p + 3, 2);
                const __m128 uv = _mm_movelh_ps(_mm_castsi128_ps(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p + 4))), _mm_setzero_ps());
                const __m128 stq = _mm_mul_ps(_mm_or_ps(uv, unitZ), qs[j]);
                __m128 r = _mm_mul_ps(v[j], qs[j]);
                r = _mm_or_ps(_mm_and_ps(r, xyz), _mm_andnot_ps(xyz, fogs[j]));
                r = _mm_mul_ps(_mm_sub_ps(r, sub[adc != 0]), s16);
                const __m128i pos = _mm_xor_si128(_mm_cvttps_epi32(r), _mm_castps_si128(_mm_cmpge_ps(r, big)));
                const __m128 c = _mm_loadu_ps(p + 8);
                const __m128i col = _mm_xor_si128(_mm_cvttps_epi32(c), _mm_castps_si128(_mm_cmpge_ps(c, big)));
                _mm_storel_pi(reinterpret_cast<__m64 *>(out), stq);
                _mm_store_ss(out + 2, _mm_movehl_ps(stq, stq));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 4), col);
                _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 8), pos);
                if constexpr (Copy)
                {
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(out2 + 4), col);
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(out2 + 8), pos);
                    out2 += 12;
                }
            }
        }
    }

    // vf03-06 / 10-12 as the transcriptions set them up: columns vf04, vf05, vf06 and vf03, num = vf07.z, sub = vf10,
    // subAdc = vf11, fog in [vf10.w, vf12.w]. The vertices are at qword, the output qwords from out (out2: -1, none).
    template <int32_t Stride>
    VU_INLINE bool project(Ctx &ctx, int32_t qword, int32_t out, int32_t out2, int32_t verts, const __m128 *r)
    {
        const Projection k = {{r[4], r[5], r[6], r[3]}, lane(r[7], 2), r[10], r[11], lane(r[10], 3), lane(r[12], 3)};
        const auto usable = [](float f) { return std::fabs(f) >= 0x1p-60f && std::fabs(f) < 0x1p60f; };
        if (!contiguous(ctx, qword, verts * Stride) || !contiguous(ctx, out, verts * 3) || (out2 >= 0 && !contiguous(ctx, out2, verts * 3)))
            return false;
        // The output must not overlap the vertices still to be read.
        const auto apart = [&](int32_t o) { return o + verts * 3 <= qword || o >= qword + verts * Stride; };
        if (!apart(out) || (out2 >= 0 && !(apart(out2) && (out2 >= out + verts * 3 || out >= out2 + verts * 3))))
            return false;
        if (!inRange(k.m[0], 0xBu, -60, 60) || !inRange(k.m[1], 0xBu, -60, 60) || !inRange(k.m[2], 0xFu, -60, 60) ||
            !inRange(k.m[3], 0xFu, -60, 60) || bitsOf(k.m[3], 2) == 0x80000000u || !usable(k.num) || !usable(k.fogMin) ||
            !usable(k.fogMax) || !inRange(k.sub, 0xFu, -60, 60) || !inRange(k.subAdc, 0xFu, -60, 60))
            return false;
        Guard guard;
        ctx.willWrite(out, verts * 3);
        if (out2 >= 0)
            ctx.willWrite(out2, verts * 3);
        if (out2 >= 0)
            projectLoop<Stride, true>(ctx.qf(qword), ctx.qf(out), ctx.qf(out2), verts, k);
        else
            projectLoop<Stride, false>(ctx.qf(qword), ctx.qf(out), nullptr, verts, k);
        return guard.ok();
    }
}
}
}

#endif
