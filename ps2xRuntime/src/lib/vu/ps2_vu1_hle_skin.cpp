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
        s.pc = 0x350u;
        ctx.cycles += 30u + 24u * static_cast<uint32_t>(itop);
        return Result::Continue;
    }
}
}
