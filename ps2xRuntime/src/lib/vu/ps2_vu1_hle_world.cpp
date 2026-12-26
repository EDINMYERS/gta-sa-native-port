// VU1 HLE: RenderWare PS2 world pipeline "worldA" (see ps2_vu1_hle.cpp for how it is identified).
//
// Layout of the microprogram (pcs in bytes):
//   0x0000  MSCAL init: matrix vf28-31, constants, the path table entry for the batch flags -> 1023.y, E-bit.
//   0x2468  MSCNT entry: jr vi15 (vi15 = 0x28, set by the E-bit pair at 0x2458) -> 0x140.
//   0x0140  per batch: vertex decompression (pos/uv/colour, 3 qwords per vertex, in place), 4x unrolled.
//   0x0330  dispatch on 1023.w (cull on/off) and 1023.x & 4 (strip/list) -> jr vi15 / 0x5f0 / 0x388.
//   then the cull, clip (0xe68) or no-clip (0x9e0) paths, projection + XGKICK at 0x2478.
//
// Runs that go to the clipper or the no-clip path are done whole by runWorldWhole (ps2_vu1_hle_building.cpp: the code from 0x5f0 on
// is buildingDN's); what follows is for the others.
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
        constexpr bool kStripCullNative = true;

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

        // 0x5f0 - 0x7b8: back-face cull of a triangle strip. Each triangle's facing is the sign of
        // dot(cross(...), v) on the vertices transformed by the matrix columns built from vf28-31; the sign is read
        // with FMAND (MAC z sign, 0x20) of the MADDY.z into vf00, which the engine shows to the FMAND 2 pairs
        // into the next half-iteration (the only FMAC in between, OPMULA, is not committed yet: the stall before
        // it is register-only, so the timing is the same every time). Culled triangles get 0x8000 or-ed into
        // the 16-bit w of their last vertex (ISW.w). Returns false when every triangle was culled (vi02 != 0).
        struct StripCull
        {
            __m128 c0, c1, c2, accBase; // matrix columns (vf01, vf03, vf04 xyz) and ACC = vf05 * 1
            __m128 vf06;

            VU_INLINE __m128 xform(__m128 v) const
            {
                __m128 a = fmac<AR_MADD>(c0, bc(v, 0), accBase, 0x7u);
                a = fmac<AR_MADD>(c1, bc(v, 1), a, 0x7u);
                return fmac<AR_MADD>(c2, bc(v, 2), a, 0x7u);
            }
            // addax.z ACC, d, dx; maddy.z vf00, vf06, dy -> MAC & 0x20
            VU_INLINE int32_t dotSign(__m128 d) const
            {
                const __m128 acc = fmac<AR_ADD>(d, bc(d, 0), _mm_setzero_ps(), 0x4u);
                FmacFlags f{};
                (void)fmac<AR_MADD>(vf06, bc(d, 1), acc, 0x4u, &f);
                return static_cast<int32_t>(f.mac & 0x20u);
            }
        };

        // Runs the cull with the vertices at qword `top` .. top + 3 * count; returns vi02 (non-zero: all culled).
        int32_t stripCull(Ctx &ctx, int32_t top, int32_t vi10)
        {
            VU1State &s = ctx.s;
            const __m128 vf00 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
            const __m128 zero = _mm_setzero_ps();
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 vf28 = _mm_loadu_ps(s.vf[28]), vf29 = _mm_loadu_ps(s.vf[29]);
            const __m128 vf30 = _mm_loadu_ps(s.vf[30]), vf31 = _mm_loadu_ps(s.vf[31]);
            auto addW = [&](__m128 v) { return fmac<AR_ADD>(vf00, bc(v, 3), zero, 0x4u); }; // addw.z d, vf00, vw
            StripCull k;
            // vf01: z = vf28.w, xy = max(vf28, vf28); vf03/vf04: xy = vf29/vf30.xy (move), z = .w
            k.c0 = blend(blend(_mm_loadu_ps(s.vf[1]), addW(vf28), 0x4u), vmax(vf28, vf28), 0x3u);
            k.c1 = blend(blend(_mm_loadu_ps(s.vf[3]), vf29, 0x3u), addW(vf29), 0x4u);
            k.c2 = blend(blend(_mm_loadu_ps(s.vf[4]), vf30, 0x3u), addW(vf30), 0x4u);
            // vf05: xy = vf31.xy + vf00.w, z = vf31.w
            __m128 vf05 = blend(_mm_loadu_ps(s.vf[5]), fmac<AR_ADD>(vf31, bc(vf00, 3), zero, 0x3u), 0x3u);
            vf05 = blend(vf05, addW(vf31), 0x4u);
            k.accBase = fmac<AR_MUL>(vf05, one, zero, 0x7u); // mulaw.xyz ACC, vf05, vf00w
            k.vf06 = _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f);    // addw.z vf06, vf00, vf00w (only z is read)

            // Prologue.
            int32_t vi04 = vi16(top + 6);
            __m128 vf07 = k.xform(ctx.load(top + 3));
            __m128 vf08 = k.xform(ctx.load(vi04));
            __m128 vf10 = k.xform(ctx.load(top));
            __m128 acc = fmac<AR_OPMULA>(vf08, vf07, zero, 0x7u);
            __m128 vf11 = fmac<AR_OPMSUB>(vf07, vf08, acc, 0x7u);
            __m128 vf09 = k.xform(ctx.load(vi04 + 3));
            vf10 = fmac<AR_MUL>(vf11, vf10, zero, 0x7u);
            int32_t vi05 = ctx.ilw(vi04, 3);
            const int32_t vi01 = -32768;
            int32_t vi02 = -32768;
            int32_t vi06 = 0, vi07 = 0;
            int32_t macSign = k.dotSign(vf10);
            __m128 vf12;
            uint32_t tris = 0;
            for (;;)
            {
                // 0x6d8
                vf10 = vmax(vf08, vf08);
                vf11 = vf09;
                acc = fmac<AR_OPMULA>(vf10, vf11, zero, 0x7u);
                vf12 = ctx.load(vi04 + 6);
                vi07 = vi16(vi04 + 3);
                vf08 = fmac<AR_OPMSUB>(vf11, vf10, acc, 0x7u);
                vi06 = macSign;
                vf12 = k.xform(vf12);
                vi06 = vi16(vi06 + 0x7FE0) & vi01;
                vf07 = fmac<AR_MUL>(vf08, vf07, zero, 0x7u);
                vi05 |= vi06;
                ctx.isw(vi04, vi05, 0x8u);
                vi02 &= vi06;
                macSign = k.dotSign(vf07);
                vi06 = ctx.ilw(vi04 + 3, 3);
                ++tris;
                if (vi07 == vi10)
                    break;
                // 0x738
                vf07 = vmax(vf11, vf11);
                vf08 = vf12;
                acc = fmac<AR_OPMULA>(vf08, vf07, zero, 0x7u);
                vf09 = ctx.load(vi07 + 6);
                vi04 = vi16(vi07 + 3);
                vf11 = fmac<AR_OPMSUB>(vf07, vf08, acc, 0x7u);
                vi05 = macSign;
                vf09 = k.xform(vf09);
                vf10 = fmac<AR_MUL>(vf11, vf10, zero, 0x7u);
                vi05 = vi16(vi05 + 0x7FE0) & vi01;
                vi06 |= vi05;
                ctx.isw(vi07, vi06, 0x8u);
                vi02 &= vi05;
                macSign = k.dotSign(vf10);
                vi05 = ctx.ilw(vi07 + 3, 3);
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
            ctx.cycles += 40u + 15u * tris;
            return vi02;
        }
    }

    Result runWorldWhole(Ctx &ctx, uint32_t entryPc); // ps2_vu1_hle_building.cpp

    Result runWorldA(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)mscal;
        const Result whole = runWorldWhole(ctx, entryPc);
        if (whole != Result::Decline)
            return whole;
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
        // The loop does 4 vertices a round and keeps the position of the 4th in vf22 (0x288). A round that ends at its 2nd or 3rd
        // vertex has read the 4th already, from behind the strip. One path of the projection leaves vf22 as it is until the end.
        if (itop >= 2)
        {
            const int32_t k = ((itop - 2) >> 2) * 4 + 3;
            const __m128 raw = ctx.load(top + 3 * k);
            const __m128 pos = k < itop ? raw : fmac<AR_MUL>(itof(raw, 0), _mm_set1_ps(1.0f / 128.0f), _mm_setzero_ps(), 0x7u);
            wr(s.vf[22], pos, 0x7u);
        }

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
        else if (kStripCullNative && s.vi[4] == 0 && itop >= 3)
        {
            // Strip cull, then 0x798: all culled -> vi15 = 0x48b (0x2458, end); jr vi15 (xtop vi11 in the slot). The jr comes
            // right behind the write of vi15 and still reads the old value, so the packet goes out in either case.
            next = (static_cast<uint32_t>(static_cast<uint16_t>(s.vi[15])) * 8u) & 0x3FFFu;
            if (stripCull(ctx, top, vi10) != 0)
                s.vi[15] = 0x48B;
        }
        else
            next = s.vi[4] == 0 ? 0x5F0u : 0x388u;
        if (next >= kCodeEnd)
            return Result::Rollback;
        static const bool s_hleDebug = std::getenv("PS2X_HLE_DEBUG") != nullptr; // once: getenv locks
        if (s_hleDebug)
            std::fprintf(stderr, "worldA top %d itop %d flags %x cull %d vi02 %d vi15 %x next %x\n", top, itop, flags, cull, s.vi[2], s.vi[15], next);
        s.pc = next;
        ctx.cycles += 8u;
        return Result::Continue;
    }
}
}
