// VU1 HLE: RenderWare PS2 skinned (ped/character) pipeline "skin" (see ps2_vu1_hle.cpp for how it is identified).
//
// Layout of the microprogram (pcs in bytes; GTA SA loads two variants that share [0, 0x3110)):
//   0x0000  MSCAL init: matrix vf28-31, path selection by 1023.x -> vi15 (cull/clip/projection path), E-bit later.
//   0x2f38  MSCNT entry: jr vi15 (vi15 = 0x28, set by the E-bit pair at 0x2f28) -> 0x140.
//   0x0140  per batch: xtop/xitop, vi10 = top + 4 * itop, vi11 = top + ((4 * itop + 12) & 0x7ff0), save vi06-09 to
//           1012, then the skinning loop 0x1e8 - 0x348 (4 qwords per vertex, in place):
//             in : q0 = pos.xyz (int), q0.w raw; q1 = uv (int xy, raw zw); q2 = normal.xyz (int);
//                  q3 = 4 bone weights (float), the low 16 bits of each are the bone offset (matrix at 716 + offset).
//             out: q0.xyz = blend(M) * pos / 1024, q0.w raw; q1.xy = uv / 4096; q2 = (0, 0, 0, 255);
//                  q3 = blend(rows 0-2) * normal / 128 (xyzw).
//   0x0350  restore vi06-09; lighting setup and the light loop at 0x3d8 (one block per light type) -> 0xfc0.
//   0x0fc0  back-face cull / clip / projection paths (vi15), XGKICK, E-bit at 0x2f28.
//
// Implemented natively: 0x2f38 -> skinning loop; the run is handed to the engine at 0x350 with empty pipelines and
// everything live there exact (Result::Continue).

#include "ps2_vu1_hle_impl.h"

#include <cstdlib>
#include <cstring>

namespace ps2vu
{
namespace hle
{
    namespace
    {
        VU_INLINE __m128 lqRaw(const Ctx &ctx, int32_t qword) { return ctx.load(qword); }

        // One weighted blend of 4 bone rows: ((r0 * w.x + r1 * w.y) + r2 * w.z) + r3 * w.w with the VU's
        // MULA / MADDA / MADDA / MADD sequence (destC: dest lanes).
        VU_INLINE __m128 blend4(__m128 r0, __m128 r1, __m128 r2, __m128 r3, __m128 w, uint32_t destC)
        {
            const __m128 z = _mm_setzero_ps();
            __m128 acc = fmac<AR_MUL>(r0, bc(w, 0), z, destC);
            acc = fmac<AR_MADD>(r1, bc(w, 1), acc, destC);
            acc = fmac<AR_MADD>(r2, bc(w, 2), acc, destC);
            return fmac<AR_MADD>(r3, bc(w, 3), acc, destC);
        }

        bool stageDisabled(const char *name)
        {
            const char *v = std::getenv("PS2X_HLE_SKIN_OFF"); // debugging aid: comma list of stages to leave to the engine
            return v && std::strstr(v, name) != nullptr;
        }

        const __m128 kVf00 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);

