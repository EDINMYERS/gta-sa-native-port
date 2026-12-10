// VU1 HLE: RenderWare PS2 world pipeline "worldA" (see ps2_vu1_hle.cpp for how it is identified).
//
// Layout of the microprogram (pcs in bytes):
//   0x0000  MSCAL init: matrix vf28-31, constants, the path table entry for the batch flags -> 1023.y, E-bit.
//   0x2468  MSCNT entry: jr vi15 (vi15 = 0x28, set by the E-bit pair at 0x2458) -> 0x140.
//   0x0140  per batch: vertex decompression (pos/uv/colour, 3 qwords per vertex, in place), 4x unrolled.
//   0x0330  dispatch on 1023.w (cull on/off) and 1023.x & 4 (strip/list) -> jr vi15 / 0x5f0 / 0x388.
//   then the cull, clip (0xe68) or no-clip (0x9e0) paths, projection + XGKICK at 0x2478.
//
// Implemented natively: 0x2468 -> decompression -> dispatch; the run is handed to the engine at the dispatch
// target with empty pipelines and everything live there exact (Result::Continue).
// Only registers that are live at the hand-off pc are guaranteed (ps2x_vu1_dis <code> hash 0x2648 <pc>);
// scratch registers of the loop are left as they are.

#include "ps2_vu1_hle_impl.h"

namespace ps2vu
{
namespace hle
{
    namespace
    {
        constexpr uint32_t kCodeEnd = 0x2648u;

        VU_INLINE __m128 vfReg(const Ctx &ctx, uint32_t r) { return _mm_loadu_ps(ctx.s.vf[r]); }

        // 0x140 - 0x328: decompress `count` vertices at qword `base` in place.
        //   pos.xyz  = itof0(pos) * I (1/128)                 (sq.xyz)
        //   uv.xy    = itof0(uv) * vf05.x (= 0 + I = 1/4096)  (sq.xy)
        //   col.xyzw = min(ACC + itof0(col) * vf01, vf04)    ACC = vf03 * vf00.w, vf03 = (975.xyz * 1020.x, 0),
        //                                                     vf01 = 1019, vf04 = max(vf00, 255)
        void decompress(Ctx &ctx, int32_t base, int32_t count, __m128 vf01, __m128 vf03, __m128 vf04, __m128 vf05x)
        {
            const __m128 iPos = _mm_set1_ps(1.0f / 128.0f);
            const __m128 zero = _mm_setzero_ps();
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 accColor = fmac<AR_MUL>(vf03, one, zero, 0xFu);
            for (int32_t k = 0; k < count; ++k)
            {
                const int32_t q = base + 3 * k;
                const __m128 pos = fmac<AR_MUL>(itof(ctx.load(q), 0), iPos, zero, 0x7u);
                const __m128 uv = fmac<AR_MUL>(itof(ctx.load(q + 1), 0), vf05x, zero, 0x3u);
                const __m128 col = fmac<AR_MADD>(itof(ctx.load(q + 2), 0), vf01, accColor, 0xFu);
                ctx.store(q, pos, 0x7u);
                ctx.store(q + 1, uv, 0x3u);
                ctx.store(q + 2, vmin(col, vf04), 0xFu);
            }
        }
    }

    Result runWorldA(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)mscal;
        VU1State &s = ctx.s;
        if (entryPc != 0x2468u || s.vi[15] != 0x28)
            return Result::Decline; // init (pc 0) and anything else: engine

        // 0x140: xtop vi01, xitop vi09, vi10 = vi01 + 3 * vi09, vi15 = 1023.y
        const int32_t top = static_cast<int32_t>(s.top & 0x3FFu);
        const int32_t itop = static_cast<int32_t>(s.itop & 0x3FFu);
        if (itop == 0)
            return Result::Decline; // the unrolled loop would not stop
        const int32_t vi10 = vi16(top + 3 * itop);

        const __m128 vf00 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        // lq.xyz vf03, 975; lq.x vf04, 1020; sub.w vf03 = vf00 - vf00; mulx.xyz vf03 *= vf04.x
        __m128 vf03 = blend(vfReg(ctx, 3), ctx.load(975), 0x7u);
        vf03 = blend(vf03, fmac<AR_SUB>(vf00, vf00, _mm_setzero_ps(), 0x8u), 0x8u);
        const __m128 vf04x = bc(ctx.load(1020), 0);
        vf03 = blend(vf03, fmac<AR_MUL>(vf03, vf04x, _mm_setzero_ps(), 0x7u), 0x7u);
        const __m128 vf04 = vmax(vf00, _mm_set1_ps(255.0f)); // maxi.xyzw vf04, vf00 (I = 255)
        const __m128 vf01 = ctx.load(1019);
        const __m128 vf05x = bc(fmac<AR_ADD>(vf00, _mm_set1_ps(1.0f / 4096.0f), _mm_setzero_ps(), 0x1u), 0);

        decompress(ctx, top, itop, vf01, vf03, vf04, vf05x);

        // Registers live at the hand-off (vf01.xw; vi09-vi15), plus the loop constants for good measure.
        st(s.vf[1], vf01);
        st(s.vf[3], vf03);
        wr(s.vf[4], vf04, 0xFu);
        wr(s.vf[5], vf05x, 0x1u);
        s.i = 1.0f / 128.0f;
        s.vi[1] = top;
        s.vi[9] = itop;
        s.vi[10] = vi10;
        s.vi[15] = ctx.ilw(1023, 1);
        ctx.cycles += 40u + 4u * static_cast<uint32_t>(itop);

        // 0x330: vi03 = 1023.w, vi02 = 1023.x, vi04 = 4 & vi02; xtop vi11 (both paths)
        const int32_t cull = ctx.ilw(1023, 3);
        const int32_t flags = ctx.ilw(1023, 0);
        s.vi[2] = flags;
        s.vi[3] = cull;
        s.vi[4] = 4 & flags;
        s.vi[11] = top;
        uint32_t next;
        if (cull == 0)
            next = (static_cast<uint32_t>(static_cast<uint16_t>(s.vi[15])) * 8u) & 0x3FFFu; // jr vi15
        else
            next = s.vi[4] == 0 ? 0x5F0u : 0x388u;
        if (next >= kCodeEnd)
            return Result::Rollback;
        s.pc = next;
        ctx.cycles += 8u;
        return Result::Continue;
    }
}
}
