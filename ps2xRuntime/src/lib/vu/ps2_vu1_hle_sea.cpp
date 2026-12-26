// VU1 HLE: the sea (GTA SA water near the camera, "sea" in ps2_vu1_hle.cpp, which says how it is identified).
//
// One run takes a list of patches (5 qwords each), lays a grid of cells of 2 x 2 units over each, moves the corners with
// three sine waves and draws two triangles a cell: 1.7 million VU cycles a frame at a beach, 35 ms on the trace engine
// (93 % of all VU1 time there).
// Layout (pcs in bytes):
//   0x0000  MSCAL init: matrix vf01-04 (1008-1011, xy shifted by half a pixel and scaled by 1015), vf30 (1016 + 1017),
//           1000 (fog from 1014), output buffers 1001.xy (0x78, 0x187).
//   0x0390  MSCNT entry -> 0x00f0: TOP / ITOP, then per patch:
//   0x0110  patch: qword 0 = origin xy, cells in u and v; 1 = colour; 2 = heights of the four corners; 3 = two wave
//           amplitudes per corner, 11 bits each; 4 = texture origin and step. Each corner value becomes two planes over
//           the grid (970-975: the lower triangle of the patch and the upper one).
//   0x03a0  per cell: which plane each corner lies on, heights, waves (0x1968: sine by a polynomial, four at once),
//           a pattern of factors by position (0x17d8, 0x18a0), fading by distance (966, 968), colour by the height of the
//           wave, two triangles of 3 x (texture, colour, position) to 0x296; after 12 cells or at the patch's end 0x0dc8.
//   0x0dc8  per triangle: transform, outcodes, whole / clipped against six planes with the corner weights in every second
//           qword (0x36e and on) / fan (0x14e8); 23 triangles or the end: 0x0bd8 (divide, fog, fixed point) and XGKICK.
//
// The arithmetic is the program's, operation by operation, but over the four corners of a cell at once. Math<true> does it
// with plain host operations (RunMode: round toward zero, FTZ, DAZ), exact for these reasons:
//   - ADD, SUB and MUL of finite operands are the VU's, tiny results included, unless they overflow;
//   - MADD and MSUB need more: the product is 0 because a factor is, or 1 times a value, or at least 2^-78 (see fmac). The
//     constants' and the patch's ranges are checked on entry, heights and w as they come (Limits::small);
//   - in the sine, x is 0 or at least 2^-22, and a product that gets smaller than that has the sign of the sum it is added
//     to: rounding toward zero drops it either way.
// Overflow, a division by zero and a conversion out of range leave their mark in MXCSR. If a check fails the run is started
// over with Math<false>, every operation through fmac. Clipped triangles always go through fmac.

#include "ps2_vu1_hle_impl.h"

#include <cstdlib>
#include <utility>

namespace ps2vu
{
namespace hle
{
    namespace
    {
        using V = __m128;

        constexpr int32_t kBatch = 0x296, kBatchCells = 12, kCellQwords = 18, kScratch = 0x36E, kPolygon = 0x374;
        constexpr int32_t kFull = 23; // triangles in the output buffer that send it