        // 0x350 - 0xfc0: prelight colours. Light records from 980 (979 = vf11), type in the int16 of .w:
        //   1    directional (2 qwords): colour * 1020.z, direction through the 976-978 matrix (scaled by 976.w);
        //   2    ambient (1 qword):      colour * 1020.x;
        //   0x80-0x82 point/spot (handed to the engine at 0x3e0);
        //   anything else ends the list: colour = min(colour, 255) * 1019 (xyzw).
        // Every light pass works on blocks of 4 vertices (vi01 .. vi11, step 16): up to 3 slots past the batch are
        // written too, as the microcode does.
        Result runLights(Ctx &ctx, int32_t top, int32_t vi10, int32_t vi11)
        {
            VU1State &s = ctx.s;
            const __m128 vf00 = kVf00;
            const __m128 zero = _mm_setzero_ps();
            const int32_t blocks = (vi16(vi11 - top) & 0xFFFF) / 16;

            // 0x350 - 0x3d8
            s.vi[6] = ctx.ilw(1012, 0);
            s.vi[7] = ctx.ilw(1012, 1);
            s.vi[8] = ctx.ilw(1012, 2);
            s.vi[9] = ctx.ilw(1012, 3);
            s.vf[15][3] = lane(fmac<AR_SUB>(vf00, vf00, zero, 0x8u), 3);       // sub.w vf15, vf00, vf00
            const __m128 vf03 = ctx.load(1020);
            __m128 vf25 = blend(fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 0x7u),    // addw.xyz vf25, vf00, vf00w
                                fmac<AR_ADD>(vf00, bc(vf00, 0), zero, 0x8u), 0x8u); // addx.w vf25, vf00, vf00x
            __m128 vf08 = ctx.load(976), vf09 = ctx.load(977);
            s.vf[24][3] = lane(fmac<AR_ADD>(vf03, bc(vf00, 0), zero, 0x8u), 3); // addx.w vf24, vf03, vf00x
            __m128 vf27 = blend(ld(s.vf[27]), vf00, 0x6u);                       // move.yz vf27, vf00
            vf27 = blend(vf27, fmac<AR_SUB>(vf00, bc(vf03, 3), zero, 0x8u), 0x8u); // subw.w vf27, vf00, vf03w
            vf27 = blend(vf27, fmac<AR_ADD>(vf00, bc(vf03, 3), zero, 0x1u), 0x1u); // addw.x vf27, vf00, vf03w
            st(s.vf[3], vf03);
            st(s.vf[25], vf25);
            st(s.vf[27], vf27);
            s.vi[4] = 1;
            s.i = 1.0f / 128.0f;
            if (ctx.ilw(980, 3) == 0)
            {
                // ibeq vi03, vi00 -> 0xfc0 (no lights)
                st(s.vf[8], vf08);
                st(s.vf[9], vf09);
                s.vi[3] = 0;
                s.pc = 0xFC0u;
                ctx.cycles += 12u;
                return Result::Continue;
            }
            __m128 vf10 = ctx.load(978);
            vf08 = blend(vf08, fmac<AR_MUL>(vf08, bc(vf08, 3), zero, 0x7u), 0x7u);
            vf09 = blend(vf09, fmac<AR_MUL>(vf09, bc(vf08, 3), zero, 0x7u), 0x7u);
            vf10 = blend(vf10, fmac<AR_MUL>(vf10, bc(vf08, 3), zero, 0x7u), 0x7u);
            st(s.vf[26], fmac<AR_MUL>(vf27, _mm_set1_ps(1.0f / 128.0f), zero, 0xFu)); // muli.xyzw vf26, vf27
            const __m128 vf11 = ctx.load(979);
            st(s.vf[8], vf08);
            st(s.vf[9], vf09);
            st(s.vf[10], vf10);
            st(s.vf[11], vf11);
            s.vi[5] = 2;
            int32_t vi02 = 980;
            ctx.cycles += 20u;

