// VU1 HLE: RenderWare PS2 lit pipeline "litRW" (GTA SA interiors: furniture and other models with normals; see
// ps2_vu1_hle.cpp for how it is identified). Uncompressed positions and uv (floats), light list, projection.
//
// Layout of the microprogram (pcs in bytes):
//   0x0000  MSCAL init: matrix vf28-31 (1008-1011, xy moved by half of w and scaled by 1015), vf02 (1016 + 1017), output
//           buffers vi13 / vi14, path of the last stage by 1023.x -> 1023.y (qword pc / 8).
//   0x3968  MSCNT entry: jr vi15 (vi15 = 0x33, set by the E-bit pair at 0x3958) -> 0x198.
//   0x0198  per batch, 4 qwords a vertex in place: position (float), uv (float), colour and normal (integers).
//   0x0258  colour and normal to float, normal / 128 (blocks of 4 vertices). 0x0330: the same with a blend of two key frames.
//   0x0410  light list from 980 (979 = vf11), type in the int16 of .w: 2 ambient, 1 directional, 0x80 - 0x82 point / spot,
//           anything else ends it: colour = min(colour, 255) * 1019.
//   0x0d80  jr vi12: 0x1150 projection without clipping, the others clip or draw lists.
//   0x1150  projection, two vertices a round, software pipelined: ST and Q, colour, XYZF (vertices of triangles that face away
//           get the ADC bit by a second offset, 2048.5 more in w), XGKICK, E-bit at 0x3958.
//
// Implemented natively: whole runs (MSCAL at 0 or MSCNT at 0x3968) on the path 0x1150 with no blend, one ambient light first and
// then 3 to 6 directional ones, whose numbers the wide loops are exact for. Everything else is declined before anything is
// modified, and counted by reason (litRwCounts).
//
// Every register, the flags and Q end as on the VU, also what the loops leave of the vertices behind the batch: the next program may
// read it. (The skin program once left vf07.w and Q of the last vertex; this program copies vf07.w into its packet.)