        VU_INLINE V splat(float v) { return _mm_set1_ps(v); }
        VU_INLINE V one4() { return _mm_set1_ps(1.0f); }
        VU_INLINE V bitsV(uint32_t b) { return _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(b))); }
        VU_INLINE V absV(V v) { return _mm_and_ps(v, bitsV(0x7FFFFFFFu)); }
        VU_INLINE V select(V mask, V a, V b) { return _mm_or_ps(_mm_and_ps(mask, a), _mm_andnot_ps(mask, b)); }
        VU_INLINE V xyzMask() { return _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)); }
        VU_INLINE void storeXyz(float *p, V v) { _mm_storeu_ps(p, select(xyzMask(), v, _mm_loadu_ps(p))); }
        VU_INLINE bool finite(V v)
        {
            const __m128i e = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7F800000));
            return _mm_movemask_epi8(_mm_cmpeq_epi32(e, _mm_set1_epi32(0x7F800000))) == 0;
        }
        // Every lane in compMask is 0 or of a magnitude in [2^lo, 2^hi).
        VU_INLINE bool ranged(V v, uint32_t compMask, int32_t lo, int32_t hi)
        {
            const __m128i a = _mm_castps_si128(absV(v));
            const __m128i zero = _mm_cmpeq_epi32(a, _mm_setzero_si128());
            const __m128i in = _mm_andnot_si128(_mm_cmplt_epi32(a, _mm_set1_epi32((127 + lo) << 23)), _mm_cmplt_epi32(a, _mm_set1_epi32((127 + hi) << 23)));
            return (static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(zero, in)))) & compMask) == compMask;
        }
        // CLIPw.xyz: +x -x +y -y +z -z (bits 0-5).
        uint32_t outside(V v, V w)
        {
            static constexpr uint8_t kSpread[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
            const __m128i limit = _mm_max_epi32(_mm_castps_si128(absV(bc(w, 3))), _mm_set1_epi32(0x007FFFFF));
            const uint32_t over = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(_mm_castps_si128(v), limit)))) & 7u;
            const uint32_t under = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(_mm_castps_si128(_mm_xor_ps(v, splat(-0.0f))), limit)))) & 7u;
            return static_cast<uint32_t>(kSpread[over]) | (static_cast<uint32_t>(kSpread[under]) << 1);
        }

        template <bool Plain>
        struct Math
        {
            static VU_INLINE V add(V a, V b)
            {
                if constexpr (Plain) return _mm_add_ps(a, b);
                else return fmac<AR_ADD>(a, b, _mm_setzero_ps(), 15u);
            }
            static VU_INLINE V sub(V a, V b)
            {
                if constexpr (Plain) return _mm_sub_ps(a, b);
                else return fmac<AR_SUB>(a, b, _mm_setzero_ps(), 15u);
            }
            static VU_INLINE V mul(V a, V b)
            {
                if constexpr (Plain) return _mm_mul_ps(a, b);
                else return fmac<AR_MUL>(a, b, _mm_setzero_ps(), 15u);
            }
            static VU_INLINE V madd(V acc, V a, V b)
            {
                if constexpr (Plain) return _mm_add_ps(acc, _mm_mul_ps(a, b));
                else return fmac<AR_MADD>(a, b, acc, 15u);
            }
            // acc + 1 * v, acc - 1 * v
            static VU_INLINE V plus(V acc, V v)
            {
                if constexpr (Plain) return _mm_add_ps(acc, v);
                else return fmac<AR_MADD>(v, one4(), acc, 15u);
            }
            static VU_INLINE V minus(V acc, V v)
            {
                if constexpr (Plain) return _mm_sub_ps(acc, v);
                else return fmac<AR_MSUB>(v, one4(), acc, 15u);
            }
            // The constant second: of two zeros the host takes that one, the VU +0.
            static VU_INLINE V max(V v, V limit)
            {
                if constexpr (Plain) return _mm_max_ps(v, limit);
                else return vmax(v, limit);
            }
            static VU_INLINE V min(V v, V limit)
            {
                if constexpr (Plain) return _mm_min_ps(v, limit);
                else return vmin(v, limit);
            }
            static VU_INLINE V toInt(V v)
            {
                if constexpr (Plain) return _mm_castsi128_ps(_mm_cvttps_epi32(v));
                else return ftoi(v, 0u);
            }
            static VU_INLINE V toInt4(V v)
            {
                if constexpr (Plain) return _mm_castsi128_ps(_mm_cvttps_epi32(_mm_mul_ps(v, splat(16.0f))));
                else return ftoi(v, 4u);
            }

            // 0x1968: sin(2 pi t) by period and polynomial.
            static VU_INLINE V sine(V t)
            {
                const V pi = bitsV(0x40490FDBu);
                // -pi; in w it is 1 - 4.141593
                const V minusPi = _mm_castsi128_ps(_mm_setr_epi32(static_cast<int>(0xC0490FDBu), static_cast<int>(0xC0490FDBu),
                                                                  static_cast<int>(0xC0490FDBu), static_cast<int>(0xC0490FDCu)));
                V x = plus(plus(sub(splat(-8388608.0f), t), splat(8388608.0f)), t);
                x = sub(mul(x, bitsV(0x40C90FDBu)), pi);
                const V high = minus(pi, x), low = minus(minusPi, x);
                x = max(min(x, high), low);
                const V x2 = mul(x, x);
                const V x4 = mul(x2, x2);
                const V x8 = mul(x4, x4);
                V acc = mul(mul(x, bitsV(0xBE2AAAA4u)), x2);
                acc = madd(acc, mul(mul(x, bitsV(0xB94FB21Fu)), x2), x4);
                acc = madd(acc, mul(x, bitsV(0x3C08873Eu)), x4);
                acc = plus(acc, x);
                return madd(acc, mul(x, bitsV(0x362E9C14u)), x8);
            }
        };

        // Smallest magnitude met, zero left out (as |v| - 1 in unsigned integers).
        struct Limits
        {
            __m128i least = _mm_set1_epi32(-1);
            VU_INLINE void small(V v) { least = _mm_min_epu32(least, _mm_add_epi32(_mm_castps_si128(absV(v)), _mm_set1_epi32(-1))); }
            bool ok(int32_t exponent) const
            {
                alignas(16) uint32_t t[4];
                _mm_store_si128(reinterpret_cast<__m128i *>(t), least);
                return std::min(std::min(t[0], t[1]), std::min(t[2], t[3])) >= (static_cast<uint32_t>(127 + exponent) << 23) - 1u;
            }
        };

        // A value given at the four corners of a patch as two planes: per cell in u, per cell in v, at the origin.
        struct Planes
        {
            V x[2], y[2], c[2]; // 0: lower triangle, 1: upper
        };

        struct Cell
        {
            alignas(16) float pos[4][4]; // transformed corners
            uint32_t code[4];            // their CLIP bits
        };

        class Sea
        {
        public:
            explicit Sea(Ctx &context) : ctx(context), s(context.s)
            {
                // Read at run time: the compiler would leave out an addition of 0 and a multiplication by 1, but on the VU
                // they turn a denormal and (0 + -0) into +0.
                volatile float number = 0.0f;
                zero = splat(number);
                number = 1.0f;
                one = splat(number);
            }

            template <bool Plain>
            bool run(uint32_t entryPc);

        private:
            void init();
            template <bool Plain>
            void patch(int32_t at);
            template <bool Plain>
            Planes planes(V corners, V steps, int32_t qword);
            template <bool Plain>
            void triangles(int32_t number);
            template <bool Plain>
            void send();
            bool clipped(const Cell &k, uint32_t i1, uint32_t i2, uint32_t i3, int32_t in);
            bool fan(int32_t at, int32_t in);
            VU_INLINE void push(uint32_t code) { clip = ((clip << 6) | code) & 0xFFFFFFu; }

            Ctx &ctx;
            VU1State &s;
            V zero, one;
            bool failed = false;
            Limits limits;
            Cell cells[kBatchCells];
            alignas(16) float factor[64];        // by (position / 2) & 7 in x and y (0x17d8, 0x18a0)
            V m[4];                              // vf01-04 (z: see init)
            V offset;                            // vf30
            V waveA, waveB, amount, centre, tag; // 965 - 969
            V k1000, k1021, k1022;
            int32_t buffer = 0, other = 0, count = 0; // 1001.x, 1001.y, triangles in the buffer (vi04)
            int32_t polygon = kPolygon;               // vi10: where the last clipped polygon starts
            uint32_t clip = 0u;
            float p = 0.0f;                            // P
            float h00 = 0.0f, h01 = 0.0f, v27w = 0.0f; // vf01.z, vf02.z, vf27.w after the last cell
            int32_t lastX = 0, lastY = 0;              // its last corner in the pattern of factors
        };

        VU_INLINE float reciprocal(float v) // ERCPR
        {
            const float n = normalizeOperand(v);
            return normalizeResult(n != 0.0f ? 1.0f / n : n);
        }

        void Sea::init() // 0x0000 - 0x00e8
        {
            using M = Math<false>;
            const V scale = ctx.load(1015);
            for (int32_t r = 0; r < 4; ++r)
            {
                V v = ctx.load(1008 + r);
                const V half = M::mul(splat(0.5f), bc(v, 3));
                v = blend(v, M::mul(M::sub(v, half), scale), 0x3u);
                v = blend(v, r == 3 ? M::mul(one, scale) : zero, 0x4u);
                st(s.vf[1 + r], v);
            }
            wr(s.vf[29], scale, 0x7u);
            wr(s.vf[31], ctx.load(1017), 0x3u);
            const V v30 = ctx.load(1016);
            wr(s.vf[30], blend(v30, M::add(v30, ctx.load(1017)), 0x3u), 0x7u);
            const V fog = ctx.load(1014);
            ctx.store(1000, _mm_setr_ps(lane(fog, 2), lane(fog, 3), 0.0f, 255.0f), 0xFu);
            ctx.isw(1001, 0x187, 0x2u);
            ctx.isw(1001, 0x78, 0x1u);
            s.clip = 0u;
        }

        // h: the values at (0, 0), (1, 0), (0, 1), (1, 1).
        template <bool Plain>
        Planes Sea::planes(V h, V steps, int32_t qword)
        {
            using M = Math<Plain>;
            V d = M::sub(_mm_shuffle_ps(h, h, _MM_SHUFFLE(3, 3, 2, 1)), _mm_shuffle_ps(h, h, _MM_SHUFFLE(1, 2, 0, 0)));
            d = M::add(zero, M::mul(d, steps));
            const V low = M::add(zero, bc(h, 0));
            const V up = M::minus(M::add(bc(h, 2), bc(h, 1)), bc(h, 3));
            ctx.store(qword, _mm_shuffle_ps(d, low, _MM_SHUFFLE(0, 0, 1, 0)), 0x7u);
            ctx.store(qword + 1, _mm_shuffle_ps(d, up, _MM_SHUFFLE(0, 0, 3, 2)), 0x7u);
            return {{bc(d, 0), bc(d, 2)}, {bc(d, 1), bc(d, 3)}, {bc(low, 0), bc(up, 0)}};
        }

        template <bool Plain>
        void Sea::patch(int32_t at) // 0x0110 - 0x0330, 0x03a0 - 0x0bd0
        {
            using M = Math<Plain>;
            const V half = splat(0.5f), two = splat(2.0f), xyz = xyzMask();
            const V q0 = ctx.load(at), q2 = ctx.load(at + 2), q4 = ctx.load(at + 4);
            p = reciprocal(lane(q0, 3));
            const float stepU = lane(M::add(zero, splat(vdiv(1.0f, lane(q0, 2)))), 0), stepV = p;
            alignas(16) int32_t n[4];
            _mm_store_si128(reinterpret_cast<__m128i *>(n), _mm_castps_si128(ftoi(q0, 0u)));
            const int32_t cellsU = vi16(n[2]), cellsV = vi16(n[3]);
            ctx.store(999, _mm_setr_ps(0.0f, 0.0f, stepU, stepV), 0xFu);
            const V colour = M::mul(itof(ctx.load(at + 1), 0u), ctx.load(1019));
            ctx.store(998, colour, 0xFu);
            const V steps = _mm_setr_ps(stepU, stepV, stepU, stepV);
            const Planes height = planes<Plain>(q2, steps, 970);
            const V packed = ctx.load(at + 3), low11 = _mm_castsi128_ps(_mm_set1_epi32(0x7FF)), kInv1024 = splat(1.0f / 1024.0f);
            const V next11 = ftoi(M::mul(itof(packed, 0u), splat(1.0f / 2048.0f)), 0u);
            const Planes ampA = planes<Plain>(M::mul(itof(_mm_and_ps(packed, low11), 0u), kInv1024), steps, 974);
            const Planes ampB = planes<Plain>(M::mul(itof(_mm_and_ps(next11, low11), 0u), kInv1024), steps, 972);
            ctx.isw(1002, n[2], 0x4u);
            ctx.isw(1002, n[3], 0x2u);
            if constexpr (Plain)
            {
                bool ok = finite(q0) && finite(q2) && finite(q4) && ranged(q0, 0x3u, -10, 20);
                for (const Planes *q : {&height, &ampA, &ampB})
                    for (uint32_t t = 0; t < 2u; ++t)
                        ok = ok && ranged(_mm_unpacklo_ps(_mm_unpacklo_ps(q->x[t], q->c[t]), q->y[t]), 0xFu, -70, 60);
                if (!ok)
                    failed = true;
            }

            const V uvStep = M::add(zero, _mm_movehl_ps(q4, q4)), uvOrigin = _mm_movelh_ps(q4, q4);
            const V stepU4 = splat(stepU), stepV4 = splat(stepV);
            const V freqA = bc(waveA, 0), phaseA = bc(waveA, 1), freqB = bc(waveA, 2), phaseB = bc(waveA, 3);
            const V freqB2 = M::mul(freqB, half), freqC = bc(waveB, 2), phaseC = bc(waveB, 3);
            const V fadeAdd = bc(waveB, 0), fadeMul = bc(waveB, 1);
            const V amount1 = bc(amount, 0), amount2 = bc(amount, 1), amount3 = bc(amount, 2);
            const V centreX = bc(centre, 0), centreY = bc(centre, 1);
            const V m0x = bc(m[0], 0), m0y = bc(m[0], 1), m0w = bc(m[0], 3), m1x = bc(m[1], 0), m1y = bc(m[1], 1), m1w = bc(m[1], 3);
            const V m2x = bc(m[2], 0), m2y = bc(m[2], 1), m2z = bc(m[2], 2), m2w = bc(m[2], 3);
            const V m3x = M::mul(bc(m[3], 0), one), m3y = M::mul(bc(m[3], 1), one), m3z = M::mul(bc(m[3], 2), one), m3w = M::mul(bc(m[3], 3), one);
            const V clipX = bc(k1021, 1), clipY = bc(k1022, 1), clipZ = bc(k1022, 2), clipZ0 = M::add(zero, bc(k1021, 2));
            const auto pick = [](V upper, const V *v) { return select(upper, v[1], v[0]); };

            int32_t v = cellsV, inBatch = 0;
            float j = 0.0f;
            float *out = ctx.qf(kBatch);
            V ampA4 = zero, ampB4 = zero;
            do
            {
                const V j4 = _mm_setr_ps(j, j + 1.0f, j + 1.0f, j);
                const V y0 = M::plus(splat(2.0f * j), bc(q0, 1));
                const V yy = blend(y0, M::add(y0, two), 0x6u);
                const V ay = absV(yy);
                const V dy = M::sub(centreY, yy);
                const V dy2 = M::mul(dy, dy);
                const V waveC = M::sine(M::madd(phaseC, freqC, ay));
                const __m128i row = _mm_slli_epi32(_mm_and_si128(_mm_castps_si128(M::toInt(M::mul(yy, half))), _mm_set1_epi32(7)), 3);
                int32_t u = cellsU;
                float i = 0.0f;
                do
                {
                    // The corners in the lanes: (i, j), (i, j + 1), (i + 1, j + 1), (i + 1, j).
                    const V i4 = _mm_setr_ps(i, i, i + 1.0f, i + 1.0f);
                    const V upper = _mm_cmpgt_ps(M::madd(M::mul(i4, stepU4), j4, stepV4), one);
                    const V x0 = M::plus(splat(2.0f * i), bc(q0, 0));
                    const V xx = blend(x0, M::add(x0, two), 0xCu);
                    const V ax = absV(xx);

                    const V h = M::madd(M::madd(pick(upper, height.c), i4, pick(upper, height.x)), j4, pick(upper, height.y));
                    ampA4 = M::madd(M::madd(pick(upper, ampA.c), i4, pick(upper, ampA.x)), j4, pick(upper, ampA.y));
                    ampB4 = M::madd(M::madd(pick(upper, ampB.c), i4, pick(upper, ampB.x)), j4, pick(upper, ampB.y));

                    const V first = M::mul(M::mul(M::sine(M::madd(M::madd(phaseA, freqA, ax), freqA, ay)), ampA4), amount1);
                    const V second = M::mul(M::sine(M::madd(M::madd(phaseB, freqB, ax), freqB2, ay)), ampB4);
                    const V both = M::plus(M::mul(second, amount2), first);
                    V wave = M::plus(M::mul(M::mul(waveC, ampB4), amount3), both);

                    alignas(16) uint32_t place[4];
                    _mm_store_si128(reinterpret_cast<__m128i *>(place),
                                    _mm_or_si128(_mm_and_si128(_mm_castps_si128(M::toInt(M::mul(xx, half))), _mm_set1_epi32(7)), row));
                    wave = M::mul(wave, _mm_setr_ps(factor[place[0]], factor[place[1]], factor[place[2]], factor[place[3]]));
                    const V dx = M::sub(centreX, xx);
                    const V fade = M::add(M::mul(M::add(M::mul(dx, dx), dy2), fadeMul), fadeAdd);
                    wave = M::mul(wave, M::min(M::max(fade, zero), one));
                    const V zz = M::add(h, wave);

                    V light = M::max(M::min(M::mul(wave, splat(0.75f)), one), zero);
                    light = M::plus(M::mul(light, splat(1.5f)), one);
                    const auto shade = [&](V l) { return select(xyz, M::max(M::min(M::mul(colour, l), splat(255.0f)), zero), colour); };
                    const V c00 = shade(bc(light, 0)), c01 = shade(bc(light, 1)), c11 = shade(bc(light, 2)), c10 = shade(bc(light, 3));

                    V uv = M::mul(uvStep, _mm_setr_ps(i, j, i, j)); // u0 v0 u1 v1
                    uv = M::add(blend(uv, M::add(uv, uvStep), 0xCu), uvOrigin);
                    const V moved = M::add(zero, uv); // how the program moves these two
                    const V t00 = _mm_movelh_ps(uv, one), t01 = _mm_shuffle_ps(moved, one, _MM_SHUFFLE(0, 0, 3, 0));
                    const V t11 = _mm_shuffle_ps(uv, one, _MM_SHUFFLE(0, 0, 3, 2)), t10 = _mm_shuffle_ps(moved, one, _MM_SHUFFLE(0, 0, 1, 2));

                    const V xyLow = _mm_unpacklo_ps(xx, yy), xyHigh = _mm_unpackhi_ps(xx, yy);
                    const V p00 = _mm_shuffle_ps(xyLow, zz, _MM_SHUFFLE(0, 0, 1, 0)), p01 = _mm_shuffle_ps(xyLow, zz, _MM_SHUFFLE(1, 1, 3, 2));
                    const V p11 = _mm_shuffle_ps(xyHigh, zz, _MM_SHUFFLE(2, 2, 1, 0)), p10 = _mm_shuffle_ps(xyHigh, zz, _MM_SHUFFLE(3, 3, 3, 2));
                    const auto vertex = [out](int32_t number, V t, V c, V q)
                    {
                        float *to = out + number * 12;
                        storeXyz(to, t);
                        _mm_storeu_ps(to + 4, c);
                        storeXyz(to + 8, q);
                    };
                    vertex(0, t01, c01, p01);
                    vertex(1, t00, c00, p00);
                    vertex(2, t10, c10, p10);
                    vertex(3, t10, c10, p10);
                    vertex(4, t11, c11, p11);
                    vertex(5, t01, c01, p01);
                    out += kCellQwords * 4;

                    // 0x0e10: the corners transformed, and their outcodes.
                    V tx = M::madd(M::madd(M::madd(m3x, m0x, xx), m1x, yy), m2x, zz);
                    V ty = M::madd(M::madd(M::madd(m3y, m0y, xx), m1y, yy), m2y, zz);
                    V tz = M::madd(m3z, m2z, zz);
                    V tw = M::madd(M::madd(M::madd(m3w, m0w, xx), m1w, yy), m2w, zz);
                    if constexpr (Plain)
                    {
                        limits.small(zz);
                        limits.small(tw);
                    }
                    const __m128i limit = _mm_max_epi32(_mm_castps_si128(absV(tw)), _mm_set1_epi32(0x007FFFFF));
                    const auto beyond = [limit](V v) { return static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(_mm_castps_si128(v), limit)))); };
                    const V sign = splat(-0.0f);
                    const V ex = M::mul(tx, clipX), ey = M::mul(ty, clipY), ez = M::madd(clipZ0, clipZ, tw);
                    const uint32_t bits[6] = {beyond(ex), beyond(_mm_xor_ps(ex, sign)), beyond(ey), beyond(_mm_xor_ps(ey, sign)), beyond(ez), beyond(_mm_xor_ps(ez, sign))};
                    Cell &k = cells[inBatch];
                    k.code[0] = k.code[1] = k.code[2] = k.code[3] = 0u;
                    if ((bits[0] | bits[1] | bits[2] | bits[3] | bits[4] | bits[5]) != 0u)
                        for (uint32_t c = 0; c < 4u; ++c)
                            for (uint32_t b = 0; b < 6u; ++b)
                                k.code[c] |= ((bits[b] >> c) & 1u) << b;
                    _MM_TRANSPOSE4_PS(tx, ty, tz, tw);
                    _mm_store_ps(k.pos[0], tx);
                    _mm_store_ps(k.pos[1], ty);
                    _mm_store_ps(k.pos[2], tz);
                    _mm_store_ps(k.pos[3], tw);

                    ++inBatch;
                    ctx.cycles += 440u;
                    if (u <= 1 && v <= 1)
                    {
                        h00 = lane(h, 0);
                        h01 = lane(h, 1);
                        v27w = lane(first, 3);
                        lastX = static_cast<int32_t>(place[3] & 7u);
                        lastY = static_cast<int32_t>(place[3] >> 3);
                    }
                    if (inBatch == kBatchCells)
                    {
                        // 0x0af8: what the program puts away around the call.
                        ctx.isw(1002, u, 0x1u);
                        ctx.isw(1002, v, 0x2u);
                        ctx.store(999, _mm_setr_ps(i + 1.0f, j, stepU, stepV), 0xFu);
                        triangles<Plain>(inBatch);
                        inBatch = 0;
                        out = ctx.qf(kBatch);
                    }
                    i += 1.0f;
                    u = vi16(u - 1);
                } while (u > 0);
                j += 1.0f;
                v = vi16(v - 1);
            } while (v > 0);
            ctx.store(992, ampA4, 0xFu);
            ctx.store(993, ampB4, 0xFu);
            if (inBatch != 0)
                triangles<Plain>(inBatch);
        }

        template <bool Plain>
        void Sea::triangles(int32_t number) // 0x0dc8 - 0x17d0
        {
            using M = Math<Plain>;
            static constexpr uint8_t kCorner[2][3] = {{1, 0, 3}, {3, 2, 1}}; // the vertices of a cell's two triangles
            int32_t in = kBatch;
            for (int32_t c = 0; c < number; ++c)
                for (uint32_t t = 0; t < 2u; ++t, in += 9)
                {
                    const Cell &k = cells[c];
                    const uint8_t *v = kCorner[t];
                    clip = (k.code[v[0]] << 12) | (k.code[v[1]] << 6) | k.code[v[2]];
                    polygon = kPolygon;
                    if (clip == 0u) // 0x1610
                    {
                        float *out = ctx.qf(buffer + 1 + count * 9);
                        const float *src = ctx.qf(in);
                        for (uint32_t n = 0; n < 3u; ++n, out += 12, src += 12)
                        {
                            storeXyz(out, _mm_loadu_ps(src));
                            _mm_storeu_ps(out + 4, M::toInt(_mm_loadu_ps(src + 4)));
                            _mm_storeu_ps(out + 8, _mm_load_ps(k.pos[v[n]]));
                        }
                        ++count;
                    }
                    else if (!clipped(k, v[0], v[1], v[2], in))
                        failed = true;
                    if (count >= kFull)
                        send<Plain>();
                }
            // Where the program puts each triangle's vertices: the last one's stay.
            const Cell &k = cells[number - 1];
            ctx.store(kScratch + 4, _mm_load_ps(k.pos[3]), 0xFu);
            ctx.store(kScratch, _mm_load_ps(k.pos[2]), 0xFu);
            ctx.store(kScratch + 2, _mm_load_ps(k.pos[1]), 0xFu);
            if (count != 0)
                send<Plain>();
        }

        template <bool Plain>
        void Sea::send() // 0x0bd8 - 0x0db0 and the XGKICK
        {
            using M = Math<Plain>;
            const V start = bc(k1000, 1), scale = bc(k1000, 0), most = bc(k1000, 3);
            float *q = ctx.qf(buffer + 1);
            for (int32_t t = 0; t < count; ++t, q += 36)
            {
                const V a = _mm_loadu_ps(q + 8), b = _mm_loadu_ps(q + 20), c = _mm_loadu_ps(q + 32);
                const V w = _mm_shuffle_ps(_mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 3, 3, 3)), c, _MM_SHUFFLE(3, 3, 2, 0));
                const V fog = M::min(M::max(M::mul(M::sub(w, start), scale), one), most);
                V r;
                if constexpr (Plain)
                {
                    r = _mm_div_ps(one, w);
                    p = _mm_cvtss_f32(r);
                }
                else
                {
                    p = reciprocal(lane(w, 0));
                    r = _mm_setr_ps(p, vdiv(1.0f, lane(w, 1)), vdiv(1.0f, lane(w, 2)), 0.0f);
                }
                const V r0 = bc(r, 0), r1 = bc(r, 1), r2 = bc(r, 2);
                storeXyz(q, M::mul(_mm_loadu_ps(q), r0));
                storeXyz(q + 12, M::mul(_mm_loadu_ps(q + 12), r1));
                storeXyz(q + 24, M::mul(_mm_loadu_ps(q + 24), r2));
                _mm_storeu_ps(q + 8, M::toInt4(blend(M::add(M::mul(a, r0), offset), bc(fog, 0), 0x8u)));
                _mm_storeu_ps(q + 20, M::toInt4(blend(M::add(M::mul(b, r1), offset), bc(fog, 1), 0x8u)));
                _mm_storeu_ps(q + 32, M::toInt4(blend(M::add(M::mul(c, r2), offset), bc(fog, 2), 0x8u)));
            }
            ctx.store(buffer, tag, 0xEu);
            ctx.isw(buffer, 0x8000 | count, 0x1u);
            if (!ctx.kick(buffer))
                failed = true;
            std::swap(buffer, other);
            count = 0;
        }

        // 0x0ef0 - 0x14d0: Sutherland and Hodgman against w, z, y (two planes), x (two), each only if a vertex is beyond it
        // (by the outcodes; those after the first plane are its result's). A polygon is a list of (position, weights of the
        // triangle's vertices in yzw), the next one starts where the last ends. Returns false for what cannot be.
        bool Sea::clipped(const Cell &k, uint32_t i1, uint32_t i2, uint32_t i3, int32_t in)
        {
            V v15 = _mm_load_ps(k.pos[i1]), v16 = _mm_load_ps(k.pos[i2]); // the last vertex, this one
            ctx.store(kScratch + 4, v15, 0xFu);
            ctx.store(kScratch, v16, 0xFu);
            ctx.store(kScratch + 2, _mm_load_ps(k.pos[i3]), 0xFu);
            int32_t rd = kScratch, wr = kPolygon;
            const auto add = [&](V a, V b, uint32_t d) { return fmac<AR_ADD>(a, b, zero, d); };
            const auto sub = [&](V a, V b, uint32_t d) { return fmac<AR_SUB>(a, b, zero, d); };
            const auto mul = [&](V a, V b, uint32_t d) { return fmac<AR_MUL>(a, b, zero, d); };
            // Distances from the plane: x of the last vertex, y of this one. Their signs: 1 the last one is out, 2 this one.
            V d;
            const auto pair = [](V last, V now) { return _mm_unpacklo_ps(last, now); };
            const auto difference = [&](V v) { return _mm_cvtss_f32(sub(bc(v, 1), v, 1u)); };
            const auto next = [&](V v, V now) { return pair(add(zero, bc(v, 1), 1u), now); };
            const auto signs = [](V v) { return static_cast<uint32_t>(_mm_movemask_ps(v)) & 3u; };

            if ((clip & 0x820820u) != 0u) // 0x0f10
            {
                const V least = bc(k1022, 3), kx = bc(k1021, 1), ky = bc(k1022, 1), kz = bc(k1022, 2), kz0 = add(zero, bc(k1021, 2), 15u);
                const V scaleXy = pair(add(zero, kx, 1u), ky);
                d = pair(add(zero, bc(v15, 3), 1u), add(zero, bc(v16, 3), 1u));
                float den = _mm_cvtss_f32(fmac<AR_MSUB>(one, bc(v15, 3), add(zero, bc(v16, 3), 1u), 1u));
                V v17 = ctx.load(wr - 1);
                push(0u);
                do
                {
                    const V e = sub(d, least, 3u);
                    const V v14 = ctx.load(rd + 2), v19 = ctx.load(rd + 1);
                    rd += 2;
                    const float q = vdiv(1.0f, den);
                    d = next(d, add(zero, bc(v14, 3), 1u));
                    const uint32_t out = signs(e);
                    if (out == 1u || out == 2u)
                    {
                        const V v22 = mul(fmac<AR_MSUB>(v16, bc(e, 0), mul(v15, bc(e, 1), 11u), 11u), splat(q), 11u);
                        const V v21 = mul(fmac<AR_MSUB>(v19, bc(e, 0), mul(v17, bc(e, 1), 15u), 15u), splat(q), 15u);
                        ctx.store(wr++, v22, 0xBu);
                        ctx.store(wr++, v21, 0xFu);
                        push(outside(blend(mul(v22, scaleXy, 3u), sub(zero, least, 4u), 0x4u), v22));
                    }
                    if ((out & 2u) == 0u)
                    {
                        ctx.store(wr++, v16, 0xFu);
                        push(outside(blend(mul(v16, scaleXy, 3u), fmac<AR_MADD>(kz, bc(v16, 3), kz0, 4u), 0x4u), v16));
                        ctx.store(wr++, v19, 0xFu);
                    }
                    v15 = v16;
                    v16 = add(v14, zero, 15u);
                    den = difference(d);
                    v17 = v19;
                } while (rd != polygon);
                if (wr == polygon)
                    return true;
                v15 = ctx.load(wr - 2);
            }

            if ((clip & 0x7DF7DFu) == 0u)
                return fan(wr, in);
            if ((clip | 0xBEFBEFu) == 0xFFFFFFu)
                return true;
            if ((clip & 0x410410u) != 0u) // 0x1020
            {
                const V most = bc(k1021, 3);
                d = pair(sub(zero, bc(v15, 3), 1u), sub(zero, bc(v16, 3), 1u));
                float den = difference(d);
                V v17 = ctx.load(wr - 1);
                polygon = wr;
                do
                {
                    const V e = add(d, most, 3u);
                    const V v14 = ctx.load(rd + 2), v19 = ctx.load(rd + 1);
                    V v22 = add(v15, zero, 15u);
                    v15 = add(v16, zero, 15u);
                    rd += 2;
                    const float q = vdiv(1.0f, den);
                    d = next(d, sub(zero, bc(v14, 3), 1u));
                    const uint32_t out = signs(e);
                    ctx.store(wr, v22, 0xFu);
                    if (out != 3u)
                    {
                        ctx.store(wr + 1, v17, 0xFu);
                        wr += 2;
                    }
                    if (out == 1u || out == 2u)
                    {
                        const V cut = mul(fmac<AR_MSUB>(v15, bc(e, 0), mul(v22, bc(e, 1), 3u), 3u), splat(q), 3u);
                        const V v21 = mul(fmac<AR_MSUB>(v19, bc(e, 0), mul(v17, bc(e, 1), 15u), 15u), splat(q), 15u);
                        v22 = blend(blend(v22, cut, 0x3u), mul(one, most, 8u), 0x8u);
                        if (out == 1u)
                            wr -= 2;
                        ctx.store(wr++, v22, 0xFu);
                        ctx.store(wr++, v21, 0xFu);
                    }
                    v16 = add(v14, zero, 15u);
                    den = difference(d);
                    v17 = v19;
                } while (rd != polygon);
                v15 = ctx.load(wr - 2);
                if (wr == polygon)
                    return true;
            }

            struct Side
            {
                uint32_t any, all, here, component;
                bool minus;
            };
            static constexpr Side kSides[4] = {{0x3CF3CFu, 0xDF7DF7u, 0x208208u, 1u, false}, // 0x10f0
                                               {0x1C71C7u, 0xEFBEFBu, 0x104104u, 1u, true},  // 0x11f0
                                               {0x0C30C3u, 0xF7DF7Du, 0x082082u, 0u, false}, // 0x12f0
                                               {0x041041u, 0xFBEFBEu, 0x041041u, 0u, true}}; // 0x13f0
            for (const Side &side : kSides)
            {
                if ((clip & side.any) == 0u)
                    break;
                if ((clip | side.all) == 0xFFFFFFu)
                    return true;
                if ((clip & side.here) == 0u)
                    continue;
                const V slope = bc(side.component == 1u ? k1022 : k1021, 1);
                const auto distance = [&](V v)
                {
                    const V w = add(zero, bc(v, 3), 1u), c = bc(v, side.component);
                    return side.minus ? fmac<AR_MSUB>(slope, c, w, 1u) : fmac<AR_MADD>(slope, c, w, 1u);
                };
                d = pair(distance(v15), distance(v16));
                float den = difference(d);
                V v17 = ctx.load(wr - 1);
                polygon = wr;
                do
                {
                    const V e = add(d, zero, 3u);
                    const V v14 = ctx.load(rd + 2), v19 = ctx.load(rd + 1);
                    const V v22 = add(v15, zero, 15u);
                    v15 = add(v16, zero, 15u);
                    rd += 2;
                    const float q = vdiv(1.0f, den);
                    d = next(d, distance(v14));
                    const uint32_t out = signs(e);
                    ctx.store(wr, v22, 0xFu);
                    ctx.store(wr + 1, v17, 0xFu);
                    if (out != 3u)
                        wr += 2;
                    if (out == 1u || out == 2u)
                    {
                        const V cut = mul(fmac<AR_MSUB>(v15, bc(e, 0), mul(v22, bc(e, 1), 15u), 15u), splat(q), 15u);
                        const V v21 = mul(fmac<AR_MSUB>(v19, bc(e, 0), mul(v17, bc(e, 1), 15u), 15u), splat(q), 15u);
                        if (out == 1u)
                            wr -= 2;
                        ctx.store(wr++, cut, 0xFu);
                        ctx.store(wr++, v21, 0xFu);
                    }
                    v16 = add(v14, zero, 15u);
                    den = difference(d);
                    v17 = v19;
                } while (rd != polygon);
                v15 = ctx.load(wr - 2);
                if (wr == polygon)
                    return true;
            }
            return fan(wr, in);
        }

        // 0x14d8 - 0x15f8: the polygon from its last vertex back, colour and texture by the weights.
        bool Sea::fan(int32_t at, int32_t in)
        {
            if (at == polygon)
                return true;
            if (at - polygon < 6)
                return false;
            const V c1 = ctx.load(in + 1), c2 = ctx.load(in + 4), c3 = ctx.load(in + 7);
            const V t1 = ctx.load(in), t2 = ctx.load(in + 3), t3 = ctx.load(in + 6);
            const V depth = fmac<AR_ADD>(zero, m[3], zero, 4u);
            const auto mixed = [&](V a, V b, V c, V w, uint32_t dest)
            { return fmac<AR_MADD>(c, bc(w, 3), fmac<AR_MADD>(b, bc(w, 2), fmac<AR_MUL>(a, bc(w, 1), zero, dest), dest), dest); };
            struct Vertex
            {
                V position, colour, uv;
            };
            const auto take = [&]()
            {
                Vertex v;
                const V w = ctx.load(--at);
                v.colour = ftoi(mixed(c1, c2, c3, w, 15u), 0u);
                v.uv = mixed(t1, t2, t3, w, 7u);
                v.position = blend(ctx.load(--at), depth, 0x4u);
                return v;
            };
            const Vertex first = take();
            Vertex last = take();
            int32_t out = buffer + 1 + count * 9;
            const auto put = [&](const Vertex &v)
            {
                ctx.store(out, v.uv, 0x7u);
                ctx.store(out + 1, v.colour, 0xFu);
                ctx.store(out + 2, v.position, 0xFu);
                out += 3;
            };
            while (at != polygon)
            {
                const Vertex v = take();
                put(first);
                put(last);
                put(v);
                last = v;
                ++count;
            }
            return true;
        }

        template <bool Plain>
        bool Sea::run(uint32_t entryPc)
        {
            if (entryPc == 0u)
                init();
            for (uint32_t r = 0; r < 4u; ++r)
                m[r] = ld(s.vf[1 + r]);
            offset = ld(s.vf[30]);
            waveA = ctx.load(965);
            waveB = ctx.load(966);
            amount = ctx.load(967);
            centre = ctx.load(968);
            tag = ctx.load(969);
            k1000 = ctx.load(1000);
            k1021 = ctx.load(1021);
            k1022 = ctx.load(1022);
            if constexpr (Plain)
            {
                if (!finite(ctx.load(1019)) || !finite(blend(offset, waveA, 0x8u)) || !finite(blend(amount, waveA, 0x8u)) || !finite(blend(centre, waveA, 0xCu)) ||
                    !finite(k1000) || !finite(k1021) || !finite(k1022) || !ranged(waveA, 0xFu, -40, 40) || !ranged(waveB, 0xFu, -40, 40) ||
                    !ranged(m[0], 0xBu, -40, 40) || !ranged(m[1], 0xBu, -40, 40) || !ranged(m[2], 0xFu, -40, 40) || !ranged(m[3], 0xFu, -40, 40) ||
                    !ranged(k1022, 0x4u, -40, 40))
                    return false;
            }
            static constexpr float kPattern[8] = {1.0f, 0.85f, 0.73f, 0.77f, 0.75f, 0.8f, 0.73f, 0.8f};
            for (uint32_t y = 0; y < 8u; ++y)
                for (uint32_t x = 0; x < 8u; x += 4u)
                    _mm_store_ps(factor + y * 8u + x, _mm_mul_ps(_mm_loadu_ps(kPattern + x), splat(kPattern[y])));

            ctx.isw(1001, static_cast<int32_t>(s.top), 0x4u);
            ctx.isw(1001, static_cast<int32_t>(s.itop), 0x8u);
            buffer = ctx.ilw(1001, 0);
            other = ctx.ilw(1001, 1);
            if (buffer < 0 || other < 0 || buffer + 271 > kBatch || other + 271 > kBatch)
                return false;
            ctx.willWrite(buffer, 271);
            ctx.willWrite(other, 271);
            ctx.willWrite(kBatch, kBatchCells * kCellQwords);
            // 0x0dc8: the weights of a triangle's own vertices.
            ctx.store(kScratch + 1, _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f), 0xFu);
            ctx.store(kScratch + 3, _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f), 0xFu);
            ctx.store(kScratch + 5, _mm_setr_ps(0.0f, 1.0f, 0.0f, 0.0f), 0xFu);

            int32_t at = ctx.ilw(1001, 2), left = ctx.ilw(1001, 3);
            ctx.cycles += 60u;
            do
            {
                patch<Plain>(at);
                if (failed)
                    return false;
                ctx.cycles += 180u;
                at = vi16(at + 5);
                left = vi16(left - 1);
            } while (left > 0);
            ctx.isw(1001, buffer, 0x1u);
            ctx.isw(1001, other, 0x2u);
            ctx.isw(1001, at, 0x4u);
            ctx.isw(1001, left, 0x8u);
            if constexpr (Plain)
            {
                if (!limits.ok(-36))
                    return false;
            }

            s.vf[1][2] = h00;
            s.vf[2][2] = h01;
            s.vf[26][3] = lane(k1021, 3);
            s.vf[27][3] = v27w;
            s.p = p;
            s.clip = clip;
            s.vi[10] = polygon;
            s.vi[11] = 0xC0;
            s.vi[12] = lastY;
            s.vi[13] = lastY != 0 ? lastY - 1 : 0;
            s.vi[15] = lastX - 4;
            s.pc = 0x390u;
            return true;
        }
    }

    // PS2X_VU1_HLE_SEA=0: on the engine.
    Result runSea(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)mscal;
        static const bool off = []() { const char *v = std::getenv("PS2X_VU1_HLE_SEA"); return v && v[0] == '0'; }();
        if (off)
            return Result::Decline;
#if !defined(USE_SSE2NEON)
        if (ctx.bulk)
        {
            _mm_setcsr(_mm_getcsr() & ~0x3Fu);
            Sea sea(ctx);
            // Invalid (a conversion out of range), divide by zero, overflow.
            if (sea.run<true>(entryPc) && (_mm_getcsr() & 0x0Du) == 0u)
                return Result::Done;
            ctx.bulkFailed = true;
            return Result::Rollback;
        }
#endif
        Sea sea(ctx);
        return sea.run<false>(entryPc) ? Result::Done : Result::Rollback;
    }
}
}