            for (;;)
            {
                // 0x3e0: dispatch on the type
                const int32_t type = ctx.ilw(vi02, 3);
                if (type == 0x80 || type == 0x81 || type == 0x82)
                {
                    // Point/spot lights: the engine runs this light and the rest of the list.
                    s.vi[2] = vi02;
                    s.pc = 0x3E0u;
                    return Result::Continue;
                }
                const __m128 vf05 = ctx.load(vi02 + 1);
                __m128 vf04 = ctx.load(vi02);
                s.vi[6] = 0x80;
                if (type == 2)
                {
                    // 0x608: ambient. vf04.xyz *= vf03.x; colour.xyz += vf04
                    vf04 = fmac<AR_MUL>(vf04, bc(vf03, 0), zero, 0x7u);
                    for (int32_t v = 0; v < 4 * blocks; ++v)
                    {
                        const int32_t q = top + 4 * v + 2;
                        ctx.store(q, fmac<AR_ADD>(ctx.load(q), vf04, zero, 0x7u), 0x7u);
                    }
                    vi02 = vi16(vi02 + 1);
                    ctx.cycles += 12u + 9u * static_cast<uint32_t>(blocks);
                    continue;
                }
                // 0x408 - 0x418: vf07.xyz = direction through the matrix
                __m128 acc = fmac<AR_MUL>(vf08, bc(vf05, 0), zero, 0x7u);
                acc = fmac<AR_MADD>(vf09, bc(vf05, 1), acc, 0x7u);
                __m128 vf07 = fmac<AR_MADD>(vf10, bc(vf05, 2), acc, 0x7u);
                s.vi[7] = 0x81;
                if (type == 1)
                {
                    // 0x4e8: directional. d = -vf07; L = vf04 * vf03.z; colour.xyz += L * max(dot(n, d), 0)
                    // with the microcode's per-slot summation order of the products.
                    vf07 = fmac<AR_SUB>(vf00, vf07, zero, 0x7u);
                    vf04 = fmac<AR_MUL>(vf04, bc(vf03, 2), zero, 0x7u);
                    for (int32_t b = 0; b < blocks; ++b)
                    {
                        const int32_t B = top + 16 * b;
                        const __m128 p0 = fmac<AR_MUL>(ctx.load(B + 3), vf07, zero, 0x7u);
                        const __m128 p1 = fmac<AR_MUL>(ctx.load(B + 7), vf07, zero, 0x7u);
                        const __m128 p2 = fmac<AR_MUL>(ctx.load(B + 11), vf07, zero, 0x7u);
                        const __m128 p3 = fmac<AR_MUL>(ctx.load(B + 15), vf07, zero, 0x7u);
                        // vf24.x = (p0.x + p0.z) + p0.y; .y = (p1.y + p1.x) + p1.z; .z = (p2.z + p2.y) + p2.x;
                        // .w = p3.x + (p3.y + p3.z)
                        const __m128 a = _mm_setr_ps(lane(p0, 0), lane(p1, 1), lane(p2, 2), lane(p3, 1));
                        const __m128 b1 = _mm_setr_ps(lane(p0, 2), lane(p1, 0), lane(p2, 1), lane(p3, 2));
                        const __m128 b2 = _mm_setr_ps(lane(p0, 1), lane(p1, 2), lane(p2, 0), lane(p3, 0));
                        const __m128 sum = fmac<AR_ADD>(fmac<AR_ADD>(a, b1, zero, 0xFu), b2, zero, 0xFu);
                        const __m128 dot = vmax(sum, zero);
                        for (uint32_t j = 0; j < 4u; ++j)
                        {
                            const int32_t q = B + 4 * static_cast<int32_t>(j) + 2;
                            const __m128 c = fmac<AR_ADD>(ctx.load(q), vf00, zero, 0x7u); // adda.xyz ACC, col, vf00
                            ctx.store(q, fmac<AR_MADD>(vf04, bc(dot, j), c, 0x7u), 0x7u);
                        }
                    }
                    vi02 = vi16(vi02 + 2);
                    ctx.cycles += 30u + 19u * static_cast<uint32_t>(blocks);
                    continue;
                }
                // 0x448: end of the list. colour = min(colour, 255) * 1019 (xyzw)
                const __m128 vf20 = ctx.load(1019);
                const __m128 i255 = _mm_set1_ps(255.0f);
                for (int32_t v = 0; v < 4 * blocks; ++v)
                {
                    const int32_t q = top + 4 * v + 2;
                    ctx.store(q, fmac<AR_MUL>(vmin(ctx.load(q), i255), vf20, zero, 0xFu), 0xFu);
                }
                s.vi[2] = vi02;
                s.vi[3] = vi16(vi11 + 16);
                s.vi[6] = 0x82;
                s.i = 255.0f;
                s.pc = 0xFC0u;
                ctx.cycles += 16u + 9u * static_cast<uint32_t>(blocks);
                (void)vi10;
                return Result::Continue;
            }
        }

