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
// Implemented natively: MSCAL at 0 and MSCNT at 0x2f38, to the end of the run; point lights, list culls and clipped
// triangles that are drawn are handed to the engine with empty pipelines and everything live there exact
// (Result::Continue).

#include "ps2_vu1_hle_bulk.h"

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

        // PS2X_VU1_SKIN_TAILS=0: the last 8 to 11 vertices of a batch by the transcription, as in the other programs. Here
        // hardly any register outlives a stage, so the bulk loops may go on to the last ones.
        bool shortTails()
        {
            static const bool on = []() { const char *v = std::getenv("PS2X_VU1_SKIN_TAILS"); return !(v && v[0] == '0'); }();
            return on;
        }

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
            // Blocks for the bulk loops: not the last one when it runs past the batch (anything may be there).
            int32_t bulkBlocks = ctx.bulk ? (vi10 - top) / 16 : 0;
            if (ctx.bulk && bulkBlocks < blocks && shortTails())
            {
                // The slots past the batch hold what an earlier batch left there: normal numbers nearly always.
                bool plain = top + 16 * blocks <= 1024;
                for (int32_t q = top + 16 * bulkBlocks; plain && q < top + 16 * blocks; q += 4)
                    plain = q < vi10 || (bulk::inRange(ctx.load(q + 2), 0xFu, -40, 40) && bulk::inRange(ctx.load(q + 3), 0xFu, -40, 40));
                if (plain)
                    bulkBlocks = blocks;
            }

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
                    if (bulkBlocks != 0 && !bulk::light(ctx, top, 4 * bulkBlocks, bulk::Light::Ambient, vf04))
                    {
                        ctx.bulkFailed = true;
                        return Result::Rollback;
                    }
                    for (int32_t v = 4 * bulkBlocks; v < 4 * blocks; ++v)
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
                    if (bulkBlocks != 0 && !bulk::light(ctx, top, 4 * bulkBlocks, bulk::Light::Directional, vf04, vf07))
                    {
                        ctx.bulkFailed = true;
                        return Result::Rollback;
                    }
                    for (int32_t b = bulkBlocks; b < blocks; ++b)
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
                if (bulkBlocks != 0 && !bulk::light(ctx, top, 4 * bulkBlocks, bulk::Light::Clamp, vf20))
                {
                    ctx.bulkFailed = true;
                    return Result::Rollback;
                }
                for (int32_t v = 4 * bulkBlocks; v < 4 * blocks; ++v)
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

            // The first triangles with the bulk loop, the last ones (two or more passes of the loop below) here.
            bool culled = true;
            const int32_t verts = (vi10 - top) / 4;
            const int32_t first = ctx.bulk && verts >= 8 && shortTails() ? (verts - 4) & ~3 : bulk::count(ctx, verts);
            int32_t start = top;
            if (first != 0)
            {
                const __m128 m[4] = {k.c0, k.c1, k.c2, vf05};
                if (!bulk::cull<4>(ctx, top, first, m, culled))
                {
                    ctx.bulkFailed = true;
                    return 0;
                }
                start = top + 4 * (first - 2);
                ctx.cycles += 12u * static_cast<uint32_t>(first);
            }

            // Prologue (0x1270 - 0x1350).
            int32_t vi04 = vi16(start + 8);
            __m128 vf07 = k.xform(ctx.load(start + 4));
            __m128 vf08 = k.xform(ctx.load(vi04));
            __m128 vf10 = k.xform(ctx.load(start));
            __m128 acc = fmac<AR_OPMULA>(vf08, vf07, zero, 0x7u);
            __m128 vf11 = fmac<AR_OPMSUB>(vf07, vf08, acc, 0x7u);
            __m128 vf09 = k.xform(ctx.load(vi04 + 4));
            vf10 = fmac<AR_MUL>(vf11, vf10, zero, 0x7u);
            int32_t vi05 = ctx.ilw(vi04, 3);
            const int32_t vi01 = -32768;
            int32_t vi02 = culled ? -32768 : 0;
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
            // Only Q of the last vertex stays in a register.
            const int32_t first = ctx.bulk && itop > 4 && shortTails() ? (itop - 1) & ~3 : bulk::count(ctx, itop);
            if (first != 0)
            {
                const __m128 r[13] = {zero, zero, zero, vf03, vf04, vf05, vf06, vf07, zero, zero, vf10, vf11, vf12w};
                if (!bulk::project<4>(ctx, top, static_cast<int32_t>(static_cast<uint16_t>(s.vi[14])) + 1, -1, first, r))
                {
                    ctx.bulkFailed = true;
                    return false;
                }
            }
            for (int32_t k = first; k < itop; ++k)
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

        // ---- 0x1888 - 0x21c8: guard-band clipper ------------------------------------------------------------
        //
        // Per triangle of the strip (vertex window vf03/vf04/vf05, screen-transformed; vf01/vf23/vf25 the same scaled
        // by the guard band 1022.xy, z = 1021.z + 1022.z * w): CLIPW of the three (plus a zero CLIP of vf00, the
        // FCAND/FCOR masks look at 4 entries) and then:
        //   - culled by the strip cull (int16 w of the last vertex != 0) or every vertex outside one plane: next triangle;
        //   - all inside: 0x20b0 (emitted as is);
        //   - otherwise a Sutherland-Hodgman polygon in scratch at vi14 (pairs pos, barycentric weight), one pass per
        //     plane: near (w vs 1022.w, at 0x19d8, CLIPs the new vertices), far (w vs 1021.w, 0x1ae8), then
        //     +-y (1022.y) and +-x (1021.x) at 0x1be0 / 0x1ce0 / 0x1de0 / 0x1ee0. Each pass is skipped when no vertex
        //     is outside its plane (FCAND of the last 4 CLIP entries). An empty polygon: next triangle; a non-empty
        //     one is emitted at 0x1f88 (vertices rebuilt from the weights, projected by the 0x2f48 routine).
        // Native here: everything up to a triangle that would be drawn. Such a run is put back as it was at 0x1888
        // (data stores journalled, registers saved) and handed to the engine there.
        //
        // Flag timing as the engines see it: each FMAND reads the MAC flags of the ADD/SUB that set vf07.xy four pairs
        // earlier (no stall in between on any path), every FCAND/FCOR the CLIPs issued at least 4 pairs before, and
        // every MULQ the DIV of its own iteration (8 pairs earlier).
        struct ClipJournal
        {
            uint64_t saved[16];         // qwords already journalled (first store only)
            uint16_t q[1024];
            alignas(16) float v[1024][4];
            uint32_t n = 0;
        };

        VU_INLINE uint32_t clipFlags(__m128 v, __m128 wv)
        {
            alignas(16) float a[4], b[4];
            _mm_store_ps(a, v);
            _mm_store_ps(b, wv);
            uint32_t wBits;
            std::memcpy(&wBits, &b[3], 4);
            const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
            uint32_t f = 0u;
            for (uint32_t c = 0; c < 3u; ++c)
            {
                uint32_t bits;
                std::memcpy(&bits, &a[c], 4);
                if (static_cast<int32_t>(bits) > limit)
                    f |= 1u << (2u * c);
                if (static_cast<int32_t>(bits ^ 0x80000000u) > limit)
                    f |= 2u << (2u * c);
            }
            return f;
        }

        // Returns Done (run ended at the E-bit) or Continue (state and data put back as at 0x1888: engine).
        Result runClip(Ctx &ctx)
        {
            VU1State &s = ctx.s;
            thread_local VU1State saved;
            thread_local ClipJournal jr;
            saved = s;
            jr.n = 0;
            std::memset(jr.saved, 0, sizeof(jr.saved));
            auto sq = [&](int32_t q, __m128 v)
            {
                const uint32_t i = ctx.byteAddr(q) / 16u;
                if (!(jr.saved[i >> 6] & (1ull << (i & 63u))))
                {
                    jr.saved[i >> 6] |= 1ull << (i & 63u);
                    jr.q[jr.n] = static_cast<uint16_t>(i);
                    std::memcpy(jr.v[jr.n], ctx.qf(static_cast<int32_t>(i)), 16);
                    ++jr.n;
                }
                ctx.store(q, v, 0xFu);
            };
            auto bail = [&]() -> Result
            {
                while (jr.n)
                {
                    --jr.n;
                    std::memcpy(ctx.qf(jr.q[jr.n]), jr.v[jr.n], 16);
                }
                s = saved;
                s.pc = 0x1888u;
                return Result::Continue;
            };

            const __m128 vf00 = kVf00;
            const __m128 Z = _mm_setzero_ps();
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 x0 = Z; // vf00x broadcast
            auto ADD = [&](__m128 a, __m128 b, uint32_t d, FmacFlags *f = nullptr) { return fmac<AR_ADD>(a, b, Z, d, f); };
            auto SUB = [&](__m128 a, __m128 b, uint32_t d, FmacFlags *f = nullptr) { return fmac<AR_SUB>(a, b, Z, d, f); };
            auto MUL = [&](__m128 a, __m128 b, uint32_t d) { return fmac<AR_MUL>(a, b, Z, d); };
            auto MADD = [&](__m128 a, __m128 b, __m128 acc, uint32_t d) { return fmac<AR_MADD>(a, b, acc, d); };
            auto MSUB = [&](__m128 a, __m128 b, __m128 acc, uint32_t d) { return fmac<AR_MSUB>(a, b, acc, d); };

            const __m128 vf28 = ld(s.vf[28]), vf29 = ld(s.vf[29]), vf30 = ld(s.vf[30]), vf31 = ld(s.vf[31]);
            __m128 v01 = ld(s.vf[1]), v03 = ld(s.vf[3]), v04 = ld(s.vf[4]), v05 = ld(s.vf[5]), v06 = ld(s.vf[6]);
            __m128 v07 = ld(s.vf[7]), v08 = ld(s.vf[8]), v09 = ld(s.vf[9]), v15 = ld(s.vf[15]), v16 = ld(s.vf[16]);
            __m128 v17 = ld(s.vf[17]), v18 = ld(s.vf[18]), v19 = ld(s.vf[19]), v20 = ld(s.vf[20]), v21 = ld(s.vf[21]);
            __m128 v22 = ld(s.vf[22]), v23 = ld(s.vf[23]), v24 = ld(s.vf[24]), v25 = ld(s.vf[25]), v26 = ld(s.vf[26]);
            __m128 v27 = ld(s.vf[27]), acc = ld(s.acc);
            float Q = s.q;
            uint32_t clip = 0u;
            int32_t vi01 = s.vi[1], vi02 = s.vi[2], vi03 = s.vi[3], vi04 = s.vi[4], vi05 = s.vi[5];
            int32_t vi07 = s.vi[7], vi08 = s.vi[8], vi09 = s.vi[9], vi11 = s.vi[11];
            const int32_t vi10 = s.vi[10], vi14 = s.vi[14];
            uint32_t tris = 0, edges = 0;

            auto push = [&](uint32_t f) { clip = ((clip << 6) | f) & 0xFFFFFFu; };
            auto fcand = [&](uint32_t m) { return (clip & m) != 0u ? 1 : 0; };
            auto fcor = [&](uint32_t m) { return (clip | m) == 0xFFFFFFu ? 1 : 0; };
            // mulaw.xyzw ACC, vf31, vf00w; maddax.xyw ACC, vf28, vx; madday.xyw ACC, vf29, vy; maddz.xyzw r, vf30, vz
            auto xf = [&](__m128 v)
            {
                __m128 a = MUL(vf31, one, 0xFu);
                a = blend(a, MADD(vf28, bc(v, 0), a, 0xBu), 0xBu);
                a = blend(a, MADD(vf29, bc(v, 1), a, 0xBu), 0xBu);
                acc = a;
                return MADD(vf30, bc(v, 2), a, 0xFu);
            };
            // Generic plane pass (0x1be0 and the three after it): d(v) = v.w +- k.c * v.l (madd / msub of ACC = w).
            struct Plane
            {
                uint32_t candA, corB, candC;
                bool viaK27; // k = vf27 (y planes) or vf26 (x planes)
                uint32_t lane;
                bool sub;
            };
            static const Plane kPlanes[4] = {
                {0x3cf3cfu, 0xdf7df7u, 0x208208u, true, 1u, false},
                {0x1c71c7u, 0xefbefbu, 0x104104u, true, 1u, true},
                {0x0c30c3u, 0xf7df7du, 0x082082u, false, 0u, false},
                {0x041041u, 0xfbefbeu, 0x041041u, false, 0u, true},
            };

            // 0x1888 - 0x1950: setup
            v23 = blend(v23, SUB(vf00, vf00, 0x8u), 0x8u);
            clip = 0u; // fcset 0
            v25 = blend(v25, SUB(vf00, vf00, 0x8u), 0x8u);
            vi04 = 0;
            v17 = blend(v17, SUB(vf00, vf00, 0xDu), 0xDu);
            v26 = ctx.load(1021);
            v17 = blend(v17, ADD(vf00, bc(vf00, 3), 0x2u), 0x2u);
            v03 = ctx.load(vi11);
            v19 = blend(v19, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u);
            v27 = ctx.load(1022);
            v19 = blend(v19, SUB(vf00, vf00, 0xBu), 0xBu);
            v04 = ctx.load(vi11 + 4);
            v05 = ctx.load(vi11 + 8);
            v26 = blend(v26, bc(v26, 1), 0x1u);                          // mr32.x vf26, vf26
            v24 = blend(v24, bc(v26, 1), 0x1u);                          // mr32.x vf24, vf26
            v24 = blend(v24, ctx.load(1022), 0x6u);                      // lq.yz vf24, 1022
            v27 = blend(v27, bc(v27, 1), 0x1u);                          // mr32.x vf27, vf27
            v03 = xf(v03);
            v04 = xf(v04);
            v05 = xf(v05);
            vi02 = 0xC0;
            v16 = v03;
            v18 = v04;
            acc = blend(acc, ADD(vf00, v26, 0x4u), 0x4u);
            vi09 = 0;
            v01 = blend(v01, MUL(v03, v24, 0x3u), 0x3u);
            vi07 = 0x242;
            v01 = blend(v01, MADD(v24, bc(v03, 3), acc, 0x4u), 0x4u);
            vi11 = vi16(vi11 + 8);
            v23 = blend(v23, MUL(v04, v24, 0x3u), 0x3u);
            vi05 = 1;
            v23 = blend(v23, MADD(v24, bc(v04, 3), acc, 0x4u), 0x4u);
            sq(vi14 + 3, vf00);
            v25 = blend(v25, MUL(v05, v24, 0x3u), 0x3u);
            sq(vi14 + 5, v17);
            v25 = blend(v25, MADD(v24, bc(v05, 3), acc, 0x4u), 0x4u);
            sq(vi14 + 1, v19);
            push(clipFlags(vf00, vf00));
            v15 = ctx.load(vi11 + 4);

            for (;;) // 0x1958: one triangle
            {
                ++tris;
                bool b;
                push(clipFlags(v01, v03));
                sq(vi14 + 4, v03);
                push(clipFlags(v23, v04));
                sq(vi14 + 0, v04);
                push(clipFlags(v25, v05));
                sq(vi14 + 2, v05);
                vi01 = ctx.ilw(vi11, 3);
                v01 = v23; // move (1978)
                vi08 = vi16(vi14 + 6);
                vi03 = vi14;
                v15 = xf(v15);
                b = vi01 != 0;                                       // 0x1990 ibne -> 0x2170
                v23 = ADD(v25, x0, 0xFu);                             // 0x1998 (delay slot)
                vi01 = fcand(0xFFFFFFu);
                if (b)
                    goto next;
                v16 = ADD(v03, x0, 0xFu);                             // 0x19a0
                b = vi01 == 0;
                vi01 = fcor(0x7DF7DFu);                               // 0x19a8
                if (b)
                    return bail(); // 0x20b0: all inside, drawn
                v06 = blend(v06, ADD(vf00, bc(v18, 3), 0x2u), 0x2u); // 0x19b0
                b = vi01 != 0;
                v06 = blend(v06, ADD(vf00, bc(v03, 3), 0x1u), 0x1u); // 0x19b8
                vi01 = fcand(0x820820u);
                if (b)
                    goto next;
                b = vi01 == 0;                                        // 0x19c0 -> 0x1aa8
                v20 = blend(v20, SUB(v18, bc(v16, 3), 0x8u), 0x8u);  // 0x19c8
                v17 = ctx.load(vi08 - 1);
                if (!b)
                {
                    // 0x19d0: near plane pass
                    push(clipFlags(vf00, vf00));
                    vi04 = vi08;
                    do
                    {
                        ++edges;
                        FmacFlags f{};
                        v07 = blend(v07, SUB(v06, bc(v27, 3), 0x3u, &f), 0x3u); // 0x19d8
                        v08 = ctx.load(vi03 + 2);
                        v06 = blend(v06, ADD(vf00, bc(v06, 1), 0x1u), 0x1u);
                        v19 = ctx.load(vi03 + 1);
                        v09 = blend(v09, MUL(v18, v24, 0x3u), 0x3u);
                        vi03 = vi16(vi03 + 2);
                        acc = blend(acc, ADD(vf00, v26, 0x4u), 0x4u);
                        Q = vdiv(1.0f, lane(v20, 3));
                        v06 = blend(v06, ADD(vf00, bc(v08, 3), 0x2u), 0x2u); // 0x19f8
                        vi01 = static_cast<int32_t>(f.mac & static_cast<uint16_t>(vi02));
                        v09 = blend(v09, MADD(v24, bc(v18, 3), acc, 0x4u), 0x4u); // 0x1a00
                        const bool bothOut = vi01 == vi02;
                        acc = MUL(v16, bc(v07, 1), 0xFu); // 0x1a08
                        v16 = v18;
                        if (!bothOut)
                        {
                            v22 = MSUB(v18, bc(v07, 0), acc, 0xFu); // 0x1a10
                            const bool bothIn = vi01 == 0;
                            acc = MUL(v17, bc(v07, 1), 0xFu); // 0x1a18
                            bool emitCur = true;
                            if (!bothIn)
                            {
                                const __m128 q = _mm_set1_ps(Q);
                                v21 = MSUB(v19, bc(v07, 0), acc, 0xFu);
                                v22 = blend(v22, MUL(v22, q, 0xBu), 0xBu);
                                v20 = blend(v20, SUB(vf00, bc(v27, 3), 0x4u), 0x4u);
                                v21 = MUL(v21, q, 0xFu);
                                vi02 = 0x40;
                                v20 = blend(v20, MUL(v22, v24, 0x3u), 0x3u);
                                sq(vi08, v22);
                                vi08 = vi16(vi08 + 1);
                                sq(vi08, v21);
                                vi08 = vi16(vi08 + 1);
                                emitCur = vi01 != vi02; // 0x1a68
                                push(clipFlags(v20, v22));
                                vi02 = 0xC0;
                            }
                            if (emitCur)
                            {
                                sq(vi08, v18); // 0x1a78
                                vi08 = vi16(vi08 + 1);
                                push(clipFlags(v09, v18));
                                sq(vi08, v19);
                                vi08 = vi16(vi08 + 1);
                            }
                        }
                        v18 = ADD(v08, x0, 0xFu); // 0x1a88
                        b = vi03 != vi04;
                        v20 = blend(v20, SUB(v08, bc(v16, 3), 0x8u), 0x8u); // 0x1a90
                        v17 = v19;
                    } while (b);
                    b = vi08 == vi04; // 0x1a98
                    v16 = ctx.load(vi08 - 2);
                    if (b)
                        goto next;
                }
                // 0x1aa8
                vi01 = fcand(0x7DF7DFu);
                b = vi01 == 0;
                v06 = blend(v06, SUB(vf00, bc(v18, 3), 0x2u), 0x2u); // 0x1ab8
                vi01 = fcor(0xBEFBEFu);
                if (b)
                    goto done;
                v06 = blend(v06, SUB(vf00, bc(v16, 3), 0x1u), 0x1u); // 0x1ac0
                b = vi01 != 0;
                vi01 = fcand(0x410410u);
                if (b)
                    goto next;
                b = vi01 == 0; // 0x1ad0 -> 0x1ba0
                v17 = ctx.load(vi08 - 1);
                if (!b)
                {
                    // 0x1ae0: far plane pass
                    v20 = blend(v20, SUB(v06, bc(v06, 0), 0x2u), 0x2u);
                    vi04 = vi08;
                    do
                    {
                        ++edges;
                        FmacFlags f{};
                        v07 = blend(v07, ADD(v06, bc(v26, 3), 0x3u, &f), 0x3u); // 0x1ae8
                        v08 = ctx.load(vi03 + 2);
                        v22 = ADD(v16, x0, 0xFu);
                        v19 = ctx.load(vi03 + 1);
                        v16 = ADD(v18, x0, 0xFu);
                        vi03 = vi16(vi03 + 2);
                        v06 = blend(v06, ADD(vf00, bc(v06, 1), 0x1u), 0x1u); // 0x1b00
                        Q = vdiv(1.0f, lane(v20, 1));
                        v06 = blend(v06, SUB(vf00, bc(v08, 3), 0x2u), 0x2u); // 0x1b08
                        vi01 = static_cast<int32_t>(f.mac & static_cast<uint16_t>(vi02));
                        acc = MUL(v22, bc(v07, 1), 0xFu); // 0x1b10
                        const bool bothOut = vi01 == vi02;
                        {
                            const __m128 old = v22; // 0x1b18
                            v22 = MSUB(v16, bc(v07, 0), acc, 0xFu);
                            sq(vi08, old);
                        }
                        if (!bothOut)
                        {
                            acc = MUL(v17, bc(v07, 1), 0xFu); // 0x1b20
                            sq(vi08 + 1, v17);
                            v21 = MSUB(v19, bc(v07, 0), acc, 0xFu); // 0x1b28
                            const bool bothIn = vi01 == 0;
                            vi08 = vi16(vi08 + 2);
                            if (!bothIn)
                            {
                                const __m128 q = _mm_set1_ps(Q);
                                v22 = MUL(v22, q, 0xFu);
                                vi02 = 0x40;
                                v21 = MUL(v21, q, 0xFu);
                                const bool curOut = vi01 == vi02;
                                vi02 = 0xC0;
                                if (!curOut)
                                    vi08 = vi16(vi08 - 2);
                                sq(vi08, v22);
                                vi08 = vi16(vi08 + 1);
                                sq(vi08, v21);
                                vi08 = vi16(vi08 + 1);
                            }
                        }
                        v18 = ADD(v08, x0, 0xFu); // 0x1b78
                        b = vi03 != vi04;
                        v20 = blend(v20, SUB(v06, bc(v06, 0), 0x2u), 0x2u); // 0x1b80
                        v17 = v19;
                    } while (b);
                    v16 = ctx.load(vi08 - 2); // 0x1b88
                    if (vi08 == vi04)
                        goto next;
                }
                // 0x1ba0, 0x1ca0, 0x1da0, 0x1ea0: y and x planes
                for (uint32_t pi = 0; pi < 4u; ++pi)
                {
                    const Plane &P = kPlanes[pi];
                    const __m128 K = P.viaK27 ? v27 : v26;
                    const uint32_t l = P.lane;
                    auto plane = [&](__m128 a, __m128 v, uint32_t d)
                    { return P.sub ? MSUB(K, bc(v, l), a, d) : MADD(K, bc(v, l), a, d); };
                    acc = blend(acc, ADD(vf00, bc(v18, 3), 0x2u), 0x2u);
                    vi01 = fcand(P.candA);
                    v06 = blend(v06, plane(acc, v18, 0x2u), 0x2u);
                    b = vi01 == 0;
                    acc = blend(acc, ADD(vf00, bc(v16, 3), 0x1u), 0x1u);
                    vi01 = fcor(P.corB);
                    if (b)
                        goto done;
                    v06 = blend(v06, plane(acc, v16, 0x1u), 0x1u);
                    b = vi01 != 0;
                    vi01 = fcand(P.candC);
                    if (b)
                        goto next;
                    b = vi01 == 0;
                    v17 = ctx.load(vi08 - 1);
                    if (b)
                    {
                        if (pi == 3u)
                            goto done;
                        continue;
                    }
                    v20 = blend(v20, SUB(v06, bc(v06, 0), 0x2u), 0x2u);
                    vi04 = vi08;
                    do
                    {
                        ++edges;
                        FmacFlags f{};
                        v07 = blend(v07, ADD(v06, vf00, 0x3u, &f), 0x3u); // add.xy vf07, vf06, vf00
                        v08 = ctx.load(vi03 + 2);
                        v22 = ADD(v16, x0, 0xFu);
                        v19 = ctx.load(vi03 + 1);
                        v16 = ADD(v18, x0, 0xFu);
                        vi03 = vi16(vi03 + 2);
                        v06 = blend(v06, ADD(vf00, bc(v06, 1), 0x1u), 0x1u);
                        Q = vdiv(1.0f, lane(v20, 1));
                        acc = blend(acc, ADD(vf00, bc(v08, 3), 0x2u), 0x2u);
                        vi01 = static_cast<int32_t>(f.mac & static_cast<uint16_t>(vi02));
                        v06 = blend(v06, plane(acc, v08, 0x2u), 0x2u);
                        sq(vi08, v22);
                        acc = MUL(v22, bc(v07, 1), 0xFu);
                        const bool bothOut = vi01 == vi02;
                        v22 = MSUB(v16, bc(v07, 0), acc, 0xFu);
                        sq(vi08 + 1, v17);
                        if (!bothOut)
                        {
                            acc = MUL(v17, bc(v07, 1), 0xFu);
                            const bool bothIn = vi01 == 0;
                            v21 = MSUB(v19, bc(v07, 0), acc, 0xFu);
                            vi08 = vi16(vi08 + 2);
                            if (!bothIn)
                            {
                                const __m128 q = _mm_set1_ps(Q);
                                v22 = MUL(v22, q, 0xFu);
                                vi02 = 0x40;
                                v21 = MUL(v21, q, 0xFu);
                                const bool curOut = vi01 == vi02;
                                vi02 = 0xC0;
                                if (!curOut)
                                    vi08 = vi16(vi08 - 2);
                                sq(vi08, v22);
                                vi08 = vi16(vi08 + 1);
                                sq(vi08, v21);
                                vi08 = vi16(vi08 + 1);
                            }
                        }
                        v18 = ADD(v08, x0, 0xFu);
                        b = vi03 != vi04;
                        v20 = blend(v20, SUB(v06, bc(v06, 0), 0x2u), 0x2u);
                        v17 = v19;
                    } while (b);
                    if (pi == 3u)
                        goto done; // 0x1f80 falls into 0x1f88
                    v16 = ctx.load(vi08 - 2);
                    if (vi08 == vi04)
                        goto next;
                }
            done:
                // 0x1f88: loi 2047; addi.w vf01, vf00; ibeq vi08, vi04 -> 0x2170 (empty polygon)
                s.i = 2047.0f;
                v01 = blend(v01, ADD(vf00, _mm_set1_ps(2047.0f), 0x8u), 0x8u);
                if (vi08 != vi04)
                    return bail(); // a polygon to draw
            next:
                // 0x2170
                v25 = blend(v25, MUL(v24, bc(v15, 3), 0x4u), 0x4u);
                vi05 = 1;
                v03 = ADD(v04, x0, 0xFu);
                vi01 = vi16(vi07 - 0x29A);
                v04 = ADD(v05, x0, 0xFu);
                vi11 = vi16(vi11 + 4);
                v25 = blend(v25, MUL(v15, v24, 0x3u), 0x3u);
                if (vi01 >= 0)
                    return bail(); // output buffer full (never without drawn triangles)
                v05 = ADD(v15, x0, 0xFu);
                v15 = ctx.load(vi11 + 4);
                v25 = blend(v25, ADD(v25, v26, 0x4u), 0x4u);
                b = vi11 != vi10;
                push(clipFlags(vf00, vf00)); // 0x21a0
                v18 = v04;
                if (!b)
                    break;
            }
            // 0x21a8 - 0x21c8, then the E-bit pair at 0x2f28
            vi05 = vi16(vi09 - 3);
            v01 = blend(v01, ctx.load(1018), 0xEu);
            if (vi05 >= 0)
                return bail();
            static const bool bailTest = stageDisabled("clipbail"); // test of the hand-back path
            if (bailTest)
                return bail();
            vi01 = 0x242;

            st(s.vf[1], v01); st(s.vf[3], v03); st(s.vf[4], v04); st(s.vf[5], v05); st(s.vf[6], v06);
            st(s.vf[7], v07); st(s.vf[8], v08); st(s.vf[9], v09); st(s.vf[15], v15); st(s.vf[16], v16);
            st(s.vf[17], v17); st(s.vf[18], v18); st(s.vf[19], v19); st(s.vf[20], v20); st(s.vf[21], v21);
            st(s.vf[22], v22); st(s.vf[23], v23); st(s.vf[24], v24); st(s.vf[25], v25); st(s.vf[26], v26);
            st(s.vf[27], v27); st(s.acc, acc);
            s.q = Q;
            s.clip = clip;
            s.vi[1] = vi01; s.vi[2] = vi02; s.vi[3] = vi03; s.vi[4] = vi04; s.vi[5] = vi05;
            s.vi[7] = vi07; s.vi[8] = vi08; s.vi[9] = vi09; s.vi[11] = vi11;
            s.vi[15] = 0x28;
            s.pc = 0x2F38u;
            ctx.cycles += 30u + 40u * tris + 30u * edges;
            return Result::Done;
        }

        // 0xfc0 - end of the run: cull dispatch, strip cull, path by vi15 (1023.y).
        Result runTail(Ctx &ctx, int32_t top, int32_t itop)
        {
            VU1State &s = ctx.s;
            static const bool cullOff = stageDisabled("cull");
            static const bool projOff = stageDisabled("proj");
            static const bool clipOff = stageDisabled("clip");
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
            const bool allCulled = stripCull(ctx, top, s.vi[10]) != 0;
            if (ctx.bulkFailed)
                return Result::Rollback;
            // 0x1428: everything culled -> vi15 = 0x5e5 (0x2f28, the end). But the jr vi15 at 0x1430 comes right behind that
            // write and still reads the old value: the packet goes out all the same, with every vertex marked not to draw.
            s.vi[15] = allCulled ? 0x5E5 : vi15;
            s.vi[11] = top;
            const uint32_t next = (static_cast<uint32_t>(static_cast<uint16_t>(vi15)) * 8u) & 0x3FFFu;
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
            if (next == 0x1888u && !clipOff)
                return runClip(ctx);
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
        const bool init = entryPc == 0u;
        if (skinOff || (!init && (entryPc != 0x2f38u || s.vi[15] != 0x28)))
            return Result::Decline;

        // 0x140
        const int32_t top = static_cast<int32_t>(s.top & 0x3FFu);
        const int32_t itop = static_cast<int32_t>(s.itop & 0x3FFu);
        if (itop == 0 || top + 4 * itop + 4 > 1024)
            return Result::Decline; // loop would not stop / buffer wraps the data memory: engine
        if (init)
            runSkinInit(ctx);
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

        if (ctx.bulk && !bulk::skin(ctx, top, itop))
        {
            ctx.bulkFailed = true;
            return Result::Rollback;
        }
        for (int32_t k = ctx.bulk ? itop : 0; k < itop; ++k)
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
        if (ctx.bulkFailed)
            return Result::Rollback;
        if (r != Result::Continue || s.pc != 0xFC0u)
            return r;
        return runTail(ctx, top, itop);
    }
}
}