#include "ps2_vu1_hle_bulk.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2vu
{
namespace hle
{
    namespace
    {
        using V = __m128;

        enum Why : uint32_t
        {
            kNative,  // done here
            kClip,    // the engine: a clipper path
            kPath,    // another path of the last stage, or not entered as expected
            kBlend,   // blend of two key frames (1020.w)
            kLights,  // another light list
            kSize,    // fewer than 3 vertices, or buffers that wrap or overlap
            kNumbers, // numbers the wide loops are not exact for (or PS2X_VU1_HLE_BULK=0)
            kWhys,
        };
        std::atomic<uint64_t> g_why[kWhys];
        VU_INLINE Result toEngine(Why why)
        {
            g_why[why].fetch_add(1u, std::memory_order_relaxed);
            return Result::Decline;
        }

        constexpr int32_t kOutLow = 0x228, kOutHigh = 0x2FC, kPathProject = 0x22A, kResume = 0x33;
        constexpr int32_t kLightList = 980, kConstants = 976;

        // One FMAC with its flags: the sticky ones add up over the run, the last one's stay as they are.
        struct Fmacs
        {
            const V zero = _mm_setzero_ps();
            uint32_t sticky = 0u;
            FmacFlags last{};

            template <uint32_t AR>
            VU_INLINE V op(V s, V t, V acc, uint32_t mask)
            {
                const V r = fmac<AR>(s, t, acc, mask, &last);
                sticky |= last.status | last.extraSticky;
                return r;
            }
            VU_INLINE V add(V s, V t, uint32_t mask) { return op<AR_ADD>(s, t, zero, mask); }
            VU_INLINE V sub(V s, V t, uint32_t mask) { return op<AR_SUB>(s, t, zero, mask); }
            VU_INLINE V mul(V s, V t, uint32_t mask) { return op<AR_MUL>(s, t, zero, mask); }
            VU_INLINE V madd(V s, V t, V acc, uint32_t mask) { return op<AR_MADD>(s, t, acc, mask); }
            VU_INLINE V msub(V s, V t, V acc, uint32_t mask) { return op<AR_MSUB>(s, t, acc, mask); }
        };

        // 0x0000 - 0x0190 for the path 0x1150 (1023.x: bits 1 and 2 clear, bit 0 set). The vi it leaves are all set again.
        void init(Ctx &ctx, Fmacs &f)
        {
            VU1State &s = ctx.s;
            const V vf00 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f), half = _mm_set1_ps(0.5f);
            const V scale = ctx.load(1015);
            for (int32_t i = 0; i < 4; ++i)
            {
                const V old = ld(s.vf[28 + i]);
                const V z = i < 3 ? f.sub(old, old, 0x4u) : f.add(vf00, bc(vf00, 3), 0x4u);
                V m = blend(ctx.load(1008 + i), z, 0x4u);
                const V shift = f.mul(m, half, 0x8u);
                m = blend(m, f.sub(m, bc(shift, 3), 0x3u), 0x3u);
                const uint32_t mask = i < 3 ? 0x3u : 0x7u;
                st(s.vf[28 + i], blend(m, f.mul(m, scale, mask), mask));
            }
            V vf02 = ld(s.vf[2]);
            vf02 = blend(ctx.load(1016), f.sub(vf02, vf02, 0x8u), 0x8u);
            st(s.vf[2], blend(vf02, f.add(vf02, ctx.load(1017), 0x3u), 0x3u));
            s.vi[13] = kOutLow;
            s.vi[14] = kOutHigh;
            ctx.isw(1023, kPathProject, 0x2u);
        }

        // 0x0258 - 0x0328: colour and normal of every slot of the blocks to float, normal / 128. Integers: always exact.
        VU_NOINLINE void unpackLoop(float *p, int32_t verts)
        {
            const V scale = _mm_set1_ps(1.0f / 128.0f);
            for (int32_t i = 0; i < verts; ++i, p += 16)
            {
                _mm_storeu_ps(p + 8, _mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p + 8))));
                _mm_storeu_ps(p + 12, _mm_mul_ps(_mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p + 12))), scale));
            }
        }

        // Directional lights of a list the program knows (one ambient light, 3 to 6 directional ones, the end), else 0.
        int32_t directionalLights(const Ctx &ctx)
        {
            if (ctx.ilw(kLightList, 3) != 2)
                return 0;
            int32_t n = 0;
            while (n < 7 && ctx.ilw(kLightList + 1 + 2 * n, 3) == 1)
                ++n;
            return n >= 3 && n <= 6 && ctx.ilw(kLightList + 1 + 2 * n, 3) == 0 ? n : 0;
        }

        // What the light stages leave in registers nothing writes before the end of the run.
        struct LightRest
        {
            V vf22;
            float vf15w, vf16w, vf19w, vf20w, vf23z, vf24z;
        };

        // 0x01f8 - 0x0508. False: numbers the wide loops are not exact for (the run is given up).
        bool lights(Ctx &ctx, Fmacs &f, int32_t top, int32_t vi11, int32_t directional, LightRest &rest)
        {
            VU1State &s = ctx.s;
            const V vf00 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f), one = _mm_set1_ps(1.0f), zero = f.zero;
            const int32_t verts = (vi11 - top) / 4;
            const V k1020 = ctx.load(1020), vf08 = ctx.load(976), vf09 = ctx.load(977), vf11 = ctx.load(979);
            V vf10 = ctx.load(978);
            f.add(k1020, zero, 0x8u); // addx.w vf24 (what 0x0230 tests)
            V vf27 = ld(s.vf[27]);    // y and z: as an earlier program left them
            vf27 = blend(vf27, f.sub(vf00, bc(k1020, 3), 0x8u), 0x8u);
            vf27 = blend(vf27, f.add(vf00, bc(k1020, 3), 0x1u), 0x1u);
            st(s.vf[27], vf27);
            f.mul(vf27, _mm_set1_ps(1.0f / 128.0f), 0xFu); // muli.xyzw vf26

            ctx.willWrite(top, 4 * verts);
            unpackLoop(ctx.qf(top), verts);

            // 0x0428 - 0x0448, for every record of the list, whatever its type: vf10.w = -979.w, the direction through 976 - 978.
            const auto turned = [&](V dir, bool whole)
            {
                const V accW = f.mul(vf00, zero, 0x8u);
                vf10 = blend(vf10, f.msub(vf00, bc(vf11, 3), accW, 0x8u), 0x8u);
                V acc = f.mul(vf08, bc(dir, 0), 0x7u);
                if (!whole)
                    return acc;
                acc = f.madd(vf09, bc(dir, 1), acc, 0x7u);
                return acc;
            };
            // Ambient: colour += record * 1020.x
            int32_t vi02 = kLightList;
            turned(ctx.load(vi02 + 1), false);
            if (!bulk::light(ctx, top, verts, bulk::Light::Ambient, f.mul(ctx.load(vi02), bc(k1020, 0), 0x7u)))
                return false;
            vi02 += 1;
            // Directional: colour += record * 1020.z * max(normal . direction, 0). The loop multiplies the block behind the last one
            // as well, whatever is there: that shows in the flags only.
            for (int32_t n = 0; n < directional; ++n, vi02 += 2)
            {
                const V dir = ctx.load(vi02 + 1);
                const V acc = turned(dir, true);
                V d = f.madd(vf10, bc(dir, 2), acc, 0x7u);
                d = f.mul(d, bc(vf10, 3), 0x7u);
                if (!bulk::light(ctx, top, verts, bulk::Light::Directional, f.mul(ctx.load(vi02), bc(k1020, 2), 0x7u), d))
                    return false;
                const V p0 = f.mul(ctx.load(vi11 + 3), d, 0x7u), p1 = f.mul(ctx.load(vi11 + 7), d, 0x7u);
                const V p2 = f.mul(ctx.load(vi11 + 11), d, 0x7u), p3 = f.mul(ctx.load(vi11 + 15), d, 0x7u);
                f.add(p0, bc(p0, 2), 0x1u);
                f.add(p1, bc(p1, 0), 0x2u);
                f.add(p2, bc(p2, 1), 0x4u);
                f.add(p3, bc(p3, 2), 0x2u);
                if (n == directional - 1)
                {
                    const V p = f.mul(ctx.load(vi11 - 5), d, 0x7u); // the third vertex of the last block
                    const V sum = f.add(f.add(p, bc(p, 1), 0x4u), bc(p, 0), 0x4u);
                    rest.vf24z = lane(vmax(sum, zero), 2);
                }
            }
            // The end of the list: the same start with whatever follows it, then the clamp.
            {
                const V behind = ctx.load(vi02 + 1);
                V acc = turned(behind, true);
                acc = f.madd(vf10, bc(behind, 2), acc, 0x7u);
                f.madd(vf11, one, acc, 0x7u);
            }
            const V k1019 = ctx.load(1019), k255 = _mm_set1_ps(255.0f);
            rest.vf22 = ctx.load(vi11 - 6);
            rest.vf23z = lane(ctx.load(vi11 - 2), 2);
            rest.vf15w = lane(ctx.load(vi11 + 14), 3);
            rest.vf16w = lane(vmin(ctx.load(vi11 + 2), k255), 3);
            rest.vf19w = lane(vmin(ctx.load(vi11 + 14), k255), 3);
            rest.vf20w = lane(k1019, 3);
            s.vi[2] = vi02;
            return bulk::light(ctx, top, verts, bulk::Light::Clamp, k1019);
        }

        // ---- 0x1150 - 0x13f8 ----------------------------------------------------------------------------------------

        // The projection's constants, as the microcode sets them up.
        struct Screen
        {
            V vf23, vf24, vf25, vf26; // columns: x, y (both without z), z and the offset
            V vf01;                   // subtracted from (screen position, fog); .w: the smallest fog
            V vf21;                   // the same for a vertex that is not to draw (2048.5 less in w)
            float vf27z, vf27w;       // numerator of Q, the largest fog
            float vf07w, vf08w;       // .w of the ST quadwords: even and odd vertices
            int32_t vi07;             // 1023.z: the sign flag of a triangle that is drawn
        };

        // Every lane not 0 (or denormal) and outside [lo, hi), which are the bits of positive floats: all ones.
        VU_INLINE __m128i outside(V v, __m128i lo, __m128i hi)
        {
            const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7FFFFFFF));
            const __m128i low = _mm_and_si128(_mm_cmpgt_epi32(a, _mm_set1_epi32(0x007FFFFF)), _mm_cmpgt_epi32(lo, a));
            return _mm_or_si128(low, _mm_cmpgt_epi32(a, _mm_sub_epi32(hi, _mm_set1_epi32(1))));
        }
        VU_INLINE __m128i powerOfTwo(int32_t e) { return _mm_set1_epi32((127 + e) << 23); }

        // The first `verts` vertices (a multiple of 4), four at a time, component by component. The screen positions of the
        // last one and its difference to the one before are handed back for the vertices that follow. MADD and MSUB are exact for products
        // that are 0 or at least 2^-78 (see fmac): positions from 2^posLow on, differences from 2^-39 on. False: a value is
        // out of these ranges.
        VU_NOINLINE bool projectLoop(const float *p, float *out, int32_t verts, const Screen &k, int32_t posLow, V &lastP, V &lastS)
        {
            const V xx = bc(k.vf23, 0), xy = bc(k.vf23, 1), xw = bc(k.vf23, 3), yx = bc(k.vf24, 0), yy = bc(k.vf24, 1), yw = bc(k.vf24, 3);
            const V zx = bc(k.vf25, 0), zy = bc(k.vf25, 1), zz = bc(k.vf25, 2), zw = bc(k.vf25, 3);
            const V ox = bc(k.vf26, 0), oy = bc(k.vf26, 1), oz = bc(k.vf26, 2), ow = bc(k.vf26, 3);
            const V sx = bc(k.vf01, 0), sy = bc(k.vf01, 1), sz = bc(k.vf01, 2), sw = bc(k.vf01, 3), swHidden = bc(k.vf21, 3);
            const V num = _mm_set1_ps(k.vf27z), fogMax = _mm_set1_ps(k.vf27w), stale = _mm_setr_ps(k.vf07w, k.vf08w, k.vf07w, k.vf08w);
            const V s16 = _mm_set1_ps(16.0f), big = _mm_set1_ps(2147483648.0f);
            const V drawnPlus = _mm_castsi128_ps(_mm_set1_epi32(k.vi07 == 0 ? -1 : 0)), drawnMinus = _mm_castsi128_ps(_mm_set1_epi32(k.vi07 == 0x20 ? -1 : 0));
            const __m128i posLo = powerOfTwo(posLow), posHi = powerOfTwo(40), uvLo = powerOfTwo(-120), uvHi = powerOfTwo(120);
            const __m128i difLo = powerOfTwo(-39), difHi = powerOfTwo(60);
            const auto fixed = [&](V v) // to integer, too large ones to the largest
            { return _mm_xor_si128(_mm_cvttps_epi32(v), _mm_castps_si128(_mm_cmpge_ps(v, big))); };
            __m128i bad = _mm_setzero_si128();
            V px = _mm_setzero_ps(), py = px, pz = px, dx = px, dy = px, dz = px;
            for (int32_t i = 0; i < verts; i += 4, p += 64, out += 48)
            {
                const V a0 = _mm_loadu_ps(p), a1 = _mm_loadu_ps(p + 16), a2 = _mm_loadu_ps(p + 32), a3 = _mm_loadu_ps(p + 48);
                const V axy01 = _mm_unpacklo_ps(a0, a1), axy23 = _mm_unpacklo_ps(a2, a3);
                const V x = _mm_movelh_ps(axy01, axy23), y = _mm_movehl_ps(axy23, axy01);
                const V z = _mm_movelh_ps(_mm_unpackhi_ps(a0, a1), _mm_unpackhi_ps(a2, a3));
                bad = _mm_or_si128(bad, _mm_or_si128(outside(x, posLo, posHi), _mm_or_si128(outside(y, posLo, posHi), outside(z, posLo, posHi))));
                const auto turn = [&](V o, V cx, V cy, V cz)
                { return _mm_add_ps(_mm_add_ps(_mm_add_ps(o, _mm_mul_ps(cx, x)), _mm_mul_ps(cy, y)), _mm_mul_ps(cz, z)); };
                const V w = turn(ow, xw, yw, zw);
                const V q = _mm_div_ps(num, w);
                const V X = _mm_mul_ps(turn(ox, xx, yx, zx), q), Y = _mm_mul_ps(turn(oy, xy, yy, zy), q);
                const V Z = _mm_mul_ps(_mm_add_ps(oz, _mm_mul_ps(zz, z)), q);
                const V fog = _mm_min_ps(_mm_max_ps(w, sw), fogMax);

                // Differences of neighbours, always odd vertex minus even one, and the facing of the triangle that ends at each
                // vertex: the sign of a.x b.y - b.x a.y, the first product rounded, the second one exact.
                if (i == 0)
                {
                    px = bc(X, 0);
                    py = bc(Y, 0);
                    pz = bc(Z, 0);
                }
                const auto shifted = [](V before, V now) { return _mm_castsi128_ps(_mm_alignr_epi8(_mm_castps_si128(now), _mm_castps_si128(before), 12)); };
                const auto difference = [&](V before, V now)
                {
                    const V b = shifted(before, now);
                    return _mm_sub_ps(_mm_blend_ps(b, now, 0xA), _mm_blend_ps(now, b, 0xA));
                };
                const V Dx = difference(px, X), Dy = difference(py, Y), Dz = difference(pz, Z);
                bad = _mm_or_si128(bad, _mm_or_si128(outside(Dx, difLo, difHi), _mm_or_si128(outside(Dy, difLo, difHi), outside(Dz, difLo, difHi))));
                const V Bx = shifted(dx, Dx), By = shifted(dy, Dy);
                const V first = _mm_mul_ps(_mm_blend_ps(Bx, Dx, 0xA), _mm_blend_ps(Dy, By, 0xA));
                const V bx = _mm_blend_ps(Dx, Bx, 0xA), ay = _mm_blend_ps(By, Dy, 0xA);
                const __m128d lo = _mm_sub_pd(_mm_cvtps_pd(first), _mm_mul_pd(_mm_cvtps_pd(bx), _mm_cvtps_pd(ay)));
                const __m128d hi = _mm_sub_pd(_mm_cvtps_pd(_mm_movehl_ps(first, first)),
                                              _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(bx, bx)), _mm_cvtps_pd(_mm_movehl_ps(ay, ay))));
                const V signs = _mm_shuffle_ps(_mm_castpd_ps(lo), _mm_castpd_ps(hi), _MM_SHUFFLE(3, 1, 3, 1));
                const V minus = _mm_castsi128_ps(_mm_srai_epi32(_mm_castps_si128(signs), 31));
                V drawn = _mm_or_ps(_mm_and_ps(minus, drawnMinus), _mm_andnot_ps(minus, drawnPlus));
                if (i == 0)
                    drawn = _mm_or_ps(drawn, _mm_castsi128_ps(_mm_setr_epi32(-1, -1, 0, 0))); // no triangle ends at the first two
                px = X;
                py = Y;
                pz = Z;
                dx = Dx;
                dy = Dy;
                dz = Dz;

                // ST and Q, colour, XYZF
                const V b0 = _mm_loadu_ps(p + 4), b1 = _mm_loadu_ps(p + 20), b2 = _mm_loadu_ps(p + 36), b3 = _mm_loadu_ps(p + 52);
                const V uv01 = _mm_unpacklo_ps(b0, b1), uv23 = _mm_unpacklo_ps(b2, b3);
                const V u = _mm_movelh_ps(uv01, uv23), v = _mm_movehl_ps(uv23, uv01);
                bad = _mm_or_si128(bad, _mm_or_si128(outside(u, uvLo, uvHi), outside(v, uvLo, uvHi)));
                const V S = _mm_mul_ps(u, q), T = _mm_mul_ps(v, q);
                const V st01 = _mm_unpacklo_ps(S, T), st23 = _mm_unpackhi_ps(S, T), qw01 = _mm_unpacklo_ps(q, stale), qw23 = _mm_unpackhi_ps(q, stale);
                _mm_storeu_ps(out, _mm_movelh_ps(st01, qw01));
                _mm_storeu_ps(out + 12, _mm_movehl_ps(qw01, st01));
                _mm_storeu_ps(out + 24, _mm_movelh_ps(st23, qw23));
                _mm_storeu_ps(out + 36, _mm_movehl_ps(qw23, st23));
                for (int32_t j = 0; j < 4; ++j)
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 12 * j + 4), fixed(_mm_loadu_ps(p + 16 * j + 8)));
                const V subW = _mm_or_ps(_mm_and_ps(drawn, sw), _mm_andnot_ps(drawn, swHidden));
                const __m128i ix = fixed(_mm_mul_ps(_mm_sub_ps(X, sx), s16)), iy = fixed(_mm_mul_ps(_mm_sub_ps(Y, sy), s16));
                const __m128i iz = fixed(_mm_mul_ps(_mm_sub_ps(Z, sz), s16)), iw = fixed(_mm_mul_ps(_mm_sub_ps(fog, subW), s16));
                const __m128i xy01 = _mm_unpacklo_epi32(ix, iy), xy23 = _mm_unpackhi_epi32(ix, iy), zw01 = _mm_unpacklo_epi32(iz, iw), zw23 = _mm_unpackhi_epi32(iz, iw);
                _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 8), _mm_unpacklo_epi64(xy01, zw01));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 20), _mm_unpackhi_epi64(xy01, zw01));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 32), _mm_unpacklo_epi64(xy23, zw23));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 44), _mm_unpackhi_epi64(xy23, zw23));
            }
            const auto lastOf = [](V x, V y, V z) { return _mm_shuffle_ps(_mm_unpackhi_ps(x, y), _mm_unpackhi_ps(z, z), _MM_SHUFFLE(3, 2, 3, 2)); };
            lastP = lastOf(px, py, pz);
            lastS = lastOf(dx, dy, dz);
            return _mm_movemask_epi8(bad) == 0;
        }

        // The smallest exponent among the numbers of the columns that are not 0; 127 when all are.
        int32_t lowestExponent(const Screen &k)
        {
            int32_t least = 127;
            const auto look = [&](V v, uint32_t mask)
            {
                for (uint32_t c = 0; c < 4u; ++c)
                {
                    const int32_t e = static_cast<int32_t>((bulk::bitsOf(v, c) >> 23) & 0xFFu);
                    if ((mask & (1u << c)) && e != 0)
                        least = std::min(least, e - 127);
                }
            };
            look(k.vf23, 0xBu);
            look(k.vf24, 0xBu);
            look(k.vf25, 0xFu);
            return least;
        }

        // 0x1150 to the end of the run. False: given up.
        bool project(Ctx &ctx, Fmacs &f, int32_t top, int32_t itop, const LightRest &rest)
        {
            VU1State &s = ctx.s;
            const V vf00 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f), one = _mm_set1_ps(1.0f), zero = f.zero;
            const V vf02 = ld(s.vf[2]), vf28 = ld(s.vf[28]), vf29 = ld(s.vf[29]), vf30 = ld(s.vf[30]), vf31 = ld(s.vf[31]);
            const V k1014 = ctx.load(1014), num = bc(k1014, 2);
            Screen k;
            k.vf26 = blend(f.add(vf31, zero, 0x7u), f.mul(vf31, num, 0x8u), 0x8u);
            k.vf23 = blend(f.add(vf28, zero, 0x3u), f.mul(vf28, num, 0x8u), 0x8u);
            k.vf24 = blend(f.add(vf29, zero, 0x3u), f.mul(vf29, num, 0x8u), 0x8u);
            k.vf25 = blend(f.add(vf30, zero, 0x7u), f.mul(vf30, num, 0x8u), 0x8u);
            k.vf01 = blend(f.sub(vf00, vf02, 0x7u), f.mul(k1014, num, 0x8u), 0x8u);
            const V vf27 = f.madd(k1014, num, f.mul(vf00, _mm_set1_ps(255.0f), 0x8u), 0x8u);
            k.vf21 = blend(f.sub(vf00, vf02, 0x7u), f.sub(k.vf01, _mm_set1_ps(2048.5f), 0x8u), 0x8u);
            k.vf27z = lane(k1014, 2);
            k.vf27w = lane(vf27, 3);
            k.vf07w = s.vf[7][3]; // as an earlier program left it
            k.vf08w = lane(ctx.load(976), 3);
            k.vi07 = ctx.ilw(1023, 2);

            // GIF tag, then 3 qwords a vertex: ST and Q, colour, XYZF
            const int32_t tag = static_cast<uint16_t>(s.vi[14]), out = tag + 1;
            ctx.willWrite(tag, 1 + 3 * itop);
            ctx.store(tag, ctx.load(1018), 0xEu);
            ctx.isw(tag, 0x8000 | itop, 0x1u);

            V lastP = zero, lastS = zero;
            const int32_t first = (itop - 1) & ~3;
            if (first != 0)
            {
                const auto finite = [](V v, uint32_t mask) { return bulk::inRange(v, mask, -120, 60); };
                const int32_t posLow = std::max(-78 - lowestExponent(k), -120);
                const float least = std::fabs(k.vf27z);
                if (!finite(k.vf23, 0xBu) || !finite(k.vf24, 0xBu) || !finite(k.vf25, 0xFu) || !finite(k.vf26, 0xFu) || !finite(k.vf01, 0xFu) ||
                    !finite(k.vf21, 0xFu) || !finite(vf27, 0x8u) || !(least >= 0x1p-60f && least < 0x1p60f) || posLow >= 40)
                    return false;
                bulk::Guard guard;
                if (!projectLoop(ctx.qf(top), ctx.qf(out), first, k, posLow, lastP, lastS) || !guard.ok())
                    return false;
            }

            // The rest one by one with every flag, and the vertex behind the batch, which the microcode has already projected (its
            // triangle too) when it leaves the loop. Even vertices use vf03 05 07 09 11 13 15 17, odd ones 04 06 08 10 12 14 16 18.
            const V v01w = bc(k.vf01, 3), v27w = bc(vf27, 3);
            V acc = zero;
            const auto turned = [&](V pos)
            {
                acc = f.mul(k.vf26, one, 0xFu);
                acc = blend(acc, f.madd(k.vf23, bc(pos, 0), acc, 0xBu), 0xBu);
                acc = blend(acc, f.madd(k.vf24, bc(pos, 1), acc, 0xBu), 0xBu);
                return f.madd(k.vf25, bc(pos, 2), acc, 0xFu);
            };
            uint32_t divided = 0u, di = 0u; // status bits of the divisions: all, the last
            const auto divide = [&](V t)
            {
                const float q = vdiv(k.vf27z, lane(t, 3), &di);
                divided |= di;
                return q;
            };
            struct Vertex
            {
                V t, screen, stq, uv, cross; // t: before the division; screen: .w fog; cross: a triangle's second FMAC
            } now{zero, zero, zero, zero, zero}, before = now;
            V accCross = zero, difBefore = zero;
            int32_t facing = 0;
            now.screen = lastP;
            for (int32_t i = first; i <= itop; ++i)
            {
                before = now;
                const int32_t at = top + 4 * i;
                const bool odd = (i & 1) != 0;
                now.t = turned(ctx.load(at));
                const V q = _mm_set1_ps(divide(now.t));
                now.screen = blend(f.mul(now.t, q, 0x7u), vmin(vmax(now.t, v01w), v27w), 0x8u);
                now.uv = ctx.load(at + 1);
                now.stq = f.mul(blend(_mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f), now.uv, 0x3u), q, 0x7u);
                difBefore = lastS;
                if (i >= 1)
                    lastS = odd ? f.sub(now.screen, before.screen, 0x7u) : f.sub(before.screen, now.screen, 0x7u);
                const int32_t facingBefore = facing;
                if (i >= 2)
                {
                    const V a = odd ? lastS : difBefore, b = odd ? difBefore : lastS;
                    accCross = f.op<AR_OPMULA>(a, b, zero, 0x7u);
                    now.cross = f.op<AR_OPMSUB>(b, a, accCross, 0x7u);
                    facing = static_cast<int32_t>(f.last.mac & 0x20u);
                }
                if (i == itop)
                {
                    facing = facingBefore; // the last FMAND was for the last vertex of the batch
                    break;
                }
                const bool drawn = i < 2 || facing == k.vi07;
                const int32_t o = out + 3 * i;
                ctx.store(o, blend(now.stq, _mm_set1_ps(odd ? k.vf08w : k.vf07w), 0x8u), 0xFu);
                ctx.store(o + 1, ftoi(ctx.load(at + 2), 0), 0xFu);
                ctx.store(o + 2, ftoi(f.sub(now.screen, drawn ? k.vf01 : k.vf21, 0xFu), 4), 0xFu);
            }
            const FmacFlags end = f.last;
            const int32_t last = itop - 1, vi10 = top + 4 * itop;
            const V next = turned(ctx.load(vi10 + 4)); // one more vertex: transformed and divided for, no more
            s.q = divide(next);
            // Z and S have been raised by now in nearly every run; if not, the wide loops may have been the first to do so.
            if (((f.sticky | (s.status >> 6)) & 3u) != 3u)
                return false;

            // `own`: the registers of the last vertex of the batch, `other`: those of the one before it and the one behind it.
            const uint32_t own = static_cast<uint32_t>(last & 1), other = 1u - own;
            const V unitZ = _mm_set1_ps(1.0f);
            const auto withXyz = [](float w, V xyz) { return blend(_mm_set1_ps(w), xyz, 0x7u); };
            const float w15[2] = {rest.vf15w, rest.vf16w}, w19[2] = {rest.vf19w, rest.vf20w};
            const V colour = ctx.load(top + 4 * last + 2), colourBehind = ctx.load(vi10 + 2);
            st(s.vf[1], k.vf01);
            st(s.vf[3 + own], ctx.load(out + 3 * last + 2));
            st(s.vf[3 + other], ctx.load(out + 3 * last - 1));
            st(s.vf[5 + own], next);
            st(s.vf[5 + other], now.t);
            s.vf[8][3] = k.vf08w;
            st(s.vf[7 + own], blend(ld(s.vf[7 + own]), before.stq, 0x7u));
            st(s.vf[7 + other], blend(ld(s.vf[7 + other]), now.stq, 0x7u));
            st(s.vf[9 + own], blend(blend(unitZ, before.uv, 0x3u), vmax(next, v01w), 0x8u));
            st(s.vf[9 + other], blend(blend(unitZ, now.uv, 0x3u), vmax(now.t, v01w), 0x8u));
            st(s.vf[11 + own], ftoi(colour, 0));
            st(s.vf[11 + other], ftoi(colourBehind, 0));
            st(s.vf[13 + own], colour);
            st(s.vf[13 + other], colourBehind);
            st(s.vf[15 + own], withXyz(w15[own], ctx.load(vi10 + 4)));
            st(s.vf[15 + other], withXyz(w15[other], ctx.load(vi10 + 8)));
            st(s.vf[17 + own], before.screen);
            st(s.vf[17 + other], now.screen);
            st(s.vf[19 + own], withXyz(w19[own], lastS));
            st(s.vf[19 + other], withXyz(w19[other], now.cross));
            st(s.vf[21], k.vf21);
            st(s.vf[22], rest.vf22);
            st(s.vf[23], blend(k.vf23, _mm_set1_ps(rest.vf23z), 0x4u));
            st(s.vf[24], blend(k.vf24, _mm_set1_ps(rest.vf24z), 0x4u));
            st(s.vf[25], k.vf25);
            st(s.vf[26], k.vf26);
            st(s.vf[27], blend(blend(ld(s.vf[27]), k1014, 0x4u), vf27, 0x8u)); // x: lights(); y: as an earlier program left it
            st(s.acc, blend(accCross, acc, 0x8u));
            s.i = 2048.5f;
            s.mac = end.mac;
            s.status = (s.status & 0xFC0u) | ((f.sticky | divided) << 6) | end.status | di;

            // 0x1400, 0x3940 - 0x3960: XGKICK, the output buffers change places
            const int32_t low = s.vi[13];
            s.vi[1] = top;
            s.vi[3] = facing;
            s.vi[4] = 0x20;
            s.vi[5] = vi16(out + 3 * itop);
            s.vi[6] = vi10;
            s.vi[7] = k.vi07;
            s.vi[8] = -32768;
            s.vi[9] = itop;
            s.vi[10] = vi10;
            s.vi[11] = top + ((4 * itop + 12) & 0x7FF0);
            s.vi[12] = kPathProject;
            s.vi[13] = s.vi[14];
            s.vi[14] = low;
            s.vi[15] = kResume;
            s.pc = 0x3968u;
            return ctx.kick(tag);
        }
    }

    // PS2X_VU1_HLE_LITRW=0: on the engine.
    Result runLitRW(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)mscal;
        static const bool off = []() { const char *v = std::getenv("PS2X_VU1_HLE_LITRW"); return v && v[0] == '0'; }();
        if (off)
            return Result::Decline;
        VU1State &s = ctx.s;
        const bool start = entryPc == 0u;
        // Second try, or the wide loops are switched off: there is no other version of them here.
        if (!ctx.bulk)
            return toEngine(kNumbers);
        if (start)
        {
            const int32_t flags = ctx.ilw(1023, 0);
            if (flags & 2)
                return toEngine(kClip);
            if ((flags & 5) != 1)
                return toEngine(kPath);
        }
        else
        {
            if (static_cast<uint16_t>(s.vi[15]) != kResume)
                return toEngine(kPath);
            const int32_t path = ctx.ilw(1023, 1);
            if (path == 0x2C6 || path == 0x34B || path == 0x311 || path == 0x3B3 || path == 0x3FF || path == 0x59E)
                return toEngine(kClip);
            if (path != kPathProject)
                return toEngine(kPath);
        }
        if ((bulk::bitsOf(ctx.load(1020), 3) & 0x7F800000u) != 0u)
            return toEngine(kBlend);
        const int32_t directional = directionalLights(ctx);
        if (directional == 0)
            return toEngine(kLights);
        const int32_t top = static_cast<int32_t>(s.top & 0x3FFu), itop = static_cast<int32_t>(s.itop & 0x3FFu);
        const int32_t vi10 = top + 4 * itop, vi11 = top + ((4 * itop + 12) & 0x7FF0);
        const int32_t tag = start ? kOutHigh : static_cast<int32_t>(static_cast<uint16_t>(s.vi[14])), tagEnd = tag + 1 + 3 * itop;
        // The microcode reads up to the third vertex behind the batch in its last rounds, after the light stages. A packet that begins
        // there (68 vertices in the second buffer, the most the game sends) has been written that far long before: the same words
        // are read here, behind the loop. 976 and up are constants.
        const bool apart = tag >= vi10 + 9 || tagEnd <= top || (tag >= vi10 && itop >= 12);
        if (itop < 3 || vi11 > kConstants || tagEnd > kConstants || !apart)
            return toEngine(kSize);

        Fmacs f;
        if (start)
            init(ctx, f);
        LightRest rest;
        if (!lights(ctx, f, top, vi11, directional, rest) || !project(ctx, f, top, itop, rest))
        {
            ctx.bulkFailed = true;
            return Result::Rollback;
        }
        const uint32_t blocks = static_cast<uint32_t>(vi11 - top) / 16u;
        ctx.cycles += (start ? 50u : 2u) + 130u + 37u * blocks + static_cast<uint32_t>(directional) * (24u + 22u * blocks) + 16u * static_cast<uint32_t>(itop);
        g_why[kNative].fetch_add(1u, std::memory_order_relaxed);
        return Result::Done;
    }

    bool litRwCounts(char *text, size_t size)
    {
        uint64_t n[kWhys], all = 0;
        for (uint32_t i = 0; i < kWhys; ++i)
            all += n[i] = g_why[i].load(std::memory_order_relaxed);
        std::snprintf(text, size, "native=%llu engine: clip=%llu path=%llu blend=%llu lights=%llu size=%llu numbers=%llu",
                      static_cast<unsigned long long>(n[kNative]), static_cast<unsigned long long>(n[kClip]), static_cast<unsigned long long>(n[kPath]),
                      static_cast<unsigned long long>(n[kBlend]), static_cast<unsigned long long>(n[kLights]), static_cast<unsigned long long>(n[kSize]),
                      static_cast<unsigned long long>(n[kNumbers]));
        return all != 0u;
    }
}
}