        // Screen transform of the strip cull and projection: matrix columns c0..c2 (+ offset c3) from vf28-31.
        struct CullXform
        {
            __m128 c0, c1, c2, accBase;
            VU_INLINE __m128 xform(__m128 v) const
            {
                __m128 a = fmac<AR_MADD>(c0, bc(v, 0), accBase, 0x7u);
                a = fmac<AR_MADD>(c1, bc(v, 1), a, 0x7u);
                return fmac<AR_MADD>(c2, bc(v, 2), a, 0x7u);
            }
            // addax.z ACC, d, dx; maddy.z vf00, vf06, dy (vf06.z = 1) -> MAC & 0x20 (sign of z)
            static VU_INLINE int32_t dotSign(__m128 d)
            {
                const __m128 acc = fmac<AR_ADD>(d, bc(d, 0), _mm_setzero_ps(), 0x4u);
                FmacFlags f{};
                (void)fmac<AR_MADD>(_mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f), bc(d, 1), acc, 0x4u, &f);
                return static_cast<int32_t>(f.mac & 0x20u);
            }
        };

        // 0x1270 - 0x1410: back-face cull of a triangle strip (4 qwords per vertex). Each triangle's facing is the sign
        // of the z of dot(cross(...)) on the screen-transformed vertices; FMAND reads it (MAC z sign) half an iteration
        // later. Culled triangles get 0x8000 or-ed into the int16 w of their last vertex. Returns vi02 (non-zero: all
        // culled). Needs itop >= 3.
        int32_t stripCull(Ctx &ctx, int32_t top, int32_t vi10)
        {
            VU1State &s = ctx.s;
            const __m128 vf00 = kVf00;
            const __m128 zero = _mm_setzero_ps();
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 vf28 = ld(s.vf[28]), vf29 = ld(s.vf[29]), vf30 = ld(s.vf[30]), vf31 = ld(s.vf[31]);
            auto addW = [&](__m128 v) { return fmac<AR_ADD>(vf00, bc(v, 3), zero, 0x4u); }; // addw.z d, vf00, vw
            CullXform k;
            // vf01: z = vf28.w, xy = max(vf28, vf28); vf03/vf04: xy = vf29/vf30.xy (move), z = .w
            k.c0 = blend(blend(ld(s.vf[1]), addW(vf28), 0x4u), vmax(vf28, vf28), 0x3u);
            k.c1 = blend(blend(ld(s.vf[3]), vf29, 0x3u), addW(vf29), 0x4u);
            k.c2 = blend(blend(ld(s.vf[4]), vf30, 0x3u), addW(vf30), 0x4u);
            // vf05: xy = vf31.xy + vf00.w, z = vf31.w
            __m128 vf05 = blend(ld(s.vf[5]), fmac<AR_ADD>(vf31, bc(vf00, 3), zero, 0x3u), 0x3u);
            vf05 = blend(vf05, addW(vf31), 0x4u);
            k.accBase = fmac<AR_MUL>(vf05, one, zero, 0x7u); // mulaw.xyz ACC, vf05, vf00w
            st(s.vf[1], k.c0);
            st(s.vf[3], k.c1);
            st(s.vf[4], k.c2);
            st(s.vf[5], vf05);

            // Prologue (0x1270 - 0x1350).
            int32_t vi04 = vi16(top + 8);
            __m128 vf07 = k.xform(ctx.load(top + 4));
            __m128 vf08 = k.xform(ctx.load(vi04));
            __m128 vf10 = k.xform(ctx.load(top));
            __m128 acc = fmac<AR_OPMULA>(vf08, vf07, zero, 0x7u);
            __m128 vf11 = fmac<AR_OPMSUB>(vf07, vf08, acc, 0x7u);
            __m128 vf09 = k.xform(ctx.load(vi04 + 4));
            vf10 = fmac<AR_MUL>(vf11, vf10, zero, 0x7u);
            int32_t vi05 = ctx.ilw(vi04, 3);
            const int32_t vi01 = -32768;
            int32_t vi02 = -32768;
            int32_t vi06 = 0, vi07 = 0;
            int32_t macSign = CullXform::dotSign(vf10);
            uint32_t tris = 0;
            for (;;)
            {
                // 0x1358
                vf10 = vmax(vf08, vf08);
                vf11 = vf09;
                acc = fmac<AR_OPMULA>(vf10, vf11, zero, 0x7u);
                __m128 vf12 = ctx.load(vi04 + 8);
                vi07 = vi16(vi04 + 4);
                vf08 = fmac<AR_OPMSUB>(vf11, vf10, acc, 0x7u);
                vi06 = vi16(macSign + 0x7FE0) & vi01;
                vf12 = k.xform(vf12);
                vf07 = fmac<AR_MUL>(vf08, vf07, zero, 0x7u);
                vi05 |= vi06;
                ctx.isw(vi04, vi05, 0x8u);
                vi02 &= vi06;
                macSign = CullXform::dotSign(vf07);
                vi06 = ctx.ilw(vi04 + 4, 3);
                ++tris;
                if (vi07 == vi10)
                    break;
                // 0x13b8
                vf07 = vmax(vf11, vf11);
                vf08 = vf12;
                acc = fmac<AR_OPMULA>(vf08, vf07, zero, 0x7u);
                vf09 = ctx.load(vi07 + 8);
                vi04 = vi16(vi07 + 4);
                vf11 = fmac<AR_OPMSUB>(vf07, vf08, acc, 0x7u);
                vi05 = vi16(macSign + 0x7FE0) & vi01;
                vf09 = k.xform(vf09);
                vf10 = fmac<AR_MUL>(vf11, vf10, zero, 0x7u);
                vi06 |= vi05;
                ctx.isw(vi07, vi06, 0x8u);
                vi02 &= vi05;
                macSign = CullXform::dotSign(vf10);
                vi05 = ctx.ilw(vi07 + 4, 3);
                ++tris;
                if (vi04 == vi10)
                    break;
            }
            s.vi[1] = vi01;
            s.vi[2] = vi02;
            s.vi[3] = 0x20;
            s.vi[4] = vi04;
            s.vi[5] = vi05;
            s.vi[6] = vi06;
            s.vi[7] = vi07;
            ctx.cycles += 40u + 12u * tris;
            return vi02;
        }

        // 0x1660 - 0x1878: projection of a batch with no vertex outside the guard band, GIF packet at vi14:
        // tag (nloop = itop | EOP, rest from 1018), then per vertex STQ (xyz), RGBA (ftoi0 of the colour), XYZF
        // (ftoi4 of the screen position minus vf10 / vf11, the latter when the vertex's int16 w is non-zero, i.e. ADC).
        // Then the output buffers rotate (vi12, vi13, vi14), XGKICK, and the run ends at 0x2f28.
        bool projectNoClip(Ctx &ctx, int32_t top, int32_t itop)
        {
            VU1State &s = ctx.s;
            // The microcode reads the vertices a few at a time ahead of its packet stores: an output buffer that overlaps
            // the input (or 1014/1018) is not handled here.
            {
                const uint32_t out = static_cast<uint16_t>(s.vi[14]) & 0x3FFu;
                const uint32_t outEnd = out + 1u + 3u * static_cast<uint32_t>(itop);
                const uint32_t in = static_cast<uint32_t>(top), inEnd = in + 4u * static_cast<uint32_t>(itop) + 12u;
                if (outEnd > 1014u || (out < inEnd && in < outEnd))
                    return false;
            }
            const __m128 vf00 = kVf00;
            const __m128 zero = _mm_setzero_ps();
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 vf28 = ld(s.vf[28]), vf29 = ld(s.vf[29]), vf30 = ld(s.vf[30]), vf31 = ld(s.vf[31]);
            const __m128 vf02 = ld(s.vf[2]);

            const int32_t vi09 = static_cast<int16_t>(s.vi[9]) | -32768; // ior vi09, vi08 (0x8000), vi09
            const __m128 vf01 = blend(ld(s.vf[1]), ctx.load(1018), 0xEu);
            const __m128 vf07 = blend(ld(s.vf[7]), ctx.load(1014), 0xCu);
            const __m128 z7 = bc(vf07, 2);
            __m128 vf03 = blend(ld(s.vf[3]), vmax(vf31, vf31), 0x7u);
            __m128 vf04 = blend(ld(s.vf[4]), vmax(vf28, vf28), 0x3u);
            __m128 vf06 = blend(ld(s.vf[6]), vmax(vf30, vf30), 0x7u);
            const __m128 accW = fmac<AR_MUL>(vf00, _mm_set1_ps(255.0f), zero, 0x8u); // mulai.w ACC, vf00
            vf03 = blend(vf03, fmac<AR_MUL>(vf31, z7, zero, 0x8u), 0x8u);
            vf04 = blend(vf04, fmac<AR_MUL>(vf28, z7, zero, 0x8u), 0x8u);
            __m128 vf05 = blend(ld(s.vf[5]), fmac<AR_MUL>(vf29, z7, zero, 0x8u), 0x8u);
            vf06 = blend(vf06, fmac<AR_MUL>(vf30, z7, zero, 0x8u), 0x8u);
            __m128 vf10 = blend(fmac<AR_SUB>(vf00, vf02, zero, 0x7u), fmac<AR_MUL>(vf07, z7, zero, 0x8u), 0x8u);
            vf05 = blend(vf05, vf29, 0x3u); // move.xy vf05, vf29
            const __m128 vf12w = bc(fmac<AR_MADD>(vf07, z7, accW, 0x8u), 3);
            const __m128 vf11 = fmac<AR_MSUB>(vf00, _mm_set1_ps(2048.5f), fmac<AR_MUL>(vf10, one, zero, 0xFu), 0xFu);
            const __m128 maxW = bc(vf10, 3);

            auto xform = [&](__m128 v)
            {
                __m128 a = fmac<AR_MUL>(vf03, one, zero, 0xFu);           // mulaw.xyzw ACC, vf03, vf00w
                a = blend(a, fmac<AR_MADD>(vf04, bc(v, 0), a, 0xBu), 0xBu); // maddax.xyw
                a = blend(a, fmac<AR_MADD>(vf05, bc(v, 1), a, 0xBu), 0xBu); // madday.xyw
                return fmac<AR_MADD>(vf06, bc(v, 2), a, 0xFu);             // maddz.xyzw
            };

            // GIF tag
            ctx.store(s.vi[14] & 0xFFFF, vf01, 0xEu);
            ctx.isw(s.vi[14] & 0xFFFF, vi09, 0x1u);
            const __m128 uvz = _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f);
            float q = s.q;
            for (int32_t k = 0; k < itop; ++k)
            {
                const int32_t v = top + 4 * k;
                const int32_t o = static_cast<uint16_t>(s.vi[14]) + 1 + 3 * k;
                const __m128 p = xform(ctx.load(v));
                q = vdiv(lane(vf07, 2), lane(p, 3)); // div Q, vf07z, pw
                const __m128 qv = _mm_set1_ps(q);
                const __m128 w = vmin(vmax(p, maxW), vf12w); // max.w / mini.w
                const __m128 pq = blend(fmac<AR_MUL>(p, qv, zero, 0x7u), w, 0x8u);
                const __m128 stq = fmac<AR_MUL>(blend(uvz, ctx.load(v + 1), 0x3u), qv, zero, 0x7u);
                const __m128 off = ctx.ilw(v, 3) != 0 ? vf11 : vf10;
                ctx.store(o, stq, 0x7u);
                ctx.store(o + 1, ftoi(ctx.load(v + 2), 0), 0xFu);
                ctx.store(o + 2, ftoi(fmac<AR_SUB>(pq, off, zero, 0xFu), 4), 0xFu);
            }
            s.q = q;

            // 0x1840: vi07 = vi10; rotate the buffers; xgkick; b 0x2f28 (vi14 = vi12 in the slot); E-bit pair
            const int32_t a = s.vi[12], b = s.vi[13], c = s.vi[14];
            s.vi[7] = s.vi[10];
            s.vi[8] = -32768;
            s.vi[9] = vi09;
            s.vi[12] = b;
            s.vi[13] = a;
            s.vi[14] = b;
            s.vi[15] = 0x28;
            st(s.vf[3], vf03);
            st(s.vf[4], vf04);
            st(s.vf[5], vf05);
            st(s.vf[6], vf06);
            st(s.vf[1], vf01);
            st(s.vf[10], vf10);
            st(s.vf[11], vf11);
            s.i = 2048.5f;
            ctx.cycles += 40u + 12u * static_cast<uint32_t>(itop);
            return ctx.kick(static_cast<int32_t>(static_cast<uint16_t>(c)));
        }

        // 0xfc0 - end of the run: cull dispatch, strip cull, path by vi15 (1023.y).
        Result runTail(Ctx &ctx, int32_t top, int32_t itop)
        {
            VU1State &s = ctx.s;
            static const bool cullOff = stageDisabled("cull");
            static const bool projOff = stageDisabled("proj");
            if (cullOff)
                return Result::Continue; // s.pc = 0xfc0
            // 0xfc0: vi15 = 1023.y, vi02 = 1023.x, vi01 = 4 & vi02, xtop vi11
            const int32_t vi15 = ctx.ilw(1023, 1);
            const int32_t flags = ctx.ilw(1023, 0);
            s.vi[15] = vi15;
            s.vi[2] = flags;
            s.vi[1] = 4 & flags;
            s.vi[11] = top;
            ctx.cycles += 9u;
            if ((flags & 4) != 0)
            {
                s.pc = 0x1008u; // triangle-list cull: engine
                return Result::Continue;
            }
            if (itop < 3)
            {
                s.pc = 0x1270u;
                return Result::Continue;
            }
            int32_t path = vi15;
            if (stripCull(ctx, top, s.vi[10]) != 0)
                path = 0x5E5; // 0x1428: everything culled -> 0x2f28
            // 0x1430: jr vi15, xtop vi11 in the slot
            s.vi[15] = path;
            s.vi[11] = top;
            const uint32_t next = (static_cast<uint32_t>(static_cast<uint16_t>(path)) * 8u) & 0x3FFFu;
            if (next == 0x2F28u)
            {
                s.vi[15] = 0x28;
                s.pc = 0x2F38u;
                return Result::Done;
            }
            if (next == 0x1660u && !projOff)
            {
                if (!projectNoClip(ctx, top, itop))
                    return Result::Rollback;
                s.pc = 0x2F38u;
                return Result::Done;
            }
            if (next >= 0x3110u)
                return Result::Rollback;
            s.pc = next;
            return Result::Continue;
        }
    }

    Result runSkin(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)mscal;
        static const bool skinOff = stageDisabled("skin");
        VU1State &s = ctx.s;
        if (skinOff || entryPc != 0x2f38u || s.vi[15] != 0x28)
            return Result::Decline; // init (pc 0) and anything else: engine

        // 0x140
        const int32_t top = static_cast<int32_t>(s.top & 0x3FFu);
        const int32_t itop = static_cast<int32_t>(s.itop & 0x3FFu);
        if (itop == 0 || top + 4 * itop + 4 > 1024)
            return Result::Decline; // loop would not stop / buffer wraps the data memory: engine
        const int32_t vi10 = vi16(top + 4 * itop);
        const int32_t vi11 = vi16(top + ((4 * itop + 12) & 0x7FF0));

        // 0x198: isw vi06, vi07, vi08 (= 0x7ff0), vi09 -> 1012.xyzw
        ctx.isw(1012, s.vi[6], 0x1u);
        ctx.isw(1012, s.vi[7], 0x2u);
        ctx.isw(1012, 0x7FF0, 0x4u);
        ctx.isw(1012, itop, 0x8u);

        const __m128 vf00 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        const __m128 zero = _mm_setzero_ps();
        // muli.xyzw vf01, vf00 (I = 255); addi.x vf03 (I = 1/1024); addi.y vf04 (I = 1/4096); addi.z vf05 (I = 1/128)
        const __m128 vf01 = fmac<AR_MUL>(vf00, _mm_set1_ps(255.0f), zero, 0xFu);
        const __m128 sPos = bc(fmac<AR_ADD>(vf00, _mm_set1_ps(1.0f / 1024.0f), zero, 0x1u), 0);
        const __m128 sUv = bc(fmac<AR_ADD>(vf00, _mm_set1_ps(1.0f / 4096.0f), zero, 0x2u), 1);
        const __m128 sNrm = bc(fmac<AR_ADD>(vf00, _mm_set1_ps(1.0f / 128.0f), zero, 0x4u), 2);
        const __m128 one = bc(vf00, 3);

        for (int32_t k = 0; k < itop; ++k)
        {
            const int32_t q = top + 4 * k;
            const __m128 raw0 = lqRaw(ctx, q), raw1 = lqRaw(ctx, q + 1), raw2 = lqRaw(ctx, q + 2), w = lqRaw(ctx, q + 3);
            int32_t bone[4];
            for (uint32_t c = 0; c < 4u; ++c)
            {
                bone[c] = ctx.ilw(q + 3, c);
                // The loop reads the bone rows interleaved with its in-place stores: a matrix inside the vertex
                // buffer would see a different mix of old and new data. Never seen; leave it to the engine.
                for (int32_t row = 716; row <= 719; ++row)
                    if ((static_cast<uint32_t>(row + bone[c] - top) & 0x3FFu) < static_cast<uint32_t>(4 * itop))
                        return Result::Rollback;
            }
            const __m128 pos = fmac<AR_MUL>(itof(raw0, 0), sPos, zero, 0x7u);
            const __m128 uv = fmac<AR_MUL>(itof(raw1, 0), sUv, zero, 0x3u);
            const __m128 nrm = fmac<AR_MUL>(itof(raw2, 0), sNrm, zero, 0x7u);

            const __m128 t = blend4(lqRaw(ctx, 719 + bone[0]), lqRaw(ctx, 719 + bone[1]), lqRaw(ctx, 719 + bone[2]),
                                    lqRaw(ctx, 719 + bone[3]), w, 0x7u);
            const __m128 r0 = blend4(lqRaw(ctx, 716 + bone[0]), lqRaw(ctx, 716 + bone[1]), lqRaw(ctx, 716 + bone[2]),
                                     lqRaw(ctx, 716 + bone[3]), w, 0xFu);
            const __m128 r1 = blend4(lqRaw(ctx, 717 + bone[0]), lqRaw(ctx, 717 + bone[1]), lqRaw(ctx, 717 + bone[2]),
                                     lqRaw(ctx, 717 + bone[3]), w, 0xFu);
            const __m128 r2 = blend4(lqRaw(ctx, 718 + bone[0]), lqRaw(ctx, 718 + bone[1]), lqRaw(ctx, 718 + bone[2]),
                                     lqRaw(ctx, 718 + bone[3]), w, 0xFu);

            // mulaw.xyz ACC, t, 1; maddax/madday ACC, r0/r1, pos.x/y; maddz.xyz out, r2, pos.z
            __m128 acc = fmac<AR_MUL>(t, one, zero, 0x7u);
            acc = fmac<AR_MADD>(r0, bc(pos, 0), acc, 0x7u);
            acc = fmac<AR_MADD>(r1, bc(pos, 1), acc, 0x7u);
            const __m128 outPos = fmac<AR_MADD>(r2, bc(pos, 2), acc, 0x7u);
            // mulax.xyzw ACC, r0, n.x; madday ACC, r1, n.y; maddz.xyzw out, r2, n.z
            acc = fmac<AR_MUL>(r0, bc(nrm, 0), zero, 0xFu);
            acc = fmac<AR_MADD>(r1, bc(nrm, 1), acc, 0xFu);
            const __m128 outNrm = fmac<AR_MADD>(r2, bc(nrm, 2), acc, 0xFu);

            ctx.store(q, blend(raw0, outPos, 0x7u), 0xFu);
            ctx.store(q + 1, blend(raw1, uv, 0x3u), 0xFu);
            ctx.store(q + 2, vf01, 0xFu);
            ctx.store(q + 3, outNrm, 0xFu);
        }

        // 0x350: ilw vi06-09 <- 1012 (the values saved above). Live at 0x350: vf02.w vf28-31 vi01 vi10 vi11 P.
        st(s.vf[1], vf01);
        s.i = 1.0f / 128.0f;
        s.vi[1] = top;
        s.vi[3] = vi10;
        s.vi[10] = vi10;
        s.vi[11] = vi11;
        s.vi[15] = ctx.ilw(1023, 1);
        ctx.cycles += 30u + 24u * static_cast<uint32_t>(itop);
        static const bool lightsOff = stageDisabled("lights");
        if (lightsOff)
        {
            s.pc = 0x350u;
            return Result::Continue;
        }
        const Result r = runLights(ctx, top, vi10, vi11);
        if (r != Result::Continue || s.pc != 0xFC0u)
            return r;
        return runTail(ctx, top, itop);
    }
}
}
