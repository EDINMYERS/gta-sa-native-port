// VU1 HLE: RenderWare PS2 day/night building pipeline "buildingDN" (see ps2_vu1_hle.cpp for how it is identified).
//
// GTA SA loads several variants that share [0, 0x27c8) (they differ in the clipper's output routine after it).
// Layout (pcs in bytes):
//   0x0000  MSCAL init: matrix vf28-31 (1008-1011, xy shifted by half a pixel and scaled by 1015), vf02 (1016 + 1017),
//           path selection by 1023.x -> vi15 (stored to 1023.y), output buffers vi12-14; falls into 0x140.
//   0x25e8  MSCNT entry: jr vi15 (vi15 = 0x28, set by the E-bit pair at 0x25d8) -> 0x140.
//   0x0140  per batch: decompression in place, 3 qwords per vertex, software pipelined 3 deep:
//             pos.xyz = itof0(pos) / 128; uv.xy = itof0(uv) / 4096;
//             colour: the qword holds two 8-bit colours per component (lo = day, hi = night, c = hi * 256 + lo),
//             c = min(975.xyz * 1020.x + (lo + (hi - lo) * 974.xxxy) * 1019, 255) with the microcode's
//             ACC sequence (lo + 0, - lo * t, + hi * t).
//   0x04b0  1023.w (cull) and 1023.x & 4 (list) -> jr vi15 / strip cull 0x770 / list cull 0x508.
//   0x0770  back-face cull of the strip (the worldA / skin algorithm with stride 3), all culled -> 0x25d8.
//   0x0b60  projection when nothing needs clipping (path 0x16c): GIF tag + STQ / RGBA / XYZF per vertex, XGKICK.
//   0x0fe8 / 0x1970 / 0x1b48 / 0x2438 / 0x0940: clip and other paths (engine).
//
// Implemented natively: whole runs (MSCAL at 0 or MSCNT at 0x25e8) whose path is 0xb60, with the strip cull when it
// is on. Everything else is declined before anything runs (the path is known at entry from 1023).
// The loops are transcribed pair by pair, software pipeline included: the registers they leave (lookahead
// vertices past the batch, Q of the last DIV) are live after the run (another path reads them before writing).

#include "ps2_vu1_hle_bulk.h"

#include <bit>
#include <cstdlib>
#include <cstdio>
#include <cstring>

namespace ps2vu
{
namespace hle
{
    namespace
    {
        using V = __m128;

        struct Regs
        {
            V r[32];
            V acc;
            float q, i;
            int32_t vi[16];
        };

        struct Run
        {
            Ctx &ctx;
            Regs &g;
            const V Z = _mm_setzero_ps();
            const V one = _mm_set1_ps(1.0f);

            V &r(uint32_t n) { return g.r[n]; }
            VU_INLINE void set(uint32_t d, V v, uint32_t m) { g.r[d] = blend(g.r[d], v, m); }
            VU_INLINE void setAcc(V v, uint32_t m) { g.acc = blend(g.acc, v, m); }
            VU_INLINE V ldq(int32_t q) { return ctx.load(q); }
            VU_INLINE V ADD(V a, V b, uint32_t m) { return fmac<AR_ADD>(a, b, Z, m); }
            VU_INLINE V SUB(V a, V b, uint32_t m) { return fmac<AR_SUB>(a, b, Z, m); }
            VU_INLINE V MUL(V a, V b, uint32_t m) { return fmac<AR_MUL>(a, b, Z, m); }
            VU_INLINE V MADD(V a, V b, V acc, uint32_t m) { return fmac<AR_MADD>(a, b, acc, m); }
            VU_INLINE V MSUB(V a, V b, V acc, uint32_t m) { return fmac<AR_MSUB>(a, b, acc, m); }
            int32_t &vi(uint32_t n) { return g.vi[n]; }
        };

        // Constants of the MSCAL init (the RW pipelines share its code and differ in these).
        struct InitConsts
        {
            int32_t vi12, vi14Clip, vi14NoClip; // output buffers (vi13 below)
            int32_t vi13Clip, vi13NoClip;
            int32_t path[6]; // vi15: flags & 2: [0] (&4, !&8) [1] (&4, &8) [2] (!&4, !&8) [3] (!&4, &8); else [4] !&1, [5] &1
        };
        constexpr InitConsts kBuildingInit = {0x1E6, 0x1E6, 0x1E6, 0x289, 0x2DA, {0x487, 0x369, 0x32E, 0x1FD, 0x128, 0x16C}};

        // 0x0000 - 0x0138 (MSCAL init). Sets vi15 (also stored to 1023.y).
        void runInit(Run &x, const InitConsts &k = kBuildingInit)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            float &I = x.g.i;
            x.set(28, x.SUB(x.r(28), x.r(28), 0x4u), 0x4u);
            I = 0.5f;
            x.set(29, x.SUB(x.r(29), x.r(29), 0x4u), 0x4u);
            x.set(28, x.ldq(1008), 0xBu);
            x.set(30, x.SUB(x.r(30), x.r(30), 0x4u), 0x4u);
            x.set(29, x.ldq(1009), 0xBu);
            x.set(31, x.ADD(vf00, bc(vf00, 3), 0x4u), 0x4u);
            x.set(30, x.ldq(1010), 0xBu);
            x.set(2, x.SUB(x.r(2), x.r(2), 0x8u), 0x8u);
            x.set(31, x.ldq(1011), 0xBu);
            const V iv = _mm_set1_ps(I);
            x.set(21, x.MUL(x.r(28), iv, 0x8u), 0x8u);
            const int32_t vi02 = ctx.ilw(1023, 0);
            x.set(22, x.MUL(x.r(29), iv, 0x8u), 0x8u);
            x.set(2, x.ldq(1016), 0x7u);
            x.set(23, x.MUL(x.r(30), iv, 0x8u), 0x8u);
            x.set(25, x.MUL(x.r(31), iv, 0x8u), 0x8u);
            x.set(5, x.ldq(1015), 0x7u);
            const int32_t vi03 = vi02 & 2;
            x.set(28, x.SUB(x.r(28), bc(x.r(21), 3), 0x3u), 0x3u);
            x.set(29, x.SUB(x.r(29), bc(x.r(22), 3), 0x3u), 0x3u);
            x.set(3, x.ldq(1017), 0x3u);
            x.set(30, x.SUB(x.r(30), bc(x.r(23), 3), 0x3u), 0x3u);
            x.set(31, x.SUB(x.r(31), bc(x.r(25), 3), 0x3u), 0x3u);
            x.vi(2) = vi02;
            x.vi(3) = vi03;
            x.vi(5) = 4;
            // 0x68 / 0xf0: both paths scale the matrix and add vf03 to vf02 the same way
            x.set(28, x.MUL(x.r(28), x.r(5), 0x3u), 0x3u);
            x.set(29, x.MUL(x.r(29), x.r(5), 0x3u), 0x3u);
            x.set(30, x.MUL(x.r(30), x.r(5), 0x3u), 0x3u);
            x.set(31, x.MUL(x.r(31), x.r(5), 0x7u), 0x7u);
            x.set(2, x.ADD(x.r(2), x.r(3), 0x3u), 0x3u);
            x.vi(12) = k.vi12;
            int32_t vi15;
            if (vi03 != 0)
            {
                const int32_t vi05 = vi02 & 4;
                const int32_t vi06 = vi02 & 8;
                x.vi(5) = vi05;
                x.vi(6) = vi06;
                x.vi(13) = k.vi13Clip;
                x.vi(14) = k.vi14Clip;
                if (vi05 != 0)
                    vi15 = vi06 == 0 ? k.path[0] : k.path[1];
                else
                    vi15 = vi06 == 0 ? k.path[2] : k.path[3];
            }
            else
            {
                const int32_t vi04 = vi02 & 1;
                x.vi(4) = vi04;
                x.vi(13) = k.vi13NoClip;
                x.vi(14) = k.vi14NoClip;
                vi15 = vi04 == 0 ? k.path[4] : k.path[5];
            }
            x.vi(15) = vi15;
            ctx.isw(1023, vi15, 0x2u);
        }

        // Path of a batch (vi15 after 0x160) for an MSCAL run, without running anything.
        int32_t initPath(int32_t flags)
        {
            if (flags & 2)
            {
                if (flags & 4)
                    return (flags & 8) == 0 ? 0x487 : 0x369;
                return (flags & 8) == 0 ? 0x32E : 0x1FD;
            }
            return (flags & 1) == 0 ? 0x128 : 0x16C;
        }

        // 0x0140 - 0x04a8: decompression (pair by pair).
        void runDecompress(Run &x)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V one = x.one;
            float &I = x.g.i;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            V &acc = x.g.acc;
            auto itof0 = [](V v) { return itof(v, 0); };
            auto ftoi0 = [](V v) { return ftoi(v, 0); };
            auto st = [&](int32_t q, V v, uint32_t m) { ctx.store(q, v, m); };
            const V x0 = x.Z;

            int32_t vi01 = static_cast<int32_t>(ctx.s.top & 0x3FFu);
            const int32_t vi09 = static_cast<int32_t>(ctx.s.itop & 0x3FFu);
            const int32_t vi10 = vi16(vi01 + vi16(vi09 + vi09 + vi09));
            x.vi(1) = vi01;
            x.vi(9) = vi09;
            x.vi(10) = vi10;
            x.vi(15) = ctx.ilw(1023, 1);
            x.set(4, x.SUB(vf00, vf00, 0x8u), 0x8u);
            int32_t vi02 = vi01, vi03 = x.vi(3);
            const int32_t first = bulk::count(ctx, vi09);
            if (first != 0)
            {
                if (!bulk::decompressDayNight(ctx, vi01, first))
                {
                    ctx.bulkFailed = true;
                    return;
                }
                vi02 = vi16(vi01 + 3 * first);
                ctx.cycles += 17u * static_cast<uint32_t>(first);
            }
            I = 1.0f / 256.0f;
            x.set(3, x.ldq(974), 0x3u);
            x.set(5, x.ldq(vi02 + 2), 0xFu);
            x.set(7, x.ADD(vf00, _mm_set1_ps(I), 0x2u), 0x2u);
            I = 256.0f;
            x.set(4, x.ldq(1020), 0x1u);
            x.set(8, x.ADD(vf00, _mm_set1_ps(I), 0x4u), 0x4u);
            x.set(1, x.ldq(975), 0x7u);
            R(5) = itof0(R(5));
            x.set(3, x.MUL(vf00, bc(R(3), 1), 0x8u), 0x8u);
            R(16) = x.ldq(vi02 + 5);
            x.set(3, x.ADD(vf00, bc(R(3), 0), 0x7u), 0x7u);
            x.set(15, x.ldq(vi02 + 1), 0x3u);
            x.set(4, x.MUL(R(1), bc(R(4), 0), 0x7u), 0x7u);
            R(1) = x.MUL(R(5), bc(R(7), 1), 0xFu);
            R(16) = itof0(R(16));
            x.set(19, itof0(R(15)), 0x3u);
            acc = x.MUL(R(5), one, 0xFu);
            R(1) = ftoi0(R(1));
            I = 255.0f;
            R(5) = vmax(vf00, _mm_set1_ps(I));
            x.set(10, x.ldq(vi02), 0x7u);
            R(15) = x.MUL(R(16), bc(R(7), 1), 0xFu);
            I = 1.0f / 128.0f;
            x.set(9, x.MUL(vf00, _mm_set1_ps(I), 0x8u), 0x8u);
            R(1) = itof0(R(1));
            I = 1.0f / 4096.0f;
            x.set(6, x.ADD(vf00, _mm_set1_ps(I), 0x1u), 0x1u);
            x.set(10, itof0(R(10)), 0x7u);
            R(13) = x.ldq(vi02 + 8);
            R(15) = ftoi0(R(15));
            x.set(8, x.ldq(vi02 + 4), 0x3u);
            R(12) = x.MSUB(R(1), bc(R(8), 2), acc, 0xFu);
            x.set(11, x.MUL(R(19), bc(R(6), 0), 0x3u), 0x3u);
            R(19) = itof0(R(13));
            x.set(14, itof0(R(8)), 0x3u);
            acc = x.ADD(R(12), x0, 0xFu);
            acc = x.MSUB(R(12), R(3), acc, 0xFu);
            R(12) = x.MADD(R(1), R(3), acc, 0xFu);
            R(15) = itof0(R(15));
            x.set(10, x.MUL(R(10), bc(R(9), 3), 0x7u), 0x7u);
            R(1) = x.ldq(1019);
            acc = x.MUL(R(16), one, 0xFu);
            x.set(13, x.ldq(vi02 + 3), 0x7u);
            R(16) = x.MSUB(R(15), bc(R(8), 2), acc, 0xFu);
            x.set(8, x.ldq(vi02 + 7), 0x3u);
            acc = x.MUL(R(4), one, 0xFu);
            x.set(9, x.ldq(vi02 + 6), 0x7u);
            R(12) = x.MADD(R(12), R(1), acc, 0xFu);
            x.set(13, itof0(R(13)), 0x7u);
            x.set(18, itof0(R(8)), 0x3u);
            x.set(17, itof0(R(9)), 0x7u);
            R(12) = vmin(R(12), R(5));
            uint32_t verts = 0;
            for (;;)
            {
                // 0x2b0
                acc = x.ADD(R(16), x0, 0xFu);
                acc = x.MSUB(R(16), R(3), acc, 0xFu);
                R(20) = x.MADD(R(15), R(3), acc, 0xFu);
                R(21) = x.MUL(R(19), bc(R(7), 1), 0xFu);
                acc = x.MUL(R(4), one, 0xFu);
                x.set(9, x.MUL(R(13), bc(R(9), 3), 0x7u), 0x7u);
                x.set(23, x.ldq(vi02 + 9), 0x7u);
                R(20) = x.MADD(R(20), R(1), acc, 0xFu);
                R(21) = ftoi0(R(21));
                x.set(8, x.MUL(R(14), bc(R(6), 0), 0x3u), 0x3u);
                x.set(13, x.ldq(vi02 + 10), 0x3u);
                x.set(23, itof0(R(23)), 0x7u);
                R(14) = x.ldq(vi02 + 11);
                R(20) = vmin(R(20), R(5));
                R(21) = itof0(R(21));
                st(vi02, R(10), 0x7u);
                x.set(24, itof0(R(13)), 0x3u);
                vi03 = vi16(vi02 + 3);
                R(25) = itof0(R(14));
                st(vi02 + 1, R(11), 0x3u);
                acc = x.MUL(R(19), one, 0xFu);
                bool ex = vi03 == vi10;
                R(22) = x.MSUB(R(21), bc(R(8), 2), acc, 0xFu);
                st(vi02 + 2, R(12), 0xFu);
                ++verts;
                if (ex)
                    break;
                // 0x330
                x.set(11, x.MUL(R(17), bc(R(9), 3), 0x7u), 0x7u);
                R(16) = x.MUL(R(25), bc(R(7), 1), 0xFu);
                x.set(12, x.MUL(R(18), bc(R(6), 0), 0x3u), 0x3u);
                acc = x.ADD(R(22), x0, 0xFu);
                acc = x.MSUB(R(22), R(3), acc, 0xFu);
                R(10) = x.ldq(vi03 + 11);
                {
                    const V old = R(20);
                    R(20) = x.MADD(R(21), R(3), acc, 0xFu);
                    st(vi03 + 2, old, 0xFu);
                }
                R(16) = ftoi0(R(16));
                acc = x.MUL(R(4), one, 0xFu);
                st(vi03 + 1, R(8), 0x3u);
                R(10) = itof0(R(10));
                x.set(8, x.ldq(vi03 + 10), 0x3u);
                R(20) = x.MADD(R(20), R(1), acc, 0xFu);
                st(vi03, R(9), 0x7u);
                R(16) = itof0(R(16));
                x.set(9, x.ldq(vi03 + 9), 0x7u);
                acc = x.MUL(R(25), one, 0xFu);
                x.set(27, itof0(R(8)), 0x3u);
                vi02 = vi16(vi03 + 3);
                R(15) = vmin(R(20), R(5));
                x.set(26, itof0(R(9)), 0x7u);
                ex = vi02 == vi10;
                R(19) = x.MSUB(R(16), bc(R(8), 2), acc, 0xFu);
                ++verts;
                if (ex)
                    break;
                // 0x3b0
                R(21) = x.MUL(R(10), bc(R(7), 1), 0xFu);
                x.set(20, x.ldq(vi02 + 10), 0x3u);
                R(21) = ftoi0(R(21));
                x.set(14, itof0(R(20)), 0x3u);
                R(20) = itof0(R(21));
                acc = x.MUL(R(10), one, 0xFu);
                R(21) = x.MSUB(R(20), bc(R(8), 2), acc, 0xFu);
                acc = x.ADD(R(19), x0, 0xFu);
                acc = x.MSUB(R(19), R(3), acc, 0xFu);
                R(16) = x.MADD(R(16), R(3), acc, 0xFu);
                x.set(9, x.MUL(R(23), bc(R(9), 3), 0x7u), 0x7u);
                R(22) = x.ldq(vi02 + 11);
                acc = x.MUL(R(4), one, 0xFu);
                x.set(13, x.ldq(vi02 + 9), 0x7u);
                R(16) = x.MADD(R(16), R(1), acc, 0xFu);
                st(vi02, R(11), 0x7u);
                x.set(8, x.MUL(R(24), bc(R(6), 0), 0x3u), 0x3u);
                vi03 = vi16(vi02 + 3);
                R(22) = itof0(R(22));
                st(vi02 + 1, R(12), 0x3u);
                x.set(13, itof0(R(13)), 0x7u);
                ex = vi03 == vi10;
                R(25) = vmin(R(16), R(5));
                st(vi02 + 2, R(15), 0xFu);
                ++verts;
                if (ex)
                    break;
                // 0x430
                acc = x.ADD(R(21), x0, 0xFu);
                R(15) = x.MUL(R(22), bc(R(7), 1), 0xFu);
                acc = x.MSUB(R(21), R(3), acc, 0xFu);
                R(12) = x.MADD(R(20), R(3), acc, 0xFu);
                R(15) = ftoi0(R(15));
                acc = x.MUL(R(4), one, 0xFu);
                R(12) = x.MADD(R(12), R(1), acc, 0xFu);
                acc = x.MUL(R(22), one, 0xFu);
                st(vi03, R(9), 0x7u);
                R(15) = itof0(R(15));
                st(vi03 + 2, R(25), 0xFu);
                x.set(10, x.MUL(R(26), bc(R(9), 3), 0x7u), 0x7u);
                x.set(25, x.ldq(vi03 + 9), 0x7u);
                x.set(11, x.MUL(R(27), bc(R(6), 0), 0x3u), 0x3u);
                x.set(9, x.ldq(vi03 + 10), 0x3u);
                R(12) = vmin(R(12), R(5));
                R(22) = x.ldq(vi03 + 11);
                R(16) = x.MSUB(R(15), bc(R(8), 2), acc, 0xFu);
                vi02 = vi16(vi03 + 3);
                x.set(17, itof0(R(25)), 0x7u);
                x.set(18, itof0(R(9)), 0x3u);
                ex = vi02 == vi10;
                R(19) = itof0(R(22));
                st(vi03 + 1, R(8), 0x3u);
                if (ex)
                    break;
            }
            x.vi(1) = vi01;
            x.vi(2) = vi02;
            x.vi(3) = vi03;
            ctx.cycles += 60u + 17u * verts; // 16 pairs a vertex
        }

        // 0x0770 - 0x0910: strip cull (pair by pair). Returns vi02 (non-zero: all culled).
        template <int32_t Stride = 3>
        int32_t runStripCull(Run &x)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V one = x.one;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            V &acc = x.g.acc;
            const int32_t vi10 = x.vi(10);
            x.set(1, x.ADD(vf00, bc(R(28), 3), 0x4u), 0x4u);
            x.set(5, x.ADD(R(31), bc(vf00, 3), 0x3u), 0x3u);
            int32_t vi01 = x.vi(11);
            x.set(5, x.ADD(vf00, bc(R(31), 3), 0x4u), 0x4u);
            x.set(3, R(29), 0x3u);
            x.set(1, vmax(R(28), R(28)), 0x3u);
            x.set(7, x.ldq(vi01 + Stride), 0x7u);
            x.set(3, x.ADD(vf00, bc(R(29), 3), 0x4u), 0x4u);
            x.set(4, R(30), 0x3u);
            x.set(4, x.ADD(vf00, bc(R(30), 3), 0x4u), 0x4u);
            const V c0 = R(1), c1 = R(3), c2 = R(4), c3 = R(5);
            bool culled = true; // every triangle so far
            const int32_t first = bulk::count(ctx, x.vi(9));
            if (first != 0)
            {
                const V m[4] = {c0, c1, c2, c3};
                if (!bulk::cull<Stride>(ctx, vi01, first, m, culled))
                {
                    ctx.bulkFailed = true;
                    return 0;
                }
                vi01 = vi16(vi01 + Stride * (first - 2)); // the next triangle's first vertex
                x.set(7, x.ldq(vi01 + Stride), 0x7u);
                ctx.cycles += 15u * static_cast<uint32_t>(first);
            }
            // mulaw.xyz ACC, vf05, vf00w; maddax/madday.xyz ACC, vf01/vf03; maddz.xyz d, vf04
            auto xf = [&](V v)
            {
                V a = blend(acc, x.MUL(c3, one, 0x7u), 0x7u);
                a = blend(a, x.MADD(c0, bc(v, 0), a, 0x7u), 0x7u);
                a = blend(a, x.MADD(c1, bc(v, 1), a, 0x7u), 0x7u);
                acc = a;
                return x.MADD(c2, bc(v, 2), a, 0x7u);
            };
            // addax.z ACC, d, dx; maddy.z vf00, vf06, dy -> MAC z sign
            auto dot = [&](V d)
            {
                acc = blend(acc, x.ADD(d, bc(d, 0), 0x4u), 0x4u);
                FmacFlags f{};
                (void)fmac<AR_MADD>(R(6), bc(d, 1), acc, 0x4u, &f);
                return static_cast<int32_t>(f.mac & 0x20u);
            };
            int32_t vi04 = vi16(vi01 + 2 * Stride);
            x.set(7, xf(R(7)), 0x7u);
            x.set(8, x.ldq(vi04), 0x7u);
            x.set(8, xf(R(8)), 0x7u);
            x.set(9, x.ldq(vi01), 0x7u);
            x.set(10, xf(R(9)), 0x7u);
            acc = blend(acc, fmac<AR_OPMULA>(R(8), R(7), x.Z, 0x7u), 0x7u);
            x.set(9, x.ldq(vi04 + Stride), 0x7u);
            x.set(11, fmac<AR_OPMSUB>(R(7), R(8), acc, 0x7u), 0x7u);
            x.set(6, x.ADD(vf00, bc(vf00, 3), 0x4u), 0x4u);
            {
                // 0x818 - 0x838: xform of vf09 with mul.xyz vf10 in between
                V a = blend(acc, x.MUL(c3, one, 0x7u), 0x7u);
                a = blend(a, x.MADD(c0, bc(R(9), 0), a, 0x7u), 0x7u);
                x.set(10, x.MUL(R(11), R(10), 0x7u), 0x7u);
                a = blend(a, x.MADD(c1, bc(R(9), 1), a, 0x7u), 0x7u);
                acc = a;
                x.set(9, x.MADD(c2, bc(R(9), 2), a, 0x7u), 0x7u);
            }
            int32_t vi05 = ctx.ilw(vi04, 3);
            const int32_t vi01c = -32768;
            int32_t vi02 = culled ? vi01c : 0;
            const int32_t vi03 = 0x20;
            int32_t mac = dot(R(10));
            int32_t vi06 = 0, vi07 = 0;
            uint32_t tris = 0;
            for (;;)
            {
                // 0x858
                x.set(10, vmax(R(8), R(8)), 0x7u);
                x.set(11, R(9), 0x7u);
                acc = blend(acc, fmac<AR_OPMULA>(R(10), R(11), x.Z, 0x7u), 0x7u);
                x.set(12, x.ldq(vi04 + 2 * Stride), 0x7u);
                x.set(8, fmac<AR_OPMSUB>(R(11), R(10), acc, 0x7u), 0x7u);
                vi07 = vi16(vi04 + Stride);
                vi06 = mac & vi03;
                x.set(7, x.MUL(R(8), R(7), 0x7u), 0x7u);
                x.set(12, xf(R(12)), 0x7u);
                vi06 = vi16(vi06 + 0x7FE0) & vi01c;
                vi05 |= vi06;
                ctx.isw(vi04, vi05, 0x8u);
                vi02 &= vi06;
                mac = dot(R(7));
                vi06 = ctx.ilw(vi04 + Stride, 3);
                ++tris;
                if (vi07 == vi10)
                    break;
                // 0x8b8
                x.set(7, vmax(R(11), R(11)), 0x7u);
                x.set(8, R(12), 0x7u);
                acc = blend(acc, fmac<AR_OPMULA>(R(8), R(7), x.Z, 0x7u), 0x7u);
                x.set(9, x.ldq(vi07 + 2 * Stride), 0x7u);
                x.set(11, fmac<AR_OPMSUB>(R(7), R(8), acc, 0x7u), 0x7u);
                vi04 = vi16(vi07 + Stride);
                vi05 = mac & vi03;
                x.set(10, x.MUL(R(11), R(10), 0x7u), 0x7u);
                x.set(9, xf(R(9)), 0x7u);
                vi05 = vi16(vi05 + 0x7FE0) & vi01c;
                vi06 |= vi05;
                ctx.isw(vi07, vi06, 0x8u);
                vi02 &= vi05;
                mac = dot(R(10));
                vi05 = ctx.ilw(vi07 + Stride, 3);
                ++tris;
                if (vi04 == vi10)
                    break;
            }
            constexpr uint32_t up = Stride == 3 ? 0u : 1u; // the prelit program has every number one higher
            x.vi(1 + up) = vi01c;
            x.vi(2 + up) = vi02;
            x.vi(3 + up) = vi03;
            x.vi(4 + up) = vi04;
            x.vi(5 + up) = vi05;
            x.vi(6 + up) = vi06;
            x.vi(7 + up) = vi07;
            ctx.cycles += 40u + 15u * tris;
            return vi02;
        }

        // 0x0b60 - 0x0d70 + 0x25d8: projection without clipping (pair by pair), XGKICK, end of the run.
        bool runProject(Run &x)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V one = x.one;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            V &acc = x.g.acc;
            float &I = x.g.i;
            float &Q = x.g.q;
            const int32_t vi10 = x.vi(10);
            const int32_t vi14 = x.vi(14);
            x.set(1, x.ldq(1018), 0xEu);
            const int32_t vi08 = -32768;
            const int32_t vi09 = vi16(vi08 | x.vi(9));
            x.set(3, vmax(R(31), R(31)), 0x7u);
            x.set(7, x.ldq(1014), 0xCu);
            x.set(4, vmax(R(28), R(28)), 0x3u);
            x.set(6, vmax(R(30), R(30)), 0x7u);
            I = 255.0f;
            acc = blend(acc, x.MUL(vf00, _mm_set1_ps(I), 0x8u), 0x8u);
            const V z7 = bc(R(7), 2);
            x.set(3, x.MUL(R(31), z7, 0x8u), 0x8u);
            x.set(4, x.MUL(R(28), z7, 0x8u), 0x8u);
            x.set(5, x.MUL(R(29), z7, 0x8u), 0x8u);
            x.set(6, x.MUL(R(30), z7, 0x8u), 0x8u);
            int32_t vi01 = x.vi(11);
            x.set(10, x.MUL(R(7), z7, 0x8u), 0x8u);
            x.set(13, x.ldq(vi01), 0x7u);
            x.set(10, x.SUB(vf00, R(2), 0x7u), 0x7u);
            x.set(5, R(29), 0x3u);
            x.set(12, x.MADD(R(7), z7, acc, 0x8u), 0x8u);
            const int32_t first = bulk::count(ctx, x.vi(9) & 0x3FF);
            if (first != 0)
            {
                R(11) = x.MSUB(vf00, _mm_set1_ps(2048.5f), R(10), 0xFu);
                if (!bulk::project<3>(ctx, vi01, vi14 + 1, -1, first, x.g.r))
                {
                    ctx.bulkFailed = true;
                    return false;
                }
                vi01 = vi16(vi01 + 3 * first);
                x.set(13, x.ldq(vi01), 0x7u);
                ctx.cycles += 16u * static_cast<uint32_t>(first);
            }
            // mulaw.xyzw ACC, vf03, vf00w; maddax.xyw vf04; madday.xyw vf05; maddz.xyzw d, vf06
            auto xfA = [&](V v)
            {
                V a = x.MUL(R(3), one, 0xFu);
                a = blend(a, x.MADD(R(4), bc(v, 0), a, 0xBu), 0xBu);
                a = blend(a, x.MADD(R(5), bc(v, 1), a, 0xBu), 0xBu);
                acc = a;
                return x.MADD(R(6), bc(v, 2), a, 0xFu);
            };
            // the same with mulaw issued earlier (ACC = vf03 already)
            auto xfB = [&](V v)
            {
                V a = blend(acc, x.MADD(R(4), bc(v, 0), acc, 0xBu), 0xBu);
                a = blend(a, x.MADD(R(5), bc(v, 1), a, 0xBu), 0xBu);
                acc = a;
                return x.MADD(R(6), bc(v, 2), a, 0xFu);
            };
            x.set(12, x.ldq(vi01 + 3), 0x7u);
            R(15) = x.ldq(vi01 + 2);
            R(13) = xfA(R(13));
            I = 2048.5f;
            acc = x.MUL(R(10), one, 0xFu);
            x.set(9, x.ldq(vi01 + 4), 0x3u);
            R(11) = x.MSUB(vf00, _mm_set1_ps(I), acc, 0xFu);
            int32_t vi03 = ctx.ilw(vi01 + 3, 3);
            R(15) = ftoi(R(15), 0);
            Q = vdiv(lane(R(7), 2), lane(R(13), 3));
            x.set(13, vmax(R(13), R(10)), 0x8u);
            R(16) = x.ldq(vi01 + 5);
            int32_t vi02 = ctx.ilw(vi01, 3);
            x.set(8, bc(vf00, 3), 0x4u); // mr32.z vf08, vf00 (z = vf00.w = 1)
            x.set(8, x.ldq(vi01 + 1), 0x3u);
            R(17) = xfA(R(12));
            ctx.store(vi14, R(1), 0xEu);
            x.set(13, vmin(R(13), R(12)), 0x8u);
            ctx.isw(vi14, vi09, 0x1u);
            x.set(13, x.MUL(R(13), _mm_set1_ps(Q), 0x7u), 0x7u);
            x.set(9, bc(vf00, 3), 0x4u); // mr32.z vf09, vf00
            x.set(14, x.MUL(R(8), _mm_set1_ps(Q), 0x7u), 0x7u);
            int32_t vi04 = vi16(vi14 + 1 + 3 * first);
            int32_t vi05 = x.vi(5);
            uint32_t verts = 0;
            for (;;)
            {
                // 0xc50
                x.set(7, vmax(R(17), R(10)), 0x8u);
                bool adc = vi02 != 0;
                Q = vdiv(lane(R(7), 2), lane(R(17), 3));
                R(13) = x.SUB(R(13), adc ? R(11) : R(10), 0xFu);
                acc = x.MUL(R(3), one, 0xFu);
                ctx.store(vi04, R(14), 0x7u);
                x.set(12, x.ldq(vi01 + 6), 0x7u);
                R(20) = ftoi(R(13), 4);
                x.set(14, vmin(R(7), R(12)), 0x8u);
                vi02 = ctx.ilw(vi01 + 6, 3);
                x.set(8, x.ldq(vi01 + 7), 0x3u);
                vi05 = vi16(vi01 + 3);
                {
                    const V old = R(20);
                    R(20) = xfB(R(12));
                    ctx.store(vi04 + 2, old, 0xFu);
                }
                R(18) = ftoi(R(16), 0);
                ctx.store(vi04 + 1, R(15), 0xFu);
                x.set(14, x.MUL(R(17), _mm_set1_ps(Q), 0x7u), 0x7u);
                bool ex = vi05 == vi10;
                x.set(12, x.MUL(R(9), _mm_set1_ps(Q), 0x7u), 0x7u);
                R(19) = x.ldq(vi01 + 8);
                ++verts;
                if (ex)
                    break;
                // 0xcc8
                x.set(7, vmax(R(20), R(10)), 0x8u);
                adc = vi03 != 0;
                Q = vdiv(lane(R(7), 2), lane(R(20), 3));
                R(21) = x.SUB(R(14), adc ? R(11) : R(10), 0xFu);
                acc = x.MUL(R(3), one, 0xFu);
                ctx.store(vi04 + 3, R(12), 0x7u);
                x.set(17, x.ldq(vi05 + 6), 0x7u);
                x.set(13, vmin(R(7), R(12)), 0x8u);
                vi03 = ctx.ilw(vi05 + 6, 3);
                R(14) = ftoi(R(21), 4);
                x.set(9, x.ldq(vi05 + 7), 0x3u);
                vi01 = vi16(vi05 + 3);
                {
                    V a = blend(acc, x.MADD(R(4), bc(R(17), 0), acc, 0xBu), 0xBu);
                    ctx.store(vi04 + 4, R(18), 0xFu);
                    a = blend(a, x.MADD(R(5), bc(R(17), 1), a, 0xBu), 0xBu);
                    acc = a;
                    R(17) = x.MADD(R(6), bc(R(17), 2), a, 0xFu);
                }
                R(16) = x.ldq(vi05 + 8);
                R(15) = ftoi(R(19), 0);
                ctx.store(vi04 + 5, R(14), 0xFu);
                x.set(13, x.MUL(R(20), _mm_set1_ps(Q), 0x7u), 0x7u);
                ex = vi01 == vi10;
                x.set(14, x.MUL(R(8), _mm_set1_ps(Q), 0x7u), 0x7u);
                vi04 = vi16(vi04 + 6);
                ++verts;
                if (ex)
                    break;
            }
            // 0xd40: vi07 = vi10; rotate the buffers; xgkick vi14; b 0x25d8 (vi14 = vi12 in the slot); E-bit pair
            const int32_t a = x.vi(12), b = x.vi(13);
            x.vi(1) = vi01;
            x.vi(2) = vi02;
            x.vi(3) = vi03;
            x.vi(4) = vi04;
            x.vi(5) = vi05;
            x.vi(7) = vi10;
            x.vi(8) = vi08;
            x.vi(9) = vi09;
            x.vi(12) = b;
            x.vi(13) = a;
            x.vi(14) = b;
            x.vi(15) = 0x28;
            ctx.cycles += 40u + 16u * verts; // 15 pairs a vertex
            return ctx.kick(vi14);
        }

        // ---- clip path (path 0x1fd: 0x0fe8 - 0x1968, output routine 0x25f8 - 0x27c0) ----------------------------
        //
        // Per triangle of the strip (window vf03 / vf04 / vf05 in clip space, vf15 the next vertex): the 3 vertices are
        // CLIPped against w scaled by vf24 (guard band) plus a zero entry, then
        //   - culled by the strip cull (int16 w of the last vertex != 0) or all outside one plane: next triangle (0x18d0);
        //   - all inside: 0x1810 appends the vertices (pos, uv, colour) to the output list at 0x32c (1 vertex when the
        //     previous triangle was also appended whole, else 3);
        //   - otherwise a Sutherland-Hodgman polygon of (clip-space pos, barycentric weights) pairs at vi14: near pass
        //     (0x1130, CLIPs the new vertices), far pass (0x1238), then +-y / +-x (0x1300 - 0x16e0), each skipped when
        //     the CLIP history shows no vertex outside its plane; a non-empty result is emitted at 0x16e8 as a strip
        //     (vertices alternately from both ends, uv and colour interpolated with the weights).
        // When the output list passes 0x3b0 qwords or the strip ends, 0x25f8 projects it into a GIF packet at vi14 and
        // kicks it; the buffers rotate and a strip that did not end restarts at 0x0fe8 two vertices back.
        //
        // Transcribed pair by pair. Flag and Q timing as the engines see it (checked against the pc traces: none of
        // the stalls in this code falls between a producer and its reader):
        //   - each FMAND reads the MAC of the ADD/SUB that set vf07.xy four pairs earlier;
        //   - every FCAND / FCOR comes at least 5 pairs after the last CLIP / FCSET, so the CLIP history is sequential;
        //   - every Q read comes at least 7 pairs after its DIV (DIV latency 7), and no Q read sits inside a DIV's window.
        VU_INLINE uint32_t clipFlags(__m128 v, __m128 wv)
        {
            // As integers: a component is outside when it is above |w|, a w without exponent counting as 0x007FFFFF.
            static constexpr uint8_t kSpread[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
            const __m128i sign = _mm_set1_epi32(INT32_MIN), a = _mm_castps_si128(v);
            const __m128i w = _mm_shuffle_epi32(_mm_castps_si128(wv), 0xFF);
            const __m128i limit = _mm_max_epi32(_mm_andnot_si128(sign, w), _mm_set1_epi32(0x007FFFFF));
            const int above = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(a, limit)));
            const int below = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(_mm_xor_si128(a, sign), limit)));
            return kSpread[above & 7] | static_cast<uint32_t>(kSpread[below & 7]) << 1;
        }

        // Generic plane passes at 0x1300 + 0x100 * p: d = ACC(w) +- K.lane * v.lane (madd / msub).
        struct ClipPlane
        {
            uint32_t candA, corB, candC;
            uint32_t k;    // vf27 (y planes) or vf26 (x planes)
            uint32_t lane; // y or x
            bool sub;
        };
        constexpr ClipPlane kClipPlanes[4] = {
            {0x3cf3cfu, 0xdf7df7u, 0x208208u, 27u, 1u, false},
            {0x1c71c7u, 0xefbefbu, 0x104104u, 27u, 1u, true},
            {0x0c30c3u, 0xf7df7du, 0x082082u, 26u, 0u, false},
            {0x041041u, 0xfbefbeu, 0x041041u, 26u, 0u, true},
        };

        // The lit pipeline without extra passes has the same clipper at 0x13d0 (output routine at 0x29e0), for vertices
        // of 4 qwords and with another list.
        struct ClipLayout
        {
            int32_t stride;        // qwords a vertex, in the batch and in the list
            int32_t list, listEnd; // the output list; flushed when it passes listEnd
            int32_t returnPc;      // return address of the output routine (left in vi08)
            int32_t context;       // packet kicked before the vertices (0: none)
            bool fx;               // litFX (0x1520): normals in the list, packet into two buffers (0x2ca8), extra passes
        };
        constexpr ClipLayout kBuildingClip = {3, 0x32C, 0x3B0, 0x1940, 0, false};
        constexpr ClipLayout kLitPlainClip = {4, 0x31A, 0x392, 0x1D28, 0x3CD, false};
        constexpr ClipLayout kLitFXClip = {4, 0x319, 0x38D, 0x1EC8, 0x3C3, true};
        bool runFxPasses(Run &x, uint32_t pc);

        // ---- the clip path, triangles nothing is drawn of or that are drawn whole ---------------------------------
        //
        // On the Strip 69 of 100 triangles that come here are culled, 21 lie outside one plane and 7 are drawn whole. The
        // transcription below takes each of them through the whole program (one outside a plane: three rounds of the
        // plane's pass, a DIV each, for an empty polygon). ClipFast transforms and tests the vertices of the batch four at
        // a time and goes over those triangles; the transcription does the others, the ones that flush the output list, the
        // last one and the last one that is not culled: these leave every register that the next run can read.
        // What the skipped triangles leave in memory is written: the list, and the start of the polygon buffer (vi14 + 6, + 7).
        // PS2X_VU1_HLE_CLIP=0 turns it off.
        struct ClipFast
        {
            static constexpr int32_t kMax = 256;
            // Bit b (0-5: x above, x below, y above, y below, z above, z below, as CLIP) in 0-5: the CLIP flag of the vertex;
            // in 8-13: clearly outside by the arithmetic of that plane's pass. The passes run from bit 5 down to bit 0.
            alignas(16) uint32_t code[kMax];
            alignas(16) float pos[kMax * 4];
            uint64_t live[kMax / 64]; // triangle i is not culled (bit i); the last one always counts as such
            int32_t base, lastLive;

            int32_t next(int32_t i) const // the first triangle from i on that is not culled
            {
                uint32_t w = static_cast<uint32_t>(i) >> 6;
                uint64_t m = live[w] >> (i & 63);
                if (m != 0u)
                    return i + static_cast<int32_t>(std::countr_zero(m));
                while (live[++w] == 0u)
                    ;
                return static_cast<int32_t>(w * 64u) + static_cast<int32_t>(std::countr_zero(live[w]));
            }
        };

        // False: values this is not exact for.
        template <int32_t Stride>
        VU_NOINLINE bool clipVertices(ClipFast &f, const float *p, int32_t n, const V *r)
        {
            const auto at = [&](int32_t i) { return p + std::min(i, n - 1) * 4 * Stride; };
            // The cull flags: int16 w of a triangle's last vertex.
            uint64_t drawn[ClipFast::kMax / 64 + 1] = {};
            for (int32_t i = 0; i < n; i += 4)
            {
                const V a = _mm_unpackhi_ps(_mm_loadu_ps(at(i)), _mm_loadu_ps(at(i + 1)));
                const V b = _mm_unpackhi_ps(_mm_loadu_ps(at(i + 2)), _mm_loadu_ps(at(i + 3)));
                const __m128i w = _mm_slli_epi32(_mm_castps_si128(_mm_movehl_ps(b, a)), 16);
                const uint64_t m = static_cast<uint64_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(w, _mm_setzero_si128()))));
                drawn[i >> 6] |= m << (i & 63);
            }
            const int32_t last = n - 3;
            const uint32_t words = static_cast<uint32_t>(last) / 64u + 1u;
            for (uint32_t w = 0; w < words; ++w)
                f.live[w] = (drawn[w] >> 2) | (drawn[w + 1u] << 62);
            f.live[words - 1u] &= ~0ull >> (63 - (last & 63));
            f.lastLive = -1;
            for (uint32_t w = words; w-- != 0u;)
                if (f.live[w] != 0u)
                {
                    f.lastLive = static_cast<int32_t>(w * 64u) + 63 - static_cast<int32_t>(std::countl_zero(f.live[w]));
                    break;
                }
            f.live[words - 1u] |= 1ull << (last & 63);
            // The vertices some triangle not culled has: i, i + 1, i + 2.
            uint64_t need[ClipFast::kMax / 64 + 1] = {};
            for (uint32_t w = 0; w < words; ++w)
            {
                const uint64_t l = f.live[w];
                need[w] |= l | l << 1 | l << 2;
                need[w + 1u] |= l >> 63 | l >> 62;
            }

            const V m0x = bc(r[28], 0), m0y = bc(r[28], 1), m0w = bc(r[28], 3), m1x = bc(r[29], 0), m1y = bc(r[29], 1), m1w = bc(r[29], 3);
            const V m2x = bc(r[30], 0), m2y = bc(r[30], 1), m2z = bc(r[30], 2), m2w = bc(r[30], 3);
            const V m3x = bc(r[31], 0), m3y = bc(r[31], 1), m3z = bc(r[31], 2), m3w = bc(r[31], 3);
            const V gx = bc(r[24], 0), gy = bc(r[24], 1), gz = bc(r[24], 2), oz = bc(r[26], 2);
            const V nearW = bc(r[27], 3), farW = bc(r[26], 3), ky = bc(r[27], 1), kx = bc(r[26], 1);
            const V margin = _mm_set1_ps(-1.0f / 1024.0f);
            const __m128i sign = _mm_set1_epi32(INT32_MIN), least = _mm_set1_epi32(0x007FFFFF);
            bulk::Guard guard;
            for (int32_t i = 0; i < n; i += 4)
            {
                if (((need[i >> 6] >> (i & 63)) & 0xFu) == 0u)
                    continue;
                const V p0 = _mm_loadu_ps(at(i)), p1 = _mm_loadu_ps(at(i + 1)), p2 = _mm_loadu_ps(at(i + 2)), p3 = _mm_loadu_ps(at(i + 3));
                const V lo01 = _mm_unpacklo_ps(p0, p1), lo23 = _mm_unpacklo_ps(p2, p3);
                const V x = _mm_movelh_ps(lo01, lo23), y = _mm_movehl_ps(lo23, lo01);
                const V z = _mm_movelh_ps(_mm_unpackhi_ps(p0, p1), _mm_unpackhi_ps(p2, p3));
                const V X = _mm_add_ps(_mm_add_ps(_mm_add_ps(m3x, _mm_mul_ps(m0x, x)), _mm_mul_ps(m1x, y)), _mm_mul_ps(m2x, z));
                const V Y = _mm_add_ps(_mm_add_ps(_mm_add_ps(m3y, _mm_mul_ps(m0y, x)), _mm_mul_ps(m1y, y)), _mm_mul_ps(m2y, z));
                const V W = _mm_add_ps(_mm_add_ps(_mm_add_ps(m3w, _mm_mul_ps(m0w, x)), _mm_mul_ps(m1w, y)), _mm_mul_ps(m2w, z));
                const V ZZ = _mm_add_ps(m3z, _mm_mul_ps(m2z, z));
                const V xy01 = _mm_unpacklo_ps(X, Y), xy23 = _mm_unpackhi_ps(X, Y), zw01 = _mm_unpacklo_ps(ZZ, W), zw23 = _mm_unpackhi_ps(ZZ, W);
                float *o = f.pos + i * 4;
                _mm_store_ps(o, _mm_movelh_ps(xy01, zw01));
                _mm_store_ps(o + 4, _mm_movehl_ps(zw01, xy01));
                _mm_store_ps(o + 8, _mm_movelh_ps(xy23, zw23));
                _mm_store_ps(o + 12, _mm_movehl_ps(zw23, xy23));
                // CLIP of (x, y, w) scaled to the guard band against w, see clipFlags
                const __m128i limit = _mm_max_epi32(_mm_andnot_si128(sign, _mm_castps_si128(W)), least);
                const __m128i sx = _mm_castps_si128(_mm_mul_ps(X, gx)), sy = _mm_castps_si128(_mm_mul_ps(Y, gy));
                const __m128i sz = _mm_castps_si128(_mm_add_ps(_mm_mul_ps(gz, W), oz));
                const auto bit = [](__m128i m, int32_t b) { return _mm_and_si128(m, _mm_set1_epi32(b)); };
                const auto bitF = [](V m, int32_t b) { return _mm_and_si128(_mm_castps_si128(m), _mm_set1_epi32(b)); };
                __m128i c = bit(_mm_cmpgt_epi32(sx, limit), 1);
                c = _mm_or_si128(c, bit(_mm_cmpgt_epi32(_mm_xor_si128(sx, sign), limit), 2));
                c = _mm_or_si128(c, bit(_mm_cmpgt_epi32(sy, limit), 4));
                c = _mm_or_si128(c, bit(_mm_cmpgt_epi32(_mm_xor_si128(sy, sign), limit), 8));
                c = _mm_or_si128(c, bit(_mm_cmpgt_epi32(sz, limit), 16));
                c = _mm_or_si128(c, bit(_mm_cmpgt_epi32(_mm_xor_si128(sz, sign), limit), 32));
                // the distances of the passes
                const V dx = _mm_mul_ps(kx, X), dy = _mm_mul_ps(ky, Y);
                c = _mm_or_si128(c, bitF(_mm_cmplt_ps(_mm_sub_ps(W, dx), margin), 0x100));
                c = _mm_or_si128(c, bitF(_mm_cmplt_ps(_mm_add_ps(W, dx), margin), 0x200));
                c = _mm_or_si128(c, bitF(_mm_cmplt_ps(_mm_sub_ps(W, dy), margin), 0x400));
                c = _mm_or_si128(c, bitF(_mm_cmplt_ps(_mm_add_ps(W, dy), margin), 0x800));
                c = _mm_or_si128(c, bitF(_mm_cmplt_ps(_mm_sub_ps(farW, W), margin), 0x1000));
                c = _mm_or_si128(c, bitF(_mm_cmplt_ps(_mm_sub_ps(W, nearW), margin), 0x2000));
                _mm_store_si128(reinterpret_cast<__m128i *>(f.code + i), c);
            }
            return guard.ok();
        }

        // 0x25f8 (lit 0x29e0) for `n` vertices (a multiple of 4) of the output list: 3 qwords a vertex from out on.
        // r: vf02, acc: vf02 with w = vf02.w - 1014.w * 1014.z, fogScale = 1014.z.
        template <int32_t Stride>
        VU_NOINLINE bool clipProjectLoop(const float *p, float *out, int32_t n, V vf02, V acc, V fogScale)
        {
            const V one = _mm_set1_ps(1.0f), k255 = _mm_set1_ps(255.0f), fogMin = bc(vf02, 3), fogAcc = bc(acc, 3);
            const V s16 = _mm_set1_ps(16.0f), big = _mm_set1_ps(2147483648.0f);
            const V unitZ = _mm_setr_ps(0.0f, 0.0f, 1.0f, 0.0f), xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
            const auto toInt = [&](V v) { return _mm_xor_si128(_mm_cvttps_epi32(v), _mm_castps_si128(_mm_cmpge_ps(v, big))); };
            bulk::Guard guard;
            for (int32_t i = 0; i < n; i += 4)
            {
                const V v[4] = {_mm_loadu_ps(p), _mm_loadu_ps(p + 4 * Stride), _mm_loadu_ps(p + 8 * Stride), _mm_loadu_ps(p + 12 * Stride)};
                const V w = _mm_movehl_ps(_mm_unpackhi_ps(v[2], v[3]), _mm_unpackhi_ps(v[0], v[1]));
                const V q = _mm_div_ps(one, w);
                const V fog = _mm_max_ps(_mm_min_ps(_mm_add_ps(fogAcc, _mm_mul_ps(w, fogScale)), k255), fogMin);
                const V qs[4] = {bc(q, 0), bc(q, 1), bc(q, 2), bc(q, 3)};
                const V fogs[4] = {bc(fog, 0), bc(fog, 1), bc(fog, 2), bc(fog, 3)};
                for (uint32_t j = 0; j < 4u; ++j, p += 4 * Stride, out += 12)
                {
                    const V t = _mm_loadu_ps(p + 4); // u, v, -, 2048 or the vertex's ADC / 16
                    const V uv = _mm_movelh_ps(t, _mm_setzero_ps());
                    const V stq = _mm_mul_ps(_mm_or_ps(uv, unitZ), qs[j]);
                    const V pos = _mm_add_ps(acc, _mm_mul_ps(v[j], qs[j]));
                    const V flag = _mm_add_ps(fogs[j], _mm_andnot_ps(xyz, t));
                    const V r = _mm_or_ps(_mm_and_ps(xyz, pos), _mm_andnot_ps(xyz, flag));
                    _mm_storel_pi(reinterpret_cast<__m64 *>(out), stq);
                    _mm_store_ss(out + 2, _mm_movehl_ps(stq, stq)); // sq.xyz
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 4), toInt(_mm_loadu_ps(p + 8)));
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(out + 8), toInt(_mm_mul_ps(r, s16)));
                }
            }
            return guard.ok();
        }

        bool clipFastOn()
        {
            static const bool on = []() { const char *v = std::getenv("PS2X_VU1_HLE_CLIP"); return !(v && v[0] == '0'); }();
            return on;
        }

        // Returns Done (ended at the E-bit, s.pc = 0x25e8) or Rollback (a kick the engines would stop on, or a loop that
        // does not end within the budget).
        template <ClipLayout L>
        Result runClipPath(Run &x, int32_t returnPc = L.returnPc)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V one = x.one;
            const V Z = x.Z;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            V &acc = x.g.acc;
            float &Q = x.g.q;
            float &I = x.g.i;
            int32_t *vi = x.g.vi;
            auto ld = [&](int32_t q) { return ctx.load(q); };
            auto sq = [&](int32_t q, V v, uint32_t m) { ctx.store(q, v, m); };
            auto ADD = [&](V a, V b, uint32_t m) { return x.ADD(a, b, m); };
            auto SUB = [&](V a, V b, uint32_t m) { return x.SUB(a, b, m); };
            auto MUL = [&](V a, V b, uint32_t m) { return x.MUL(a, b, m); };
            auto MADD = [&](V a, V b, uint32_t m) { return x.MADD(a, b, acc, m); };
            auto MSUB = [&](V a, V b, uint32_t m) { return x.MSUB(a, b, acc, m); };
            auto set = [&](uint32_t d, V v, uint32_t m) { x.set(d, v, m); };
            auto setAcc = [&](V v, uint32_t m) { acc = blend(acc, v, m); };
            auto qv = [&]() { return _mm_set1_ps(Q); };
            auto iv = [&]() { return _mm_set1_ps(I); };
            auto w16 = [](int32_t v) { return static_cast<int32_t>(vi16(v)); };

            uint32_t clip = ctx.s.clip & 0xFFFFFFu;
            uint32_t mac = 0u;
            auto push = [&](V v, V w) { clip = ((clip << 6) | clipFlags(v, w)) & 0xFFFFFFu; };
            auto fcand = [&](uint32_t m) { return (clip & m) != 0u ? 1 : 0; };
            auto fcor = [&](uint32_t m) { return ((clip | m) & 0xFFFFFFu) == 0xFFFFFFu ? 1 : 0; };
            auto fmand = [&](int32_t m) { return static_cast<int32_t>(mac & static_cast<uint32_t>(static_cast<uint16_t>(m))); };
            // flag-tracked ADD / SUB whose MAC the next FMAND reads
            auto addF = [&](V a, V b, uint32_t m)
            {
                FmacFlags f{};
                const V r = fmac<AR_ADD>(a, b, Z, m, &f);
                mac = f.mac;
                return r;
            };
            auto subF = [&](V a, V b, uint32_t m)
            {
                FmacFlags f{};
                const V r = fmac<AR_SUB>(a, b, Z, m, &f);
                mac = f.mac;
                return r;
            };
            // mulaw.xyzw ACC, vf31, vf00w; maddax.xyw ACC, vf28, vx; madday.xyw ACC, vf29, vy; maddz.xyzw d, vf30, vz
            auto xf = [&](V v)
            {
                V a = MUL(R(31), one, 0xFu);
                a = blend(a, x.MADD(R(28), bc(v, 0), a, 0xBu), 0xBu);
                a = blend(a, x.MADD(R(29), bc(v, 1), a, 0xBu), 0xBu);
                acc = a;
                return x.MADD(R(30), bc(v, 2), a, 0xFu);
            };

            int32_t &v1 = vi[1], &v2 = vi[2], &v3 = vi[3], &v4 = vi[4], &v5 = vi[5], &v7 = vi[7], &v8 = vi[8];
            int32_t &v9 = vi[9], &v11 = vi[11], &v12 = vi[12], &v13 = vi[13], &v14 = vi[14], &v15 = vi[15];
            const int32_t v10 = vi[10];
            const int32_t S = L.stride;
            uint64_t cyc = 0;
            uint64_t guard = 0; // loop iterations: a run the engine would cut off is left to it
            const uint64_t kGuard = 200000u;
            bool cond;
            uint32_t p = 0; // plane pass

            thread_local ClipFast fast;
            bool useFast = false;
            const int32_t vertices = (v10 - v11) / S;
            if (ctx.bulk && clipFastOn() && vertices >= 6 && vertices <= ClipFast::kMax && v10 - v11 == vertices * S && v11 >= 0 &&
                v10 <= std::min({v12, v13, v14, L.list}) && bulk::contiguous(ctx, 0, std::max({v12, v13, v14, L.listEnd}) + 8) &&
                bulk::inRange(R(28), 0xBu, -60, 60) && bulk::inRange(R(29), 0xBu, -60, 60) && bulk::inRange(R(30), 0xFu, -60, 60) &&
                bulk::inRange(R(31), 0xFu, -60, 60) && (_mm_movemask_ps(R(31)) & _mm_movemask_ps(_mm_cmpeq_ps(R(31), Z))) == 0 && // no -0: the program adds 0
                bulk::inRange(ld(1021), 0xFu, -60, 60) && bulk::inRange(ld(1022), 0xFu, -60, 60))
            {
                // vf24, vf26, vf27 as 0x0fe8 sets them (the passes use y of vf26 / vf27 in both lanes)
                V k[32];
                k[26] = ld(1021);
                k[27] = ld(1022);
                k[24] = blend(ld(1022), bc(k[26], 1), 0x1u);
                for (uint32_t n = 28; n < 32u; ++n)
                    k[n] = R(n);
                fast.base = v11;
                if (!clipVertices<L.stride>(fast, ctx.qf(v11), vertices, k))
                {
                    ctx.bulkFailed = true;
                    return Result::Rollback;
                }
                useFast = true;
            }
            // Go over the triangles from vi11 on that need no clipping.
            auto skip = [&]()
            {
                static constexpr uint8_t kPassCycles[6] = {120, 106, 96, 86, 76, 78};
                const int32_t first = (v11 - fast.base) / S - 2;
                int32_t i = first, polygon = -1;
                uint32_t polygonPass = 0u;
                bool outside = false, weights = false;
                for (;;)
                {
                    const int32_t j = fast.next(i);
                    if (j != i)
                    {
                        v5 = 1;
                        cyc += 36u * static_cast<uint32_t>(j - i);
                        i = j;
                    }
                    if (i >= fast.lastLive)
                        break;
                    const uint32_t a = fast.code[i], b = fast.code[i + 1], c = fast.code[i + 2], any = (a | b | c) & 0x3Fu;
                    if (any == 0u)
                    {
                        const int32_t room = v5 != 0 ? 3 * S : S;
                        if (v7 + room >= L.listEnd)
                            break; // flushes the list
                        ctx.willWrite(v7, room);
                        float *o = ctx.qf(v7);
                        const float *in = ctx.qf(fast.base + i * S);
                        const V xyw = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, 0, -1));
                        const auto vertex = [&](int32_t k, V w)
                        {
                            const float *q = in + k * 4 * S;
                            _mm_storeu_ps(o, _mm_load_ps(fast.pos + (i + k) * 4));
                            if constexpr (L.fx)
                            {
                                _mm_storeu_ps(o + 4, _mm_loadu_ps(q + 4));
                                _mm_storeu_ps(o + 12, blend(_mm_loadu_ps(q + 12), w, 0x8u));
                            }
                            else
                            {
                                const V uv = _mm_loadu_ps(q + 4);
                                bulk::storeMasked(o + 4, _mm_shuffle_ps(uv, _mm_unpackhi_ps(uv, w), _MM_SHUFFLE(3, 0, 1, 0)), xyw);
                            }
                            _mm_storeu_ps(o + 8, _mm_loadu_ps(q + 8));
                            o += 4 * S;
                        };
                        if (v5 != 0)
                        {
                            const V k2048 = _mm_set1_ps(2048.0f); // vf00.w + 2047
                            vertex(0, k2048);
                            vertex(1, k2048);
                            v9 += 2;
                        }
                        vertex(2, itof(_mm_loadu_ps(in + 8 * S), 4));
                        v7 += room;
                        v9 += 1;
                        v5 = 0;
                        cyc += 68u;
                        ++i;
                        continue;
                    }
                    const uint32_t pass = 31u - static_cast<uint32_t>(std::countl_zero(any));
                    if ((((a & b & c) >> 8 >> pass) & 1u) == 0u)
                        break; // to be clipped
                    // All outside: the far pass and the plane passes store each edge's first vertex before they look.
                    outside = true;
                    if (pass <= 4u)
                    {
                        polygon = i + 2;
                        polygonPass = pass;
                    }
                    if (pass <= 3u)
                        weights = true;
                    v5 = 1;
                    cyc += 36u + kPassCycles[pass];
                    ++i;
                }
                if (i == first)
                    return;
                // What the passes leave: a triangle drawn whole and a short list after it do not write vf19 and vf22.
                if (outside)
                    R(19) = ld(v14 + 5);
                if (polygon >= 0)
                {
                    const V from = _mm_load_ps(fast.pos + polygon * 4), to = _mm_load_ps(fast.pos + polygon * 4 - 8);
                    const auto distance = [&](V v)
                    {
                        if (polygonPass == 4u)
                            return bc(ADD(SUB(vf00, bc(v, 3), 0x1u), bc(R(26), 3), 0x1u), 0);
                        const ClipPlane &pl = kClipPlanes[3u - polygonPass];
                        const V w = ADD(vf00, bc(v, 3), 0x1u), c = bc(v, pl.lane);
                        return bc(ADD(pl.sub ? x.MSUB(R(pl.k), c, w, 0x1u) : x.MADD(R(pl.k), c, w, 0x1u), vf00, 0x1u), 0);
                    };
                    R(22) = x.MSUB(to, distance(from), MUL(from, distance(to), 0xFu), 0xFu);
                    sq(v14 + 6, from, 0xFu);
                }
                if (weights)
                    sq(v14 + 7, vf00, 0xFu);
                v11 = fast.base + (i + 2) * S;
                R(3) = _mm_load_ps(fast.pos + i * 4);
                R(4) = _mm_load_ps(fast.pos + i * 4 + 4);
                R(5) = _mm_load_ps(fast.pos + i * 4 + 8);
                R(18) = R(4);
                R(15) = ld(w16(v11 + S));
                const auto scaled = [&](V v)
                {
                    const V z = ADD(MUL(R(24), bc(v, 3), 0x4u), R(26), 0x4u);
                    return blend(blend(_mm_setzero_ps(), MUL(v, R(24), 0x3u), 0x3u), z, 0x4u);
                };
                R(1) = scaled(R(3));
                R(23) = scaled(R(4));
                R(25) = scaled(R(5));
                clip = 0u;
            };

        L_FE8:
            cyc += 40u;
            set(23, SUB(vf00, vf00, 0x8u), 0x8u);
            clip = 0u;
            set(25, SUB(vf00, vf00, 0x8u), 0x8u);
            v4 = 0;
            set(17, SUB(vf00, vf00, 0xDu), 0xDu);
            R(26) = ld(1021);
            set(17, ADD(vf00, bc(vf00, 3), 0x2u), 0x2u);
            R(3) = ld(v11);
            set(19, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u);
            R(27) = ld(1022);
            set(19, SUB(vf00, vf00, 0xBu), 0xBu);
            R(4) = ld(w16(v11 + S));
            R(5) = ld(w16(v11 + 2 * S));                // 0x1018
            set(26, bc(R(26), 1), 0x1u);            // 0x1020 mr32.x vf26, vf26
            set(24, bc(R(26), 1), 0x1u);            // 0x1028 mr32.x vf24, vf26
            set(24, ld(1022), 0x6u);                // 0x1030 lq.yz vf24
            R(3) = xf(R(3));                        // 0x1018 - 0x1030
            set(27, bc(R(27), 1), 0x1u);            // 0x1038 mr32.x vf27, vf27
            R(4) = xf(R(4));                        // 0x1038 - 0x1050
            {
                // 0x1058 - 0x1070 (xf vf05) with iaddiu vi02, move vf16 / vf18
                v2 = 0xC0;
                R(16) = R(3);
                R(18) = R(4);
                R(5) = xf(R(5));
            }
            setAcc(ADD(vf00, R(26), 0x4u), 0x4u);   // 0x1078
            v9 = 0;
            set(1, MUL(R(3), R(24), 0x3u), 0x3u);   // 0x1080
            v7 = L.list;
            set(1, MADD(R(24), bc(R(3), 3), 0x4u), 0x4u);
            v11 = w16(v11 + 2 * S);
            set(23, MUL(R(4), R(24), 0x3u), 0x3u);  // 0x1090
            v5 = 1;
            set(23, MADD(R(24), bc(R(4), 3), 0x4u), 0x4u);
            sq(v14 + 3, vf00, 0xFu);
            set(25, MUL(R(5), R(24), 0x3u), 0x3u);  // 0x10a0
            sq(v14 + 5, R(17), 0xFu);
            set(25, MADD(R(24), bc(R(5), 3), 0x4u), 0x4u);
            sq(v14 + 1, R(19), 0xFu);
            push(vf00, vf00);                       // 0x10b0
            R(15) = ld(w16(v11 + S));

        L_10B8:
            if (useFast)
                skip();
            if (++guard > kGuard)
                return Result::Rollback;
            cyc += 24u;
            push(R(1), R(3));
            sq(v14 + 4, R(3), 0xFu);
            push(R(23), R(4));
            sq(v14, R(4), 0xFu);
            push(R(25), R(5));
            sq(v14 + 2, R(5), 0xFu);
            v1 = ctx.ilw(v11, 3);                   // 0x10d0
            R(1) = R(23);                           // 0x10d8 move vf01, vf23
            v8 = w16(v14 + 6);
            v3 = v14;
            R(15) = xf(R(15));                      // 0x10d8 - 0x10f0
            cond = v1 != 0;                         // 0x10f0 ibne vi01 -> 0x18d0
            R(23) = ADD(R(25), Z, 0xFu);            // 0x10f8
            v1 = fcand(0xFFFFFFu);
            if (cond)
                goto L_18D0;
            R(16) = ADD(R(3), Z, 0xFu);             // 0x1100 ibeq vi01 -> 0x1810
            cond = v1 == 0;
            v1 = fcor(0x7DF7DFu);                   // 0x1108
            if (cond)
                goto L_1810;
            set(6, ADD(vf00, bc(R(18), 3), 0x2u), 0x2u); // 0x1110 ibne vi01 -> 0x18d0
            cond = v1 != 0;
            set(6, ADD(vf00, bc(R(3), 3), 0x1u), 0x1u);  // 0x1118
            v1 = fcand(0x820820u);
            if (cond)
                goto L_18D0;
            cond = v1 == 0;                         // 0x1120 ibeq vi01 -> 0x1208
            set(20, SUB(R(18), bc(R(16), 3), 0x8u), 0x8u); // 0x1128
            R(17) = ld(w16(v8 - 1));
            if (cond)
                goto L_1208;
            push(vf00, vf00);                       // 0x1130
            v4 = v8;

        L_1138: // near pass
            if (++guard > kGuard)
                return Result::Rollback;
            cyc += 26u;
            set(7, subF(R(6), bc(R(27), 3), 0x3u), 0x3u);
            R(8) = ld(w16(v3 + 2));
            set(6, ADD(vf00, bc(R(6), 1), 0x1u), 0x1u); // 0x1140
            R(19) = ld(w16(v3 + 1));
            set(9, MUL(R(18), R(24), 0x3u), 0x3u);  // 0x1148
            v3 = w16(v3 + 2);
            setAcc(ADD(vf00, R(26), 0x4u), 0x4u);   // 0x1150
            Q = vdiv(1.0f, lane(R(20), 3));
            set(6, ADD(vf00, bc(R(8), 3), 0x2u), 0x2u); // 0x1158
            v1 = fmand(v2);
            set(9, MADD(R(24), bc(R(18), 3), 0x4u), 0x4u); // 0x1160 ibeq vi01, vi02 -> 0x11e8
            cond = v1 == v2;
            {
                const V a = MUL(R(16), bc(R(7), 1), 0xFu); // 0x1168 mulay ACC | move vf16, vf18
                R(16) = R(18);
                acc = a;
            }
            if (cond)
                goto L_11E8;
            R(22) = MSUB(R(18), bc(R(7), 0), 0xFu); // 0x1170 ibeq vi01 -> 0x11d8
            cond = v1 == 0;
            acc = MUL(R(17), bc(R(7), 1), 0xFu);    // 0x1178
            if (cond)
                goto L_11D8;
            R(21) = MSUB(R(19), bc(R(7), 0), 0xFu); // 0x1180
            set(22, MUL(R(22), qv(), 0xBu), 0xBu);  // 0x1190
            set(20, SUB(vf00, bc(R(27), 3), 0x4u), 0x4u); // 0x1198
            R(21) = MUL(R(21), qv(), 0xFu);         // 0x11a0
            v2 = 0x40;
            set(20, MUL(R(22), R(24), 0x3u), 0x3u); // 0x11b0
            sq(v8, R(22), 0xFu);
            v8 = w16(v8 + 1);
            sq(v8, R(21), 0xFu);                    // 0x11c0
            v8 = w16(v8 + 1);
            cond = v1 == v2;                        // 0x11c8 ibeq vi01, vi02 -> 0x11e8
            push(R(20), R(22));                     // 0x11d0
            v2 = 0xC0;
            if (cond)
                goto L_11E8;
        L_11D8:
            sq(v8, R(18), 0xFu);
            v8 = w16(v8 + 1);
            push(R(9), R(18));                      // 0x11e0
            sq(v8, R(19), 0xFu);
            v8 = w16(v8 + 1);
        L_11E8:
            R(18) = ADD(R(8), Z, 0xFu);             // ibne vi03, vi04 -> 0x1138
            cond = v3 != v4;
            set(20, SUB(R(8), bc(R(16), 3), 0x8u), 0x8u); // 0x11f0
            R(17) = R(19);
            if (cond)
                goto L_1138;
            cond = v8 == v4;                        // 0x11f8 ibeq vi08, vi04 -> 0x18d0
            R(16) = ld(w16(v8 - 2));                // 0x1200
            if (cond)
                goto L_18D0;

        L_1208: // far pass
            cyc += 10u;
            v1 = fcand(0x7DF7DFu);
            cond = v1 == 0;                         // 0x1210 ibeq vi01 -> 0x16e8
            set(6, SUB(vf00, bc(R(18), 3), 0x2u), 0x2u); // 0x1218
            v1 = fcor(0xBEFBEFu);
            if (cond)
                goto L_16E8;
            set(6, SUB(vf00, bc(R(16), 3), 0x1u), 0x1u); // 0x1220 ibne vi01 -> 0x18d0
            cond = v1 != 0;
            v1 = fcand(0x410410u);                  // 0x1228
            if (cond)
                goto L_18D0;
            cond = v1 == 0;                         // 0x1230 ibeq vi01 -> 0x1300
            R(17) = ld(w16(v8 - 1));                // 0x1238
            if (cond)
            {
                p = 0;
                goto L_PLANE;
            }
            set(20, SUB(R(6), bc(R(6), 0), 0x2u), 0x2u); // 0x1240
            v4 = v8;
        L_1248:
            if (++guard > kGuard)
                return Result::Rollback;
            cyc += 22u;
            set(7, addF(R(6), bc(R(26), 3), 0x3u), 0x3u);
            R(8) = ld(w16(v3 + 2));
            R(22) = ADD(R(16), Z, 0xFu);            // 0x1250
            R(19) = ld(w16(v3 + 1));
            R(16) = ADD(R(18), Z, 0xFu);            // 0x1258
            v3 = w16(v3 + 2);
            set(6, ADD(vf00, bc(R(6), 1), 0x1u), 0x1u); // 0x1260
            Q = vdiv(1.0f, lane(R(20), 1));
            set(6, SUB(vf00, bc(R(8), 3), 0x2u), 0x2u); // 0x1268
            v1 = fmand(v2);
            acc = MUL(R(22), bc(R(7), 1), 0xFu);    // 0x1270 ibeq vi01, vi02 -> 0x12d8
            cond = v1 == v2;
            {
                const V old = R(22);                // 0x1278 msubx vf22 | sq vf22, 0(vi08)
                R(22) = MSUB(R(16), bc(R(7), 0), 0xFu);
                sq(v8, old, 0xFu);
            }
            if (cond)
                goto L_12D8;
            acc = MUL(R(17), bc(R(7), 1), 0xFu);    // 0x1280
            sq(w16(v8 + 1), R(17), 0xFu);
            R(21) = MSUB(R(19), bc(R(7), 0), 0xFu); // 0x1288 ibeq vi01 -> 0x12d8
            cond = v1 == 0;
            v8 = w16(v8 + 2);                       // 0x1290
            if (cond)
                goto L_12D8;
            v2 = 0x40;                              // 0x1298
            R(22) = MUL(R(22), qv(), 0xFu);         // 0x12a0
            R(21) = MUL(R(21), qv(), 0xFu);         // 0x12a8
            cond = v1 == v2;                        // 0x12b0 ibeq vi01, vi02 -> 0x12c8
            v2 = 0xC0;                              // 0x12b8
            if (!cond)
                v8 = w16(v8 - 2);                   // 0x12c0
            sq(v8, R(22), 0xFu);                    // 0x12c8
            v8 = w16(v8 + 1);
            sq(v8, R(21), 0xFu);                    // 0x12d0
            v8 = w16(v8 + 1);
        L_12D8:
            R(18) = ADD(R(8), Z, 0xFu);             // ibne vi03, vi04 -> 0x1248
            cond = v3 != v4;
            set(20, SUB(R(6), bc(R(6), 0), 0x2u), 0x2u); // 0x12e0
            R(17) = R(19);
            if (cond)
                goto L_1248;
            R(16) = ld(w16(v8 - 2));                // 0x12e8
            if (v8 == v4)                           // 0x12f0 ibeq vi08, vi04 -> 0x18d0
                goto L_18D0;
            p = 0;

        L_PLANE: // 0x1300 + 0x100 * p
        {
            cyc += 10u;
            const ClipPlane &pl = kClipPlanes[p];
            auto dmac = [&](V k, V v, uint32_t m) { return pl.sub ? MSUB(k, v, m) : MADD(k, v, m); };
            setAcc(ADD(vf00, bc(R(18), 3), 0x2u), 0x2u);
            v1 = fcand(pl.candA);
            set(6, dmac(R(pl.k), bc(R(18), pl.lane), 0x2u), 0x2u); // +08 ibeq vi01 -> 0x16e8
            cond = v1 == 0;
            setAcc(ADD(vf00, bc(R(16), 3), 0x1u), 0x1u); // +10
            v1 = fcor(pl.corB);
            if (cond)
                goto L_16E8;
            set(6, dmac(R(pl.k), bc(R(16), pl.lane), 0x1u), 0x1u); // +18 ibne vi01 -> 0x18d0
            cond = v1 != 0;
            v1 = fcand(pl.candC);                   // +20
            if (cond)
                goto L_18D0;
            cond = v1 == 0;                         // +28 ibeq vi01 -> next pass (0x16e8 after the last)
            R(17) = ld(w16(v8 - 1));                // +30
            if (cond)
            {
                if (p == 3u)
                    goto L_16E8;
                ++p;
                goto L_PLANE;
            }
            set(20, SUB(R(6), bc(R(6), 0), 0x2u), 0x2u); // +38
            v4 = v8;
            for (;;)
            {
                if (++guard > kGuard)
                    return Result::Rollback;
                cyc += 22u;
                set(7, addF(R(6), vf00, 0x3u), 0x3u); // +40
                R(8) = ld(w16(v3 + 2));
                R(22) = ADD(R(16), Z, 0xFu);        // +48
                R(19) = ld(w16(v3 + 1));
                R(16) = ADD(R(18), Z, 0xFu);        // +50
                v3 = w16(v3 + 2);
                set(6, ADD(vf00, bc(R(6), 1), 0x1u), 0x1u); // +58
                Q = vdiv(1.0f, lane(R(20), 1));
                setAcc(ADD(vf00, bc(R(8), 3), 0x2u), 0x2u); // +60
                v1 = fmand(v2);
                set(6, dmac(R(pl.k), bc(R(8), pl.lane), 0x2u), 0x2u); // +68
                sq(v8, R(22), 0xFu);
                acc = MUL(R(22), bc(R(7), 1), 0xFu); // +70 ibeq vi01, vi02 -> +d8
                cond = v1 == v2;
                R(22) = MSUB(R(16), bc(R(7), 0), 0xFu); // +78
                sq(w16(v8 + 1), R(17), 0xFu);
                if (!cond)
                {
                    acc = MUL(R(17), bc(R(7), 1), 0xFu); // +80 ibeq vi01 -> +d8
                    cond = v1 == 0;
                    R(21) = MSUB(R(19), bc(R(7), 0), 0xFu); // +88
                    v8 = w16(v8 + 2);
                    if (!cond)
                    {
                        v2 = 0x40;                  // +98
                        R(22) = MUL(R(22), qv(), 0xFu);
                        R(21) = MUL(R(21), qv(), 0xFu);
                        cond = v1 == v2;            // +b0 ibeq vi01, vi02 -> +c8
                        v2 = 0xC0;
                        if (!cond)
                            v8 = w16(v8 - 2);       // +c0
                        sq(v8, R(22), 0xFu);        // +c8
                        v8 = w16(v8 + 1);
                        sq(v8, R(21), 0xFu);        // +d0
                        v8 = w16(v8 + 1);
                    }
                }
                R(18) = ADD(R(8), Z, 0xFu);         // +d8 ibne vi03, vi04 -> +40
                cond = v3 != v4;
                set(20, SUB(R(6), bc(R(6), 0), 0x2u), 0x2u); // +e0
                R(17) = R(19);
                if (!cond)
                    break;
            }
            if (p == 3u)
                goto L_16E8;
            R(16) = ld(w16(v8 - 2));                // +e8
            if (v8 == v4)                           // +f0 ibeq vi08, vi04 -> 0x18d0
                goto L_18D0;
            ++p;
            goto L_PLANE;
        }

        L_16E8: // emit the clipped polygon
            cyc += 4u;
            I = 2047.0f;
            set(1, ADD(vf00, iv(), 0x8u), 0x8u);    // 0x16f0 ibeq vi08, vi04 -> 0x18d0
            if (v8 == v4)
                goto L_18D0;
            if constexpr (L.fx)
            {
                // litFX 0x1c38 - 0x1d60: uv, colour and normal of the corner vertices, weighted
                cyc += 20u;
                R(8) = ld(w16(v11 - 7));                // 0x1c38
                set(3, ld(v4), 0xBu);                   // lqi.xyw vf03
                v4 = w16(v4 + 1);
                set(21, ld(v4), 0xEu);                  // lqi.yzw vf21
                v4 = w16(v4 + 1);
                R(12) = ld(w16(v11 - 6));
                R(9) = ld(w16(v11 - 3));
                R(13) = ld(w16(v11 - 2));
                set(17, ld(w16(v11 - 5)), 0x7u);
                set(6, vmax(R(31), R(31)), 0x4u);       // 0x1c70
                R(10) = ld(w16(v11 + 1));
                set(3, vmax(R(31), R(31)), 0x4u);
                R(14) = ld(w16(v11 + 2));
                set(18, ld(w16(v11 - 1)), 0x7u);
                v8 = w16(v8 - 1);
                set(20, ld(v8), 0xEu);                  // 0x1c88 lqd.yzw vf20
                set(19, ld(w16(v11 + 3)), 0x7u);
                v8 = w16(v8 - 1);
                set(6, ld(v8), 0xBu);                   // 0x1c98 lqd.xyw vf06
                set(7, ld(v11), 0x8u);
                const auto corner = [&](V w)
                {
                    const V wy = bc(w, 1), wz = bc(w, 2), ww = bc(w, 3);
                    acc = MUL(R(8), wy, 0xFu);
                    acc = MADD(R(9), wz, 0xFu);
                    R(11) = MADD(R(10), ww, 0xFu);
                    acc = MUL(R(12), wy, 0xFu);
                    acc = MADD(R(13), wz, 0xFu);
                    R(16) = MADD(R(14), ww, 0xFu);
                    setAcc(MUL(R(17), wy, 0x7u), 0x7u);
                    setAcc(MADD(R(18), wz, 0x7u), 0x7u);
                };
                corner(R(21));                          // 0x1c80 - 0x1cb8
                set(7, MADD(R(19), bc(R(21), 3), 0x7u), 0x7u); // 0x1cc0
                v7 = w16(v7 + 4);
                sq(w16(v7 - 1), R(1), 0x8u);
                sq(w16(v7 - 4), R(3), 0xFu);
                v1 = w16(v8 - v4);
                for (;;)
                {
                    if (++guard > kGuard)
                        return Result::Rollback;
                    cyc += 18u;
                    sq(v7, R(3), 0xFu);                 // 0x1cc8
                    set(3, ld(v4), 0xBu);
                    v4 = w16(v4 + 1);
                    sq(w16(v7 + 1), R(11), 0xFu);       // 0x1cd8
                    sq(w16(v7 + 2), R(16), 0xFu);
                    const V w20 = R(20);
                    R(21) = ld(v4);                     // 0x1ce8 lqi.xyzw vf21
                    v4 = w16(v4 + 1);
                    sq(w16(v7 + 3), R(7), 0xFu);        // 0x1cf0
                    v7 = w16(v7 + 4);
                    corner(w20);
                    cond = v1 < 0;                      // 0x1cf8 ibltz vi01 -> 0x1d58
                    v9 = w16(v9 + 1);
                    if (cond)
                        break;
                    set(7, MADD(R(19), bc(w20, 3), 0x7u), 0x7u); // 0x1d08
                    v1 = w16(v8 - v4);
                    sq(v7, R(6), 0xFu);                 // 0x1d10
                    v8 = w16(v8 - 1);
                    R(20) = ld(v8);                     // 0x1d18 lqd.xyzw vf20
                    sq(w16(v7 + 1), R(11), 0xFu);       // 0x1d20
                    sq(w16(v7 + 2), R(16), 0xFu);
                    v8 = w16(v8 - 1);
                    set(6, ld(v8), 0xBu);               // 0x1d30 lqd.xyw vf06
                    sq(w16(v7 + 3), R(7), 0xFu);
                    v7 = w16(v7 + 4);
                    corner(R(21));
                    v9 = w16(v9 + 1);
                    cond = v1 >= 0;                     // 0x1d48 ibgez vi01 -> 0x1cc8
                    set(7, MADD(R(19), bc(R(21), 3), 0x7u), 0x7u); // 0x1d50
                    v1 = w16(v8 - v4);
                    if (!cond)
                        break;
                }
                v9 = w16(v9 + 1);                       // 0x1d58 b 0x1e58 | 0x1d60
                goto L_18D0;
            }
            cyc += 16u;
            set(3, ld(v4), 0xBu);                   // 0x1700 lqi.xyw vf03
            v4 = w16(v4 + 1);
            set(14, ld(v4), 0xEu);                  // 0x1708 lqi.yzw vf14
            v4 = w16(v4 + 1);
            set(8, ld(w16(v11 - 2 * S + 1)), 0x3u);
            set(9, ld(w16(v11 - S + 1)), 0x3u);
            R(11) = ld(w16(v11 - 2 * S + 2));
            set(3, vmax(R(31), R(31)), 0x4u);       // 0x1728
            R(12) = ld(w16(v11 - S + 2));
            set(10, ld(w16(v11 + 1)), 0x3u);        // 0x1730
            set(6, vmax(R(31), R(31)), 0x4u);       // 0x1738
            v7 = w16(v7 + S);
            setAcc(MUL(R(8), bc(R(14), 1), 0x3u), 0x3u); // 0x1740
            R(13) = ld(w16(v11 + 2));
            setAcc(MADD(R(9), bc(R(14), 2), 0x3u), 0x3u); // 0x1748
            sq(w16(v7 - S), R(3), 0xFu);
            set(7, MADD(R(10), bc(R(14), 3), 0x3u), 0x3u); // 0x1750
            v8 = w16(v8 - 1);
            set(16, ld(v8), 0xEu);
            acc = MUL(R(11), bc(R(14), 1), 0xFu);   // 0x1758
            v8 = w16(v8 - 1);
            set(6, ld(v8), 0xBu);
            acc = MADD(R(12), bc(R(14), 2), 0xFu);  // 0x1760
            sq(w16(v7 - S + 1), R(1), 0x8u);
            R(14) = MADD(R(13), bc(R(14), 3), 0xFu); // 0x1768
            set(7, ld(v11), 0x8u);
            for (;;)
            {
                if (++guard > kGuard)
                    return Result::Rollback;
                cyc += 18u;
                v1 = w16(v8 - v4);                  // 0x1770
                sq(v7, R(3), 0xFu);                 // 0x1778
                set(3, ld(v4), 0xBu);               // 0x1780
                v4 = w16(v4 + 1);
                setAcc(MUL(R(8), bc(R(16), 1), 0x3u), 0x3u); // 0x1788
                sq(w16(v7 + 1), R(7), 0xBu);
                setAcc(MADD(R(9), bc(R(16), 2), 0x3u), 0x3u); // 0x1790
                sq(w16(v7 + 2), R(14), 0xFu);
                set(7, MADD(R(10), bc(R(16), 3), 0x3u), 0x3u); // 0x1798
                set(17, ld(v4), 0xEu);
                v4 = w16(v4 + 1);
                acc = MUL(R(11), bc(R(16), 1), 0xFu); // 0x17a0
                v7 = w16(v7 + S);
                acc = MADD(R(12), bc(R(16), 2), 0xFu); // 0x17a8 ibltz vi01 -> 0x1800
                cond = v1 < 0;
                R(18) = MADD(R(13), bc(R(16), 3), 0xFu); // 0x17b0
                v9 = w16(v9 + 1);
                if (cond)
                    break;
                v1 = w16(v8 - v4);                  // 0x17b8
                v8 = w16(v8 - 1);                   // 0x17c0 lqd.yzw vf16
                set(16, ld(v8), 0xEu);
                sq(v7, R(6), 0xFu);                 // 0x17c8
                setAcc(MUL(R(8), bc(R(17), 1), 0x3u), 0x3u); // 0x17d0
                sq(w16(v7 + 1), R(7), 0xBu);
                setAcc(MADD(R(9), bc(R(17), 2), 0x3u), 0x3u); // 0x17d8
                sq(w16(v7 + 2), R(18), 0xFu);
                set(7, MADD(R(10), bc(R(17), 3), 0x3u), 0x3u); // 0x17e0
                v7 = w16(v7 + S);
                acc = MUL(R(11), bc(R(17), 1), 0xFu); // 0x17e8
                v8 = w16(v8 - 1);
                set(6, ld(v8), 0xBu);
                acc = MADD(R(12), bc(R(17), 2), 0xFu); // 0x17f0 ibgez vi01 -> 0x1770
                cond = v1 >= 0;
                R(14) = MADD(R(13), bc(R(17), 3), 0xFu); // 0x17f8
                v9 = w16(v9 + 1);
                if (!cond)
                    break;
            }
            v9 = w16(v9 + 1);                       // 0x1800 b 0x18d0 | 0x1808
            goto L_18D0;

        L_1810: // all inside
            cyc += 32u;
            I = 2047.0f;
            set(1, ADD(vf00, iv(), 0x8u), 0x8u);    // 0x1818 ibeq vi05 -> 0x1890
            cond = v5 == 0;
            v9 = w16(v9 + 1);
            if (cond)
                goto L_1890;
            if constexpr (L.fx)
            {
                R(10) = ld(w16(v11 - 7));               // 0x1d80
                R(9) = ld(w16(v11 - 6));
                R(7) = ld(w16(v11 - 3));
                R(6) = ld(w16(v11 - 2));
                set(11, ld(w16(v11 - 5)), 0x7u);
                set(11, vmax(R(1), R(1)), 0x8u);
                set(8, ld(w16(v11 - 1)), 0x7u);
                set(8, vmax(R(1), R(1)), 0x8u);
                sq(v7, R(3), 0xFu);
                sq(w16(v7 + 1), R(10), 0xFu);
                sq(w16(v7 + 2), R(9), 0xFu);
                sq(w16(v7 + 3), R(11), 0xFu);
                sq(w16(v7 + 4), R(4), 0xFu);
                sq(w16(v7 + 5), R(7), 0xFu);
                sq(w16(v7 + 6), R(6), 0xFu);
                sq(w16(v7 + 7), R(8), 0xFu);
                v7 = w16(v7 + 8);
                v9 = w16(v9 + 2);
                v5 = 0;
                goto L_1890;
            }
            R(9) = ld(w16(v11 - 2 * S + 2));                // 0x1828
            set(7, ld(w16(v11 - 2 * S + 1)), 0x3u);
            set(7, vmax(R(1), R(1)), 0x8u);         // 0x1838
            set(6, ld(w16(v11 - S + 1)), 0x3u);
            R(8) = ld(w16(v11 - S + 2));                // 0x1840
            set(6, vmax(R(1), R(1)), 0x8u);         // 0x1848
            sq(w16(v7 + 2), R(9), 0xFu);
            v9 = w16(v9 + 2);
            sq(w16(v7 + 1), R(7), 0xBu);
            sq(w16(v7 + S + 2), R(8), 0xFu);
            sq(w16(v7 + S + 1), R(6), 0xBu);
            sq(w16(v7 + S), R(4), 0xFu);
            sq(v7, R(3), 0xFu);
            v7 = w16(v7 + 2 * S);
            v5 = 0;
        L_1890:
            set(1, ld(v11), 0x8u);
            if constexpr (L.fx)
            {
                R(7) = ld(w16(v11 + 1));                // 0x1e10
                R(6) = ld(w16(v11 + 2));
                set(3, ld(w16(v11 + 3)), 0x7u);
                sq(v7, R(5), 0xFu);
                set(3, itof(R(1), 4), 0x8u);            // 0x1e30
                sq(w16(v7 + 1), R(7), 0xFu);
                sq(w16(v7 + 2), R(6), 0xFu);
                v7 = w16(v7 + 4);
                set(25, MUL(R(24), bc(R(15), 3), 0x4u), 0x4u); // 0x1e50 (delay slot of b 0x1e60)
                sq(w16(v7 - 1), R(3), 0xFu);
                goto L_18D8;
            }
            R(6) = ld(w16(v11 + 2));
            set(3, ld(w16(v11 + 1)), 0x3u);
            set(3, itof(R(1), 4), 0x8u);            // 0x18a8
            sq(v7, R(5), 0xFu);
            v7 = w16(v7 + S);
            sq(w16(v7 - S + 2), R(6), 0xFu);
            set(25, MUL(R(24), bc(R(15), 3), 0x4u), 0x4u); // 0x18c8 (delay slot of b 0x18d8)
            sq(w16(v7 - S + 1), R(3), 0xBu);
            goto L_18D8;

        L_18D0:
            set(25, MUL(R(24), bc(R(15), 3), 0x4u), 0x4u);
            v5 = 1;
        L_18D8:
            cyc += 12u;
            R(3) = ADD(R(4), Z, 0xFu);
            v1 = w16(v7 - L.listEnd);
            R(4) = ADD(R(5), Z, 0xFu);              // 0x18e0
            v11 = w16(v11 + S);
            set(25, MUL(R(15), R(24), 0x3u), 0x3u); // 0x18e8 ibgez vi01 -> 0x1908
            cond = v1 >= 0;
            R(5) = ADD(R(15), Z, 0xFu);             // 0x18f0
            R(15) = ld(w16(v11 + S));
            if (!cond)
            {
                set(25, ADD(R(25), R(26), 0x4u), 0x4u); // 0x18f8 ibne vi11, vi10 -> 0x10b8
                cond = v11 != v10;
                push(vf00, vf00);                   // 0x1900
                R(18) = R(4);
                if (cond)
                    goto L_10B8;
            }
            // 0x1908: flush the output list
            v5 = w16(v9 - 3);
            set(1, ld(1018), 0xEu);
            cond = v5 < 0;                          // 0x1920 ibltz vi05 -> 0x25d8
            v1 = L.list;
            if (cond)
                goto L_END;
            v8 = returnPc / 8;                    // 0x1930 bal vi08, 0x25f8
            v15 = v12;                              // 0x1938
            if constexpr (L.fx)
            {
                // 0x2ca8 - 0x2ef0: projection of the list [vi01, vi07) into a GIF packet at vi14 (colour and position at
                // vi12 too), xgkick 0x3c3 and vi14
                cyc += 24u;
                v2 = w16(0x8000);
                v9 = w16(v9 | v2);
                set(3, ld(1014), 0xCu);                 // 0x2cc0
                R(7) = ld(v1);
                I = 255.0f;
                acc = ADD(R(2), Z, 0xFu);               // 0x2cd8
                set(4, ld(w16(v1 + 1)), 0x3u);
                setAcc(MSUB(R(3), bc(R(3), 2), 0x8u), 0x8u); // 0x2ce0
                set(4, ld(w16(v1 + 3)), 0x8u);
                {
                    const float den = lane(R(7), 3);    // 0x2ce8: div reads vf07.w before the maddz.w
                    set(7, MADD(R(7), bc(R(3), 2), 0x8u), 0x8u);
                    Q = vdiv(1.0f, den);
                }
                R(9) = ld(w16(v1 + 4));
                R(5) = ld(w16(v1 + 2));
                set(10, ld(w16(v1 + 5)), 0x3u);         // 0x2d00
                set(7, vmin(R(7), iv()), 0x8u);
                set(11, ld(w16(v1 + 7)), 0x8u);
                set(4, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2d10
                R(12) = ld(w16(v1 + 6));
                v2 = v1;
                set(13, MADD(R(9), bc(R(3), 2), 0x8u), 0x8u); // 0x2d20
                v3 = w16(v14 + 1);
                set(6, vmax(R(7), R(2)), 0x8u);         // 0x2d28
                v4 = w16(v12 + 1);
                set(8, MUL(R(4), qv(), 0x7u), 0x7u);    // 0x2d30
                ctx.isw(v14, v9, 0x1u);
                set(7, MADD(R(7), qv(), 0x7u), 0x7u);   // 0x2d38
                sq(v14, R(1), 0xEu);
                const auto both = [&](int32_t o, V v)
                {
                    sq(w16(v4 + o), v, 0xFu);
                    sq(w16(v3 + o), v, 0xFu);
                };
                for (;;)
                {
                    if (++guard > kGuard)
                        return Result::Rollback;
                    cyc += 32u;
                    R(15) = ftoi(R(5), 0);              // 0x2d40
                    Q = vdiv(1.0f, lane(R(9), 3));
                    set(7, ADD(R(6), R(4), 0x8u), 0x8u);
                    R(14) = ld(w16(v2 + 8));
                    sq(v3, R(8), 0x7u);                 // 0x2d50
                    set(9, vmin(R(13), iv()), 0x8u);
                    v5 = w16(v2 + 4);
                    set(10, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2d60
                    both(1, R(15));
                    R(7) = ftoi(R(7), 4);               // 0x2d68
                    set(11, ld(w16(v2 + 9)), 0x3u);
                    set(3, ld(w16(v2 + 11)), 0x8u);
                    set(1, vmax(R(9), R(2)), 0x8u);     // 0x2d80
                    R(15) = ld(w16(v2 + 10));
                    set(6, MUL(R(10), qv(), 0x7u), 0x7u); // 0x2d88
                    both(2, R(7));
                    set(8, MADD(R(14), bc(R(3), 2), 0x8u), 0x8u); // 0x2d90 ibeq vi05, vi07 -> 0x2ed0
                    set(4, MADD(R(9), qv(), 0x7u), 0x7u); // 0x2d98
                    if (v5 == v7)
                        break;
                    R(16) = ftoi(R(12), 0);             // 0x2da0
                    Q = vdiv(1.0f, lane(R(14), 3));
                    set(4, ADD(R(1), R(11), 0x8u), 0x8u);
                    sq(w16(v3 + 3), R(6), 0x7u);
                    R(9) = ld(w16(v5 + 8));             // 0x2db0
                    v2 = w16(v5 + 4);
                    set(11, vmin(R(8), iv()), 0x8u);    // 0x2dc0
                    both(4, R(16));
                    R(4) = ftoi(R(4), 4);               // 0x2dc8
                    set(8, ld(w16(v5 + 9)), 0x3u);
                    set(11, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2dd8
                    set(10, ld(w16(v5 + 11)), 0x8u);
                    set(6, vmax(R(11), R(2)), 0x8u);    // 0x2de0
                    R(16) = ld(w16(v5 + 10));
                    set(1, MADD(R(14), qv(), 0x7u), 0x7u); // 0x2de8
                    both(5, R(4));
                    set(13, MADD(R(9), bc(R(3), 2), 0x8u), 0x8u); // 0x2df0 ibeq vi02, vi07 -> 0x2ed0
                    set(7, MUL(R(11), qv(), 0x7u), 0x7u); // 0x2df8
                    if (v2 == v7)
                        break;
                    R(19) = ftoi(R(15), 0);             // 0x2e00
                    R(14) = ld(w16(v2 + 8));
                    set(1, ADD(R(6), R(3), 0x8u), 0x8u); // 0x2e08
                    Q = vdiv(1.0f, lane(R(9), 3));
                    v5 = w16(v2 + 4);
                    R(5) = ld(w16(v2 + 10));            // 0x2e18
                    set(9, vmin(R(13), iv()), 0x8u);
                    both(7, R(19));
                    R(1) = ftoi(R(1), 4);               // 0x2e28
                    set(8, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2e30
                    set(4, ld(w16(v2 + 11)), 0x8u);
                    set(17, ld(w16(v2 + 9)), 0x3u);
                    sq(w16(v3 + 6), R(7), 0x7u);        // 0x2e40
                    set(7, MADD(R(14), bc(R(3), 2), 0x8u), 0x8u);
                    set(18, vmax(R(9), R(2)), 0x8u);    // 0x2e48
                    both(8, R(1));
                    set(6, MUL(R(8), qv(), 0x7u), 0x7u); // 0x2e50 ibeq vi05, vi07 -> 0x2ed0
                    set(19, MADD(R(9), qv(), 0x7u), 0x7u); // 0x2e58
                    if (v5 == v7)
                        break;
                    Q = vdiv(1.0f, lane(R(14), 3));     // 0x2e60
                    R(12) = ftoi(R(16), 0);
                    R(9) = ld(w16(v5 + 8));
                    set(19, ADD(R(18), R(10), 0x8u), 0x8u); // 0x2e70
                    sq(w16(v3 + 9), R(6), 0x7u);
                    v2 = w16(v5 + 4);
                    set(7, vmin(R(7), iv()), 0x8u);     // 0x2e88
                    both(10, R(12));
                    R(19) = ftoi(R(19), 4);             // 0x2e90
                    R(12) = ld(w16(v5 + 10));
                    set(17, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2ea0
                    set(11, ld(w16(v5 + 11)), 0x8u);
                    set(10, ld(w16(v5 + 9)), 0x3u);
                    set(6, vmax(R(7), R(2)), 0x8u);     // 0x2eb0
                    both(11, R(19));
                    v3 = w16(v3 + 12);                  // 0x2e78
                    set(13, MADD(R(9), bc(R(3), 2), 0x8u), 0x8u); // 0x2eb8
                    set(8, MUL(R(17), qv(), 0x7u), 0x7u); // 0x2ec0 ibne vi02, vi07 -> 0x2d40
                    set(7, MADD(R(14), qv(), 0x7u), 0x7u); // 0x2ec8
                    v4 = w16(v4 + 12);
                    if (v2 == v7)
                        break;
                }
                if (!ctx.kick(L.context) || !ctx.kick(v14)) // 0x2ed0 - 0x2ef0
                    return Result::Rollback;
                cyc += 2u * (1u + 3u * static_cast<uint64_t>(static_cast<uint16_t>(v9) & 0x7FFFu));
                // 0x1ec8: rotate the buffers, bal vi08, 0x2ef8: the extra pass of 969.w over the same list
                v2 = ctx.ilw(969, 3);
                v12 = v13;
                v13 = v14;
                v14 = v15;
                v8 = 0x1EF0 / 8;
                set(1, ld(967), 0xEu);
                const uint32_t pass = static_cast<uint32_t>(static_cast<uint16_t>(v2)) * 8u;
                if (pass != 0x2F08u && !runFxPasses(x, pass))
                    return Result::Rollback;
                if (v11 == v10)                         // 0x1ef0 ibeq vi11, vi10 -> 0x2c88
                    goto L_END;
                v11 = w16(v11 - 2 * S);                 // 0x1f00 b 0x1520 | 0x1f08
                goto L_FE8;
            }
            {
                // 0x25f8 - 0x27c0: projection of the list [vi01, vi07) into a GIF packet at vi14, xgkick
                cyc += 24u;
                v2 = w16(0x8000);
                v9 = w16(v9 | v2);
                int32_t done = 0; // vertices projected four at a time; 4 to 7 are left, for the registers
                const int32_t listed = v9 & 0x7FFF;
                if (useFast && listed >= 8 && v7 - v1 == listed * S && v1 >= 0 && v14 >= 0 && v14 + 1 + 3 * listed <= v1 &&
                    bulk::contiguous(ctx, v1, listed * S))
                {
                    const V fogK = ld(1014);
                    const V base = ADD(R(2), Z, 0xFu);
                    const V a = blend(base, x.MSUB(fogK, bc(fogK, 2), base, 0x8u), 0x8u);
                    if (bulk::inRange(a, 0xFu, -20, 60) && bulk::inRange(fogK, 0xCu, -60, 60) && bulk::inRange(R(2), 0x8u, -60, 60))
                    {
                        done = (listed - 4) & ~3;
                        ctx.willWrite(v14 + 1, 3 * done);
                        if (!clipProjectLoop<L.stride>(ctx.qf(v1), ctx.qf(v14 + 1), done, R(2), a, bc(fogK, 2)))
                        {
                            ctx.bulkFailed = true;
                            return Result::Rollback;
                        }
                        v1 += done * S;
                        cyc += 8u * static_cast<uint32_t>(done);
                    }
                }
                acc = ADD(R(2), Z, 0xFu);           // 0x2610
                set(3, ld(1014), 0xCu);
                R(7) = ld(v1);
                setAcc(MSUB(R(3), bc(R(3), 2), 0x8u), 0x8u); // 0x2620
                set(4, ld(w16(v1 + 1)), 0xBu);
                {
                    const float den = lane(R(7), 3); // 0x2628: div reads vf07.w before the maddz.w
                    set(7, MADD(R(7), bc(R(3), 2), 0x8u), 0x8u);
                    Q = vdiv(1.0f, den);
                }
                R(9) = ld(w16(v1 + S));
                set(10, ld(w16(v1 + S + 1)), 0xBu);
                set(4, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2640
                I = 255.0f;
                set(7, vmin(R(7), iv()), 0x8u);     // 0x2648
                R(5) = ld(w16(v1 + 2));
                set(13, MADD(R(9), bc(R(3), 2), 0x8u), 0x8u); // 0x2650
                R(12) = ld(w16(v1 + S + 2));
                set(11, vmax(R(10), R(10)), 0x8u);  // 0x2658
                v2 = v1;
                set(7, MADD(R(7), qv(), 0x7u), 0x7u); // 0x2660
                v3 = w16(v14 + 1 + 3 * done);
                set(6, vmax(R(7), R(2)), 0x8u);     // 0x2668
                ctx.isw(v14, v9, 0x1u);
                set(8, MUL(R(4), qv(), 0x7u), 0x7u); // 0x2670
                sq(v14, R(1), 0xEu);
                for (;;)
                {
                    if (++guard > kGuard)
                        return Result::Rollback;
                    cyc += 32u;
                    R(16) = ftoi(R(5), 0);          // 0x2678
                    Q = vdiv(1.0f, lane(R(9), 3));
                    set(7, ADD(R(6), R(4), 0x8u), 0x8u); // 0x2680
                    R(14) = ld(w16(v2 + 2 * S));
                    set(9, vmin(R(13), iv()), 0x8u); // 0x2688
                    set(15, ld(w16(v2 + 2 * S + 1)), 0xBu);
                    set(10, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2690
                    sq(v3, R(8), 0x7u);
                    sq(w16(v3 + 1), R(16), 0xFu);   // 0x2698
                    R(7) = ftoi(R(7), 4);           // 0x26a0
                    v4 = w16(v2 + S);
                    set(1, vmax(R(9), R(2)), 0x8u); // 0x26a8
                    set(3, R(15), 0x8u);
                    set(6, MUL(R(10), qv(), 0x7u), 0x7u); // 0x26b0
                    R(16) = ld(w16(v2 + 2 * S + 2));
                    set(8, MADD(R(14), bc(R(3), 2), 0x8u), 0x8u); // 0x26b8 ibeq vi04, vi07 -> 0x27b8
                    cond = v4 == v7;
                    set(4, MADD(R(9), qv(), 0x7u), 0x7u); // 0x26c0
                    sq(w16(v3 + 2), R(7), 0xFu);
                    if (cond)
                        break;
                    R(18) = ftoi(R(12), 0);         // 0x26c8
                    Q = vdiv(1.0f, lane(R(14), 3));
                    set(4, ADD(R(1), R(11), 0x8u), 0x8u); // 0x26d0
                    sq(w16(v3 + 3), R(6), 0x7u);
                    set(14, vmin(R(8), iv()), 0x8u); // 0x26d8
                    R(9) = ld(w16(v4 + 2 * S));
                    set(10, ld(w16(v4 + 2 * S + 1)), 0xBu); // 0x26e0
                    set(15, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x26e8
                    sq(w16(v3 + 4), R(18), 0xFu);
                    R(4) = ftoi(R(4), 4);           // 0x26f0
                    v2 = w16(v4 + S);
                    set(6, vmax(R(14), R(2)), 0x8u); // 0x26f8
                    R(18) = ld(w16(v4 + 2 * S + 2));
                    set(1, MADD(R(14), qv(), 0x7u), 0x7u); // 0x2700
                    set(17, R(10), 0x8u);
                    set(7, MUL(R(15), qv(), 0x7u), 0x7u); // 0x2708 ibeq vi02, vi07 -> 0x27b8
                    cond = v2 == v7;
                    set(13, MADD(R(9), bc(R(3), 2), 0x8u), 0x8u); // 0x2710
                    sq(w16(v3 + 5), R(4), 0xFu);
                    if (cond)
                        break;
                    set(1, ADD(R(6), R(3), 0x8u), 0x8u); // 0x2718
                    set(15, ld(w16(v2 + 2 * S + 1)), 0xBu);
                    R(5) = ftoi(R(16), 0);          // 0x2720
                    Q = vdiv(1.0f, lane(R(9), 3));
                    R(14) = ld(w16(v2 + 2 * S));        // 0x2728
                    set(9, vmin(R(13), iv()), 0x8u); // 0x2730
                    v4 = w16(v2 + S);
                    set(10, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2738
                    set(4, R(15), 0x8u);
                    R(1) = ftoi(R(1), 4);           // 0x2740
                    sq(w16(v3 + 7), R(5), 0xFu);
                    set(7, MADD(R(14), bc(R(3), 2), 0x8u), 0x8u); // 0x2748
                    R(5) = ld(w16(v2 + 2 * S + 2));
                    set(8, vmax(R(9), R(2)), 0x8u); // 0x2750
                    sq(w16(v3 + 6), R(7), 0x7u);
                    set(19, MADD(R(9), qv(), 0x7u), 0x7u); // 0x2758 ibeq vi04, vi07 -> 0x27b8
                    cond = v4 == v7;
                    set(6, MUL(R(10), qv(), 0x7u), 0x7u); // 0x2760
                    sq(w16(v3 + 8), R(1), 0xFu);
                    if (cond)
                        break;
                    set(12, vmin(R(7), iv()), 0x8u); // 0x2768
                    Q = vdiv(1.0f, lane(R(14), 3));
                    set(19, ADD(R(8), R(17), 0x8u), 0x8u); // 0x2770
                    set(10, ld(w16(v4 + 2 * S + 1)), 0xBu);
                    R(7) = ftoi(R(18), 0);          // 0x2778
                    R(9) = ld(w16(v4 + 2 * S));
                    set(6, vmax(R(12), R(2)), 0x8u); // 0x2780
                    v2 = w16(v4 + S);
                    set(15, ADD(vf00, bc(vf00, 3), 0x4u), 0x4u); // 0x2788
                    R(12) = ld(w16(v4 + 2 * S + 2));
                    R(19) = ftoi(R(19), 4);         // 0x2790
                    sq(w16(v3 + 9), R(6), 0x7u);
                    set(11, vmax(R(10), R(10)), 0x8u); // 0x2798
                    sq(w16(v3 + 10), R(7), 0xFu);
                    set(7, MADD(R(14), qv(), 0x7u), 0x7u); // 0x27a0
                    v3 = w16(v3 + 12);
                    set(13, MADD(R(9), bc(R(3), 2), 0x8u), 0x8u); // 0x27a8 ibne vi02, vi07 -> 0x2678
                    cond = v2 != v7;
                    set(8, MUL(R(15), qv(), 0x7u), 0x7u); // 0x27b0
                    sq(w16(v3 - 1), R(19), 0xFu);
                    if (!cond)
                        break;
                }
                // 0x27b8 jr vi08 | 0x27c0 xgkick vi14 (after the packet at vi02 = L.context, when there is one)
                if (L.context != 0)
                {
                    v2 = L.context;
                    if (!ctx.kick(v2))
                        return Result::Rollback;
                }
                if (!ctx.kick(v14))
                    return Result::Rollback;
                // the next XGKICK waits for this transfer (about 2 cycles a qword, 1 + vertices * 3 qwords)
                cyc += 2u * (1u + 3u * static_cast<uint64_t>(static_cast<uint16_t>(v9) & 0x7FFFu));
            }
            v12 = v13;                              // 0x1940
            v13 = v15;                              // 0x1948
            cond = v11 == v10;                      // 0x1950 ibeq vi11, vi10 -> 0x25d8
            v14 = v12;                              // 0x1958
            if (cond)
                goto L_END;
            v11 = w16(v11 - 2 * S);                     // 0x1960 b 0x0fe8 | 0x1968
            goto L_FE8;

        L_END:
            v15 = L.fx ? 0x3D : 0x28; // 0x25d8 E-bit pair (litFX 0x2c88)
            ctx.s.clip = clip;
            ctx.cycles += cyc;
            return Result::Done;
        }

        // ---- whole stages -----------------------------------------------------------------------------------------
        //
        // The transcribed loops above end with 4 to 7 vertices for the registers they leave, at three times the price of the
        // loops of ps2_vu1_hle_bulk.h or more. These do every vertex there and set the registers that the paths 0x0b60 and
        // 0x0fe8 or the next run can read. A software pipeline has read ahead when it ends: vertices past the batch are
        // read here as there. PS2X_VU1_HLE_WHOLE=0 turns them off.
        bool wholeOn()
        {
            static const bool on = []() { const char *v = std::getenv("PS2X_VU1_HLE_WHOLE"); return !(v && v[0] == '0'); }();
            return on;
        }

        // 0x0140 - 0x04a8 (day and night colour) or worldA's 0x0140 - 0x0328 (one colour).
        void decompressWhole(Run &x, bool world)
        {
            Ctx &ctx = x.ctx;
            const int32_t top = static_cast<int32_t>(ctx.s.top & 0x3FFu), n = static_cast<int32_t>(ctx.s.itop & 0x3FFu);
            x.vi(1) = top;
            x.vi(9) = n;
            x.vi(10) = vi16(top + 3 * n);
            x.vi(15) = ctx.ilw(1023, 1);
            const int32_t k = ((n - 1) >> 2) * 4, m = ((n - 2) >> 2) * 4; // first vertices of the last rounds that got to their 1st, 2nd
            bool ok;
            if (world)
            {
                const V raw = x.ldq(top + 3 * (m + 3)), colour4 = x.ldq(top + 3 * (m + 4) + 2);
                ok = bulk::decompressColour(ctx, top, n);
                if (n >= 2)
                {
                    x.set(22, m + 3 < n ? x.ldq(top + 3 * (m + 3)) : _mm_mul_ps(itof(raw, 0), _mm_set1_ps(1.0f / 128.0f)), 0x7u);
                    x.set(12, colour4, 0x8u);
                }
                x.g.i = 1.0f / 128.0f;
            }
            else
            {
                const V uv3 = x.ldq(top + 3 * (k + 3) + 1), pos4 = x.ldq(top + 3 * (m + 4)), uv4 = x.ldq(top + 3 * (m + 4) + 1);
                const V colour4 = x.ldq(top + 3 * (m + 4) + 2);
                ok = bulk::decompressDayNight(ctx, top, n);
                x.set(24, itof(uv3, 0), 0x3u);
                if (n >= 2)
                {
                    x.set(26, itof(pos4, 0), 0x7u);
                    x.set(27, itof(uv4, 0), 0x3u);
                    x.set(10, itof(colour4, 0), 0x8u);
                }
            }
            ctx.bulkFailed = !ok;
            ctx.cycles += 60u + 17u * static_cast<uint32_t>(n);
        }

        // 0x0770 - 0x0910 for 3 vertices or more.
        int32_t stripCullWhole(Run &x)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            const int32_t top = x.vi(11), n = x.vi(9);
            x.set(1, x.ADD(vf00, bc(R(28), 3), 0x4u), 0x4u);
            x.set(5, x.ADD(R(31), bc(vf00, 3), 0x3u), 0x3u);
            x.set(5, x.ADD(vf00, bc(R(31), 3), 0x4u), 0x4u);
            x.set(3, R(29), 0x3u);
            x.set(1, vmax(R(28), R(28)), 0x3u);
            x.set(3, x.ADD(vf00, bc(R(29), 3), 0x4u), 0x4u);
            x.set(4, R(30), 0x3u);
            x.set(4, x.ADD(vf00, bc(R(30), 3), 0x4u), 0x4u);
            const V m[4] = {R(1), R(3), R(4), R(5)};
            bool culled = true;
            if (!bulk::cull<3>(ctx, top, n, m, culled))
            {
                ctx.bulkFailed = true;
                return 0;
            }
            const auto xf = [&](int32_t vertex)
            {
                const V v = x.ldq(top + 3 * vertex);
                V a = x.MUL(m[3], x.one, 0x7u);
                a = x.MADD(m[0], bc(v, 0), a, 0x7u);
                a = x.MADD(m[1], bc(v, 1), a, 0x7u);
                return x.MADD(m[2], bc(v, 2), a, 0x7u);
            };
            // vf07 and vf11: the last vertex and the cross product for a triangle with the vertex behind the strip, or (n odd)
            // that product times the last vertex but one and the vertex behind the strip
            const V last = xf(n - 1), next = xf(n);
            if ((n & 1) != 0)
            {
                const V cross = fmac<AR_OPMSUB>(next, last, fmac<AR_OPMULA>(last, next, x.Z, 0x7u), 0x7u);
                x.set(7, x.MUL(cross, xf(n - 2), 0x7u), 0x7u);
                x.set(11, next, 0x7u);
            }
            else
            {
                x.set(7, last, 0x7u);
                x.set(11, fmac<AR_OPMSUB>(last, next, fmac<AR_OPMULA>(next, last, x.Z, 0x7u), 0x7u), 0x7u);
            }
            x.set(6, x.ADD(vf00, bc(vf00, 3), 0x4u), 0x4u);
            ctx.cycles += 40u + 15u * static_cast<uint32_t>(n - 2);
            return culled ? -32768 : 0;
        }

        // 0x0b60 - 0x0d70 + 0x25d8.
        bool projectWhole(Run &x)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            const int32_t top = x.vi(11), n = x.vi(9), vi14 = x.vi(14);
            x.set(1, x.ldq(1018), 0xEu);
            const int32_t vi09 = vi16(-32768 | n);
            x.set(3, vmax(R(31), R(31)), 0x7u);
            x.set(7, x.ldq(1014), 0xCu);
            x.set(4, vmax(R(28), R(28)), 0x3u);
            x.set(6, vmax(R(30), R(30)), 0x7u);
            const V z7 = bc(R(7), 2);
            x.set(3, x.MUL(R(31), z7, 0x8u), 0x8u);
            x.set(4, x.MUL(R(28), z7, 0x8u), 0x8u);
            x.set(5, x.MUL(R(29), z7, 0x8u), 0x8u);
            x.set(6, x.MUL(R(30), z7, 0x8u), 0x8u);
            x.set(10, x.MUL(R(7), z7, 0x8u), 0x8u);
            x.set(10, x.SUB(vf00, R(2), 0x7u), 0x7u);
            x.set(5, R(29), 0x3u);
            x.set(12, x.MADD(R(7), z7, x.MUL(vf00, _mm_set1_ps(255.0f), 0x8u), 0x8u), 0x8u);
            R(11) = x.MSUB(vf00, _mm_set1_ps(2048.5f), x.MUL(R(10), x.one, 0xFu), 0xFu);
            x.g.i = 2048.5f;
            if (!bulk::project<3>(ctx, top, vi14 + 1, -1, n, x.g.r))
            {
                ctx.bulkFailed = true;
                return false;
            }
            ctx.store(vi14, R(1), 0xEu);
            ctx.isw(vi14, vi09, 0x1u);
            const auto xf = [&](int32_t vertex)
            {
                const V v = x.ldq(top + 3 * vertex);
                V a = x.MUL(R(3), x.one, 0xFu);
                a = blend(a, x.MADD(R(4), bc(v, 0), a, 0xBu), 0xBu);
                a = blend(a, x.MADD(R(5), bc(v, 1), a, 0xBu), 0xBu);
                return x.MADD(R(6), bc(v, 2), a, 0xFu);
            };
            // The loop does two vertices a round and is one vertex ahead.
            const V next = xf(n);
            x.set(7, vmax(next, R(10)), 0x8u);
            x.g.q = vdiv(lane(R(7), 2), lane(next, 3));
            const bool odd = (n & 1) != 0;
            R(17) = odd ? next : xf(n + 1);
            R(18) = ftoi(x.ldq(top + 3 * (odd ? n : n - 1) + 2), 0);
            R(19) = x.ldq(top + 3 * (odd ? n + 1 : n) + 2);
            const int32_t a = x.vi(12), b = x.vi(13);
            x.vi(5) = vi16(top + 3 * (odd ? n : n - 1));
            x.vi(7) = x.vi(10);
            x.vi(8) = -32768;
            x.vi(9) = vi09;
            x.vi(12) = b;
            x.vi(13) = a;
            x.vi(14) = b;
            x.vi(15) = 0x28;
            ctx.cycles += 40u + 16u * static_cast<uint32_t>(n);
            return ctx.kick(vi14);
        }

        bool stageDisabled(const char *name)
        {
            const char *v = std::getenv("PS2X_HLE_BDN_OFF"); // debugging aid: comma list (all, cull)
            return v && std::strstr(v, name) != nullptr;
        }
    }

    Result runBuildingDN(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)mscal;
        static const bool allOff = stageDisabled("all");
        static const bool cullOff = stageDisabled("cull");
        static const bool pathOff = stageDisabled("paths"); // only the no-clip path 0x16c
        static const bool clipOff = stageDisabled("clip");  // clip path 0x1fd from 0xfe8 on: engine
        VU1State &s = ctx.s;
        if (allOff)
            return Result::Decline;
        const bool init = entryPc == 0u;
        if (!init && (entryPc != 0x25E8u || s.vi[15] != 0x28))
            return Result::Decline;
        const int32_t itop = static_cast<int32_t>(s.itop & 0x3FFu);
        if (itop == 0)
            return Result::Decline; // the loops would not stop
        const int32_t flags = ctx.ilw(1023, 0);
        const int32_t path = init ? initPath(flags) : ctx.ilw(1023, 1);
        const int32_t cull = ctx.ilw(1023, 3);
        const bool project = path == 0x16C;
        if (!project && (pathOff || (path != 0x128 && path != 0x1FD && path != 0x32E && path != 0x369 && path != 0x487)))
            return Result::Decline;
        if (cull != 0 && ((flags & 4) != 0 || itop < 3 || cullOff))
            return Result::Decline; // list cull / short strip

        thread_local Regs g;
        for (uint32_t i = 0; i < 32u; ++i)
            g.r[i] = ld(s.vf[i]);
        g.r[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        g.acc = ld(s.acc);
        g.q = s.q;
        g.i = s.i;
        for (uint32_t i = 0; i < 16u; ++i)
            g.vi[i] = s.vi[i];
        Run x{ctx, g};

        if (init)
            runInit(x);
        const bool whole = ctx.bulk && wholeOn() && (project || (path == 0x1FD && itop >= 3 && !clipOff));
        if (whole)
            decompressWhole(x, false);
        else
            runDecompress(x);
        if (ctx.bulkFailed)
            return Result::Rollback;
        // 0x4b0: vi03 = 1023.w, vi02 = 1023.x, vi04 = 4 & vi02; xtop vi11
        g.vi[3] = cull;
        g.vi[2] = flags;
        g.vi[4] = 4 & flags;
        g.vi[11] = static_cast<int32_t>(s.top & 0x3FFu);
        if (cull != 0)
        {
            // All culled (vi02 != 0): 0x928 sets vi15 = 0x4bb and 0x930 jr vi15 follows it at once, so the jump reads
            // the old vi15 (the branch-after-integer-write rule the engine models) and the batch is drawn anyway.
            if ((whole ? stripCullWhole(x) : runStripCull(x)) != 0)
                g.vi[15] = 0x4BB;
            if (ctx.bulkFailed)
                return Result::Rollback;
            g.vi[11] = static_cast<int32_t>(s.top & 0x3FFu);
        }
        auto writeBack = [&]()
        {
            for (uint32_t i = 1; i < 32u; ++i)
                st(s.vf[i], g.r[i]);
            st(s.acc, g.acc);
            s.q = g.q;
            s.i = g.i;
            for (uint32_t i = 1; i < 16u; ++i)
                s.vi[i] = vi16(g.vi[i]);
        };
        if (path == 0x1FD && itop >= 3 && !clipOff)
        {
            const Result r = runClipPath<kBuildingClip>(x);
            if (r != Result::Done)
                return r;
            writeBack();
            s.pc = 0x25E8u;
            return Result::Done;
        }
        if (!project)
        {
            // Other paths (clipper 0xfe8 and the rest): the engine runs them from the jr target.
            writeBack();
            s.pc = static_cast<uint32_t>(path) * 8u;
            return Result::Continue;
        }
        const bool kicked = whole ? projectWhole(x) : runProject(x);
        writeBack();
        s.pc = 0x25E8u;
        return kicked ? Result::Done : Result::Rollback;
    }

    // worldA is the same program with one colour a vertex: 0x0000 - 0x0138 differ in the path table, from 0x05f0 on it is
    // buildingDN from 0x0770 on, word for word (but for the unused vi15 of 0x07a8). Runs that need no path but the clipper or
    // the projection are done here; Decline: nothing was modified.
    Result runWorldWhole(Ctx &ctx, uint32_t entryPc)
    {
        static constexpr InitConsts kWorldInit = {0x1E6, 0x1E6, 0x1E6, 0x289, 0x2DA, {0x457, 0x339, 0x2FE, 0x1CD, 0xF8, 0x13C}};
        VU1State &s = ctx.s;
        const bool init = entryPc == 0u;
        if (!ctx.bulk || !wholeOn() || (!init && (entryPc != 0x2468u || s.vi[15] != 0x28)))
            return Result::Decline;
        const int32_t itop = static_cast<int32_t>(s.itop & 0x3FFu);
        const int32_t flags = ctx.ilw(1023, 0), cull = ctx.ilw(1023, 3);
        const int32_t path = init ? initPath(flags) - 0x30 : ctx.ilw(1023, 1);
        const bool project = path == 0x13C;
        if (itop < 3 || !(project || path == 0x1CD) || (cull != 0 && (flags & 4) != 0))
            return Result::Decline;
        thread_local Regs g;
        for (uint32_t i = 0; i < 32u; ++i)
            g.r[i] = ld(s.vf[i]);
        g.r[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        g.acc = ld(s.acc);
        g.q = s.q;
        g.i = s.i;
        for (uint32_t i = 0; i < 16u; ++i)
            g.vi[i] = s.vi[i];
        Run x{ctx, g};
        if (init)
            runInit(x, kWorldInit);
        decompressWhole(x, true);
        g.vi[11] = static_cast<int32_t>(s.top & 0x3FFu);
        if (!ctx.bulkFailed && cull != 0)
            stripCullWhole(x);
        if (ctx.bulkFailed)
            return Result::Rollback;
        if (project)
        {
            if (!projectWhole(x))
                return Result::Rollback;
        }
        else
        {
            const Result r = runClipPath<kBuildingClip>(x, 0x17C0);
            if (r != Result::Done)
                return r;
        }
        for (uint32_t i = 1; i < 32u; ++i)
            st(s.vf[i], g.r[i]);
        st(s.acc, g.acc);
        s.q = g.q;
        s.i = g.i;
        for (uint32_t i = 1; i < 16u; ++i)
            s.vi[i] = vi16(g.vi[i]);
        s.pc = 0x2468u;
        return Result::Done;
    }

    // ---- litFX: lit RW pipeline with a per-material extra pass (gameplay 286af1f8) --------------------------------
    //
    // Layout (pcs in bytes):
    //   0x0000  MSCAL init (the buildingDN init code with other buffers / paths), then 0x140: the extra-pass routine
    //           chosen from 969.w (0 -> 0x2f08 (none), 4 -> 0x2fb8, else by bits 0 / 2) is stored back to 969.w.
    //   0x2c98  MSCNT entry: jr vi15 (vi15 = 0x3d, set by the E-bit pair at 0x2c88) -> 0x1e8.
    //   0x01e8  decompression in place, 4 qwords per vertex: pos.xyz / 1024, uv (xyzw) / 4096, colour = (0, 0, 0, 255),
    //           normal / 128.
    //   0x03d0  lights (the skin pipeline's light code, list at 980) -> 0x1020: jr vi15 (path).
    //   0x12c0  projection without clipping (path 0x258), XGKICKs, bal 0x2ef8 (extra pass: jr 969.w), end at 0x2c88.
    namespace
    {
        constexpr InitConsts kLitInit = {0x1C0, 0x2A6, 0x312, 0x233, 0x269, {0x552, 0x423, 0x3E2, 0x2A4, 0x206, 0x258}};
        constexpr InitConsts kSkinInit = {0x180, 0x180, 0x180, 0x1E1, 0x228, {0x5B1, 0x493, 0x442, 0x311, 0x288, 0x2CC}};
        constexpr InitConsts kLitPlainInit = {0x228, 0x228, 0x228, 0x2A1, 0x2FA, {0x504, 0x3E6, 0x3AB, 0x27A, 0x1F1, 0x236}};

        // 0x0140 - 0x01e0: extra-pass routine from 969.w (MSCAL only).
        void runLitDispatch(Run &x)
        {
            Ctx &ctx = x.ctx;
            const int32_t vi08 = ctx.ilw(969, 3);
            int32_t vi15;
            x.vi(4) = 4;
            x.vi(1) = 1;
            x.vi(2) = 2;
            if (vi08 == 0)
                vi15 = 0x5E1;
            else if (vi08 == 4)
                vi15 = 0x5F7;
            else
            {
                const int32_t vi05 = vi08 & 1, vi06 = vi08 & 4;
                x.vi(5) = vi05;
                x.vi(6) = vi06;
                if (vi05 != 0)
                    vi15 = vi06 == 0 ? 0x5E3 : 0x601;
                else
                    vi15 = vi06 == 0 ? 0x5ED : 0x615;
            }
            x.vi(8) = vi08;
            x.vi(15) = vi15;
            ctx.isw(969, vi15, 0x8u);
        }

        // 0x01e8 - 0x03c8: decompression (pair by pair, software pipelined).
        void runLitDecompress(Run &x)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            float &I = x.g.i;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            auto ld = [&](int32_t q) { return ctx.load(q); };
            auto st = [&](int32_t q, V v, uint32_t m) { ctx.store(q, v, m); };
            auto itof0 = [](V v) { return itof(v, 0); };
            auto iv = [&]() { return _mm_set1_ps(I); };

            const int32_t vi01 = static_cast<int32_t>(ctx.s.top & 0x3FFu);
            const int32_t vi09 = static_cast<int32_t>(ctx.s.itop & 0x3FFu);
            const int32_t n4 = vi16(vi16(vi16(vi09 + vi09) + vi09) + vi09);
            const int32_t vi11 = vi16(vi01 + vi16(vi16(n4 + 12) & 0x7FF0));
            const int32_t vi10 = vi16(vi01 + n4);
            x.vi(1) = vi01;
            x.vi(8) = 0x7FF0;
            x.vi(9) = vi09;
            x.vi(10) = vi10;
            x.vi(11) = vi11;
            x.vi(15) = ctx.ilw(1023, 1);
            int32_t vi02 = vi01, vi03 = x.vi(3);
            const int32_t first = bulk::count(ctx, vi09);
            if (first != 0)
            {
                if (!bulk::decompressLit(ctx, vi01, first))
                {
                    ctx.bulkFailed = true;
                    return;
                }
                vi02 = vi16(vi01 + 4 * first);
                ctx.cycles += 10u * static_cast<uint32_t>(first);
            }
            x.set(10, ld(vi02), 0x7u);
            R(7) = ld(vi02 + 1);
            I = 1.0f / 1024.0f;
            x.set(4, x.ADD(vf00, iv(), 0x2u), 0x2u);
            R(8) = ld(vi02 + 3);
            x.set(11, itof0(R(10)), 0x7u);
            R(7) = itof0(R(7));
            I = 1.0f / 4096.0f;
            x.set(3, x.ADD(vf00, iv(), 0x1u), 0x1u);
            R(8) = itof0(R(8));
            I = 255.0f;
            R(1) = x.MUL(vf00, iv(), 0xFu);
            R(10) = ld(vi02 + 5);
            x.set(6, x.MUL(R(11), bc(R(4), 1), 0x7u), 0x7u);
            x.set(9, ld(vi02 + 4), 0x7u);
            R(7) = x.MUL(R(7), bc(R(3), 0), 0xFu);
            I = 1.0f / 128.0f;
            R(8) = x.MUL(R(8), iv(), 0xFu);
            R(11) = ld(vi02 + 7);
            R(5) = vmax(R(1), R(1));
            uint32_t verts = 0;
            for (;;)
            {
                st(vi02, R(6), 0x7u);                           // 0x2b0
                x.set(13, itof0(R(9)), 0x7u);                   // 0x2b8
                st(vi02 + 1, R(7), 0xFu);
                st(vi02 + 3, R(8), 0xFu);                       // 0x2c0
                R(14) = itof0(R(10));                           // 0x2c8
                vi03 = vi16(vi02 + 4);
                R(15) = itof0(R(11));                           // 0x2d0
                x.set(16, ld(vi02 + 8), 0x7u);
                x.set(13, x.MUL(R(13), bc(R(4), 1), 0x7u), 0x7u); // 0x2d8
                R(17) = ld(vi02 + 9);
                R(12) = vmax(R(1), R(1));                       // 0x2e0
                R(18) = ld(vi02 + 11);
                R(14) = x.MUL(R(14), bc(R(3), 0), 0xFu);        // 0x2e8 ibeq vi03, vi10 -> 0x3d0
                bool ex = vi03 == vi10;
                R(15) = x.MUL(R(15), iv(), 0xFu);               // 0x2f0
                st(vi02 + 2, R(5), 0xFu);
                ++verts;
                if (ex)
                    break;
                st(vi03, R(13), 0x7u);                          // 0x2f8
                x.set(6, itof0(R(16)), 0x7u);                   // 0x300
                st(vi03 + 2, R(12), 0xFu);
                st(vi03 + 1, R(14), 0xFu);                      // 0x308
                R(7) = itof0(R(17));                            // 0x310
                vi02 = vi16(vi03 + 4);
                R(8) = itof0(R(18));                            // 0x318
                x.set(9, ld(vi03 + 8), 0x7u);
                x.set(6, x.MUL(R(6), bc(R(4), 1), 0x7u), 0x7u); // 0x320
                R(10) = ld(vi03 + 9);
                R(5) = vmax(R(1), R(1));                        // 0x328
                R(11) = ld(vi03 + 11);
                R(7) = x.MUL(R(7), bc(R(3), 0), 0xFu);          // 0x330 ibeq vi02, vi10 -> 0x3d0
                ex = vi02 == vi10;
                R(8) = x.MUL(R(8), iv(), 0xFu);                 // 0x338
                st(vi03 + 3, R(15), 0xFu);
                ++verts;
                if (ex)
                    break;
                x.set(17, itof0(R(9)), 0x7u);                   // 0x340
                st(vi02, R(6), 0x7u);
                R(13) = itof0(R(11));                           // 0x348
                st(vi02 + 2, R(5), 0xFu);
                R(14) = itof0(R(10));                           // 0x350
                st(vi02 + 1, R(7), 0xFu);
                vi03 = vi16(vi02 + 4);                          // 0x358
                x.set(16, x.MUL(R(17), bc(R(4), 1), 0x7u), 0x7u); // 0x360
                x.set(12, ld(vi02 + 8), 0x7u);
                {
                    const V t = x.MUL(R(13), iv(), 0xFu);       // 0x368 muli vf18, vf13 | lq vf13
                    R(13) = ld(vi02 + 9);
                    R(18) = t;
                }
                {
                    const V t = x.MUL(R(14), bc(R(3), 0), 0xFu); // 0x370 mulx vf17, vf14 | lq vf14
                    R(14) = ld(vi02 + 11);
                    R(17) = t;
                }
                R(15) = vmax(R(1), R(1));                       // 0x378 ibeq vi03, vi10 -> 0x3d0
                ex = vi03 == vi10;
                st(vi02 + 3, R(8), 0xFu);                       // 0x380
                ++verts;
                if (ex)
                    break;
                R(11) = ld(vi03 + 11);                          // 0x388
                x.set(10, itof0(R(12)), 0x7u);                  // 0x390
                st(vi03, R(16), 0x7u);
                R(7) = itof0(R(13));                            // 0x398
                st(vi03 + 2, R(15), 0xFu);
                R(8) = itof0(R(14));                            // 0x3a0
                st(vi03 + 1, R(17), 0xFu);
                vi02 = vi16(vi03 + 4);                          // 0x3a8
                {
                    const V t = x.MUL(R(10), bc(R(4), 1), 0x7u); // 0x3b0 muly.xyz vf06, vf10 | lq vf10
                    R(10) = ld(vi03 + 9);
                    x.set(6, t, 0x7u);
                }
                R(7) = x.MUL(R(7), bc(R(3), 0), 0xFu);          // 0x3b8
                x.set(9, ld(vi03 + 8), 0x7u);
                R(8) = x.MUL(R(8), iv(), 0xFu);                 // 0x3c0 ibne vi02, vi10 -> 0x2b0
                ex = vi02 != vi10;
                R(5) = vmax(R(1), R(1));                        // 0x3c8
                st(vi03 + 3, R(18), 0xFu);
                ++verts;
                if (!ex)
                    break;
            }
            x.vi(2) = vi02;
            x.vi(3) = vi03;
            ctx.cycles += 60u + 10u * verts;
        }

        // 0x03d0 - 0x06e8: lights (pair by pair). Light records from 980 (979 = vf11), type in the int16 of .w:
        // 1 directional (0x548), 2 ambient (0x668), 0x80-0x82 point/spot (engine), anything else ends the list with
        // colour = min(colour, 255) * 1019 (0x4a8). Every pass works on blocks of 4 vertices [vi01, vi11) and reads
        // a block past the end. Returns the pc the engine goes on at: 0x1020 (jr vi15) or 0x440 (a point/spot light).
        uint32_t runLitLights(Run &x)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V Z = x.Z;
            float &I = x.g.i;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            V &acc = x.g.acc;
            auto ld = [&](int32_t q) { return ctx.load(q); };
            auto st = [&](int32_t q, V v, uint32_t m) { ctx.store(q, v, m); };
            auto iv = [&]() { return _mm_set1_ps(I); };
            int32_t *vi = x.g.vi;
            const int32_t vi01 = vi[1], vi11 = vi[11];
            const uint32_t blocks = static_cast<uint32_t>(static_cast<uint16_t>(vi16(vi11 - vi01))) / 16u;
            // The first blocks of each pass are done by the bulk loops, the last two or more here (from v0 on).
            const int32_t first = bulk::count(ctx, static_cast<int32_t>(4u * blocks));
            const int32_t v0 = vi16(vi01 + 4 * first);

            x.set(15, x.SUB(vf00, vf00, 0x8u), 0x8u);  // 0x3d0
            x.set(27, vf00, 0x6u);                      // move.yz vf27, vf00
            R(3) = ld(1020);                            // 0x3d8
            x.set(25, x.ADD(vf00, bc(vf00, 0), 0x8u), 0x8u); // 0x3e0
            vi[3] = ctx.ilw(980, 3);
            x.set(25, x.ADD(vf00, bc(vf00, 3), 0x7u), 0x7u); // 0x3e8
            I = 1.0f / 128.0f;
            R(8) = ld(976);                             // 0x3f0
            x.set(24, x.ADD(R(3), bc(vf00, 0), 0x8u), 0x8u); // 0x3f8
            R(9) = ld(977);
            x.set(27, x.SUB(vf00, bc(R(3), 3), 0x8u), 0x8u); // 0x400 ibeq vi03, vi00 -> 0x1020
            const bool none = vi[3] == 0;
            x.set(27, x.ADD(vf00, bc(R(3), 3), 0x1u), 0x1u); // 0x408
            vi[4] = 1;
            ctx.cycles += 12u;
            if (none)
                return 0x1020u;
            R(10) = ld(978);                            // 0x410
            // 0x418 fmand vi03, vi04: dead (vi03 is loaded again at 0x440 before any read)
            x.set(8, x.MUL(R(8), bc(R(8), 3), 0x7u), 0x7u); // 0x420
            vi[5] = 2;
            x.set(9, x.MUL(R(9), bc(R(8), 3), 0x7u), 0x7u); // 0x428
            int32_t vi02 = 0x3D3;
            x.set(10, x.MUL(R(10), bc(R(8), 3), 0x7u), 0x7u); // 0x430
            R(26) = x.MUL(R(27), iv(), 0xFu);           // 0x438
            R(11) = ld(vi02);
            vi02 = vi16(vi02 + 1);
            ctx.cycles += 8u;
            for (;;)
            {
                // 0x440: dispatch on the type
                const int32_t type = ctx.ilw(vi02, 3);
                vi[3] = type;
                if (type == 0x80 || type == 0x81 || type == 0x82)
                {
                    vi[2] = vi02;
                    return 0x440u;
                }
                R(5) = ld(vi02 + 1);
                R(6) = ld(vi02 + 2);
                R(4) = ld(vi02);
                ctx.cycles += 8u;
                acc = blend(acc, x.MUL(R(8), bc(R(5), 0), 0x7u), 0x7u); // 0x468
                vi[6] = 0x80;
                if (type == 2)
                {
                    // 0x668: ambient
                    x.set(4, x.MUL(R(4), bc(R(3), 0), 0x7u), 0x7u);
                    if (first != 0 && !bulk::light(ctx, vi01, first, bulk::Light::Ambient, R(4)))
                    {
                        ctx.bulkFailed = true;
                        return 0u;
                    }
                    x.set(12, ld(v0 + 2), 0x7u);
                    x.set(13, ld(v0 + 6), 0x7u);
                    x.set(14, ld(v0 + 10), 0x7u);
                    x.set(15, ld(v0 + 14), 0x7u);
                    int32_t vi03 = vi16(v0 + 16);
                    for (;;)
                    {
                        x.set(16, x.ADD(R(12), R(4), 0x7u), 0x7u);
                        x.set(12, ld(vi03 + 2), 0x7u);
                        x.set(17, x.ADD(R(13), R(4), 0x7u), 0x7u);
                        x.set(13, ld(vi03 + 6), 0x7u);
                        x.set(18, x.ADD(R(14), R(4), 0x7u), 0x7u);
                        x.set(14, ld(vi03 + 10), 0x7u);
                        x.set(19, x.ADD(R(15), R(4), 0x7u), 0x7u);
                        x.set(15, ld(vi03 + 14), 0x7u);
                        st(vi03 - 14, R(16), 0x7u);
                        st(vi03 - 10, R(17), 0x7u);
                        st(vi03 - 6, R(18), 0x7u);
                        st(vi03 - 2, R(19), 0x7u);
                        const bool more = vi03 != vi11; // 0x6d0
                        vi03 = vi16(vi03 + 16);
                        if (!more)
                            break;
                    }
                    vi[3] = vi03;
                    vi02 = vi16(vi02 + 1);
                    ctx.cycles += 16u + 10u * blocks;
                    continue;
                }
                acc = blend(acc, x.MADD(R(9), bc(R(5), 1), acc, 0x7u), 0x7u); // 0x470
                x.set(7, x.MADD(R(10), bc(R(5), 2), acc, 0x7u), 0x7u);       // 0x478
                vi[7] = 0x81;
                if (type == 1)
                {
                    // 0x548: directional
                    x.set(7, x.SUB(vf00, R(7), 0x7u), 0x7u);
                    x.set(4, x.MUL(R(4), bc(R(3), 2), 0x7u), 0x7u); // 0x550
                    if (first != 0 && !bulk::light(ctx, vi01, first, bulk::Light::Directional, R(4), R(7)))
                    {
                        ctx.bulkFailed = true;
                        return 0u;
                    }
                    x.set(12, ld(v0 + 3), 0x7u);
                    x.set(13, ld(v0 + 7), 0x7u);
                    x.set(14, ld(v0 + 11), 0x7u);
                    x.set(15, ld(v0 + 15), 0x7u);
                    x.set(12, x.MUL(R(12), R(7), 0x7u), 0x7u); // 0x568
                    x.set(13, x.MUL(R(13), R(7), 0x7u), 0x7u);
                    x.set(14, x.MUL(R(14), R(7), 0x7u), 0x7u);
                    x.set(15, x.MUL(R(15), R(7), 0x7u), 0x7u);
                    x.set(12, x.ADD(R(12), bc(R(12), 2), 0x1u), 0x1u); // 0x588
                    x.set(13, x.ADD(R(13), bc(R(13), 0), 0x2u), 0x2u);
                    x.set(14, x.ADD(R(14), bc(R(14), 1), 0x4u), 0x4u); // 0x598
                    int32_t vi03 = v0;
                    {
                        const V old = R(15);                   // 0x5a0 addz.y vf15 | mr32 vf26, vf15
                        x.set(15, x.ADD(R(15), bc(R(15), 2), 0x2u), 0x2u);
                        R(26) = _mm_shuffle_ps(old, old, _MM_SHUFFLE(0, 3, 2, 1));
                    }
                    for (;;)
                    {
                        x.set(24, x.ADD(R(12), bc(R(12), 1), 0x1u), 0x1u); // 0x5a8
                        x.set(12, ld(vi03 + 19), 0x7u);
                        x.set(24, x.ADD(R(13), bc(R(13), 2), 0x2u), 0x2u); // 0x5b0
                        x.set(13, ld(vi03 + 23), 0x7u);
                        x.set(24, x.ADD(R(14), bc(R(14), 0), 0x4u), 0x4u); // 0x5b8
                        x.set(14, ld(vi03 + 27), 0x7u);
                        x.set(24, x.ADD(R(26), bc(R(15), 1), 0x8u), 0x8u); // 0x5c0
                        x.set(15, ld(vi03 + 31), 0x7u);
                        x.set(16, ld(vi03 + 2), 0x7u);          // 0x5c8
                        x.set(12, x.MUL(R(12), R(7), 0x7u), 0x7u); // 0x5d0
                        x.set(17, ld(vi03 + 6), 0x7u);
                        x.set(13, x.MUL(R(13), R(7), 0x7u), 0x7u); // 0x5d8
                        x.set(18, ld(vi03 + 10), 0x7u);
                        R(24) = vmax(R(24), Z);                  // 0x5e0 maxx.xyzw vf24, vf24, vf00x
                        x.set(14, x.MUL(R(14), R(7), 0x7u), 0x7u); // 0x5e8
                        x.set(19, ld(vi03 + 14), 0x7u);
                        x.set(15, x.MUL(R(15), R(7), 0x7u), 0x7u); // 0x5f0
                        acc = blend(acc, x.ADD(R(16), vf00, 0x7u), 0x7u); // 0x5f8
                        x.set(20, x.MADD(R(4), bc(R(24), 0), acc, 0x7u), 0x7u);
                        acc = blend(acc, x.ADD(R(17), vf00, 0x7u), 0x7u); // 0x608
                        x.set(21, x.MADD(R(4), bc(R(24), 1), acc, 0x7u), 0x7u);
                        acc = blend(acc, x.ADD(R(18), vf00, 0x7u), 0x7u); // 0x618
                        vi03 = vi16(vi03 + 16);
                        x.set(22, x.MADD(R(4), bc(R(24), 2), acc, 0x7u), 0x7u); // 0x620
                        st(vi03 - 14, R(20), 0x7u);
                        acc = blend(acc, x.ADD(R(19), vf00, 0x7u), 0x7u); // 0x628
                        R(26) = _mm_shuffle_ps(R(15), R(15), _MM_SHUFFLE(0, 3, 2, 1));
                        x.set(23, x.MADD(R(4), bc(R(24), 3), acc, 0x7u), 0x7u); // 0x630
                        st(vi03 - 10, R(21), 0x7u);
                        x.set(12, x.ADD(R(12), bc(R(12), 2), 0x1u), 0x1u); // 0x638
                        x.set(13, x.ADD(R(13), bc(R(13), 0), 0x2u), 0x2u); // 0x640
                        st(vi03 - 6, R(22), 0x7u);
                        x.set(14, x.ADD(R(14), bc(R(14), 1), 0x4u), 0x4u); // 0x648 ibne vi03, vi11 -> 0x5a8
                        const bool more = vi03 != vi11;
                        x.set(15, x.ADD(R(15), bc(R(15), 2), 0x2u), 0x2u); // 0x650
                        st(vi03 - 2, R(23), 0x7u);
                        if (!more)
                            break;
                    }
                    vi[3] = vi03;
                    vi02 = vi16(vi02 + 2);
                    ctx.cycles += 24u + 22u * blocks;
                    continue;
                }
                acc = blend(acc, x.MADD(R(10), bc(R(5), 2), acc, 0x7u), 0x7u); // 0x480
                x.set(5, x.MADD(R(11), bc(vf00, 3), acc, 0x7u), 0x7u);        // 0x488
                vi[6] = 0x82;
                I = 255.0f;                                                   // 0x498
                // 0x4a8: end of the list
                if (first != 0 && !bulk::light(ctx, vi01, first, bulk::Light::Clamp, ld(1019)))
                {
                    ctx.bulkFailed = true;
                    return 0u;
                }
                R(12) = ld(v0 + 2);
                R(13) = ld(v0 + 6);
                R(14) = ld(v0 + 10);
                R(15) = ld(v0 + 14);
                R(16) = vmin(R(12), iv());                                    // 0x4c8
                R(20) = ld(1019);
                R(17) = vmin(R(13), iv());
                int32_t vi03 = vi16(v0 + 16);
                R(18) = vmin(R(14), iv());
                R(19) = vmin(R(15), iv());
                for (;;)
                {
                    R(16) = x.MUL(R(16), R(20), 0xFu);  // 0x4e8
                    R(12) = ld(vi03 + 2);
                    R(17) = x.MUL(R(17), R(20), 0xFu);
                    R(13) = ld(vi03 + 6);
                    R(18) = x.MUL(R(18), R(20), 0xFu);
                    R(14) = ld(vi03 + 10);
                    R(19) = x.MUL(R(19), R(20), 0xFu);
                    R(15) = ld(vi03 + 14);
                    st(vi03 - 14, R(16), 0xFu);         // 0x508
                    st(vi03 - 10, R(17), 0xFu);
                    R(16) = vmin(R(12), iv());          // 0x518
                    st(vi03 - 6, R(18), 0xFu);
                    R(17) = vmin(R(13), iv());          // 0x520
                    st(vi03 - 2, R(19), 0xFu);
                    R(18) = vmin(R(14), iv());          // 0x528 ibne vi03, vi11 -> 0x4e8
                    const bool more = vi03 != vi11;
                    R(19) = vmin(R(15), iv());          // 0x530
                    vi03 = vi16(vi03 + 16);
                    if (!more)
                        break;
                }
                vi[2] = vi02;
                vi[3] = vi03;
                ctx.cycles += 16u + 12u * blocks;
                return 0x1020u;
            }
        }

        // 0x1020 (jr vi15 -> 0x12c0 | xtop vi11) - 0x1518: projection without clipping (path 0x258, pair by pair):
        // GIF tag + STQ / RGBA / XYZF2-3 per vertex (ADC from the int16 w of the position), uv and colour copied to the
        // next buffer (vi12) too, then XGKICK of the packet at 0x3c3 and of vi14, buffer rotation and bal 0x2ef8
        // (jr 969.w: the extra pass). Returns the extra-pass pc (the engine runs it, then ends the run) or 0 when the
        // routine is 0x2f08 (none: jr vi08 back to 0x1510, end at 0x2c88); ~0u on a kick the engines would stop on.
        uint32_t litProjectEnd(Run &x);
        uint32_t runLitProject(Run &x)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V one = x.one;
            float &I = x.g.i;
            float &Q = x.g.q;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            V &acc = x.g.acc;
            auto ld = [&](int32_t q) { return ctx.load(q); };
            auto st = [&](int32_t q, V v, uint32_t m) { ctx.store(q, v, m); };
            auto iv = [&]() { return _mm_set1_ps(I); };
            auto qv = [&]() { return _mm_set1_ps(Q); };
            int32_t *vi = x.g.vi;
            vi[11] = static_cast<int32_t>(ctx.s.top & 0x3FFu); // 0x1028 xtop vi11
            const int32_t vi10 = vi[10];
            x.set(1, ld(1018), 0xEu);                          // 0x12c0
            vi[8] = vi16(0x8000);
            vi[9] = vi16(vi[8] | vi[9]);
            x.set(3, vmax(R(31), R(31)), 0x7u);                // 0x12e0
            x.set(7, ld(1014), 0xCu);
            x.set(4, vmax(R(28), R(28)), 0x3u);                // 0x12e8
            x.set(6, vmax(R(30), R(30)), 0x7u);                // 0x12f0
            I = 255.0f;
            acc = blend(acc, x.MUL(vf00, iv(), 0x8u), 0x8u);   // 0x12f8 mulai.w ACC, vf00
            const V z7 = bc(R(7), 2);
            x.set(3, x.MUL(R(31), z7, 0x8u), 0x8u);            // 0x1300
            x.set(4, x.MUL(R(28), z7, 0x8u), 0x8u);
            x.set(5, x.MUL(R(29), z7, 0x8u), 0x8u);
            x.set(6, x.MUL(R(30), z7, 0x8u), 0x8u);            // 0x1318
            int32_t vi02 = vi[11];
            x.set(10, x.MUL(R(7), z7, 0x8u), 0x8u);            // 0x1320
            x.set(13, ld(vi02), 0x7u);
            x.set(10, x.SUB(vf00, R(2), 0x7u), 0x7u);          // 0x1328
            x.set(5, R(29), 0x3u);                             // move.xy vf05, vf29
            x.set(12, x.MADD(R(7), z7, acc, 0x8u), 0x8u);      // 0x1330
            const int32_t first = bulk::count(ctx, vi[9] & 0x3FF);
            if (first != 0)
            {
                R(11) = x.MSUB(vf00, _mm_set1_ps(2048.5f), R(10), 0xFu);
                if (!bulk::project<4>(ctx, vi02, vi[14] + 1, vi[12] + 1, first, x.g.r))
                {
                    ctx.bulkFailed = true;
                    return ~0u;
                }
                vi02 = vi16(vi02 + 4 * first);
                x.set(13, ld(vi02), 0x7u);
                ctx.cycles += 16u * static_cast<uint32_t>(first);
            }
            x.set(9, ld(vi02 + 5), 0x3u);
            // mulaw.xyzw ACC, vf03, vf00w; maddax.xyw ACC, vf04, vx; madday.xyw ACC, vf05, vy; maddz.xyzw d, vf06, vz
            auto xfA = [&](V v)
            {
                V a = x.MUL(R(3), one, 0xFu);
                a = blend(a, x.MADD(R(4), bc(v, 0), a, 0xBu), 0xBu);
                a = blend(a, x.MADD(R(5), bc(v, 1), a, 0xBu), 0xBu);
                acc = a;
                return x.MADD(R(6), bc(v, 2), a, 0xFu);
            };
            R(15) = ld(vi02 + 2);                              // 0x1340
            R(13) = xfA(R(13));                                // 0x1338 - 0x1350
            I = 2048.5f;                                       // 0x1348
            x.set(12, ld(vi02 + 4), 0x7u);                     // 0x1350
            acc = x.MUL(R(10), one, 0xFu);                     // 0x1358
            int32_t vi04 = ctx.ilw(vi02 + 4, 3);
            R(11) = x.MSUB(vf00, iv(), acc, 0xFu);             // 0x1360
            R(16) = ld(vi02 + 6);
            R(15) = ftoi(R(15), 0);                            // 0x1368
            Q = vdiv(lane(R(7), 2), lane(R(13), 3));
            x.set(13, vmax(R(13), R(10)), 0x8u);               // 0x1370
            int32_t vi03 = ctx.ilw(vi02, 3);
            int32_t vi05 = vi16(vi[14] + 1 + 3 * first);       // 0x1378
            x.set(8, bc(vf00, 3), 0x4u);                       // 0x1380 mr32.z vf08, vf00
            x.set(8, ld(vi02 + 1), 0x3u);                      // 0x1388
            R(17) = xfA(R(12));                                // 0x1378 - 0x1390
            st(vi[14], R(1), 0xEu);                            // 0x1390
            x.set(13, vmin(R(13), R(12)), 0x8u);               // 0x1398
            ctx.isw(vi[14], vi[9], 0x1u);
            x.set(13, x.MUL(R(13), qv(), 0x7u), 0x7u);         // 0x13a0
            x.set(9, bc(vf00, 3), 0x4u);                       // mr32.z vf09, vf00
            x.set(14, x.MUL(R(8), qv(), 0x7u), 0x7u);          // 0x13a8
            int32_t vi06 = vi16(vi[12] + 1 + 3 * first);
            int32_t vi07 = vi[7];
            uint32_t verts = 0;
            for (;;)
            {
                x.set(7, vmax(R(17), R(10)), 0x8u);            // 0x13b0 ibne vi03, vi00 -> 0x13d0
                bool adc = vi03 != 0;
                Q = vdiv(lane(R(7), 2), lane(R(17), 3));       // 0x13b8
                R(13) = x.SUB(R(13), adc ? R(11) : R(10), 0xFu); // 0x13c0 / 0x13d0
                acc = x.MUL(R(3), one, 0xFu);                  // 0x13c8 / 0x13d8
                st(vi05, R(14), 0x7u);
                x.set(14, ld(vi02 + 8), 0x7u);                 // 0x13e0
                R(20) = ftoi(R(13), 4);                        // 0x13e8
                st(vi06 + 1, R(15), 0xFu);
                vi03 = ctx.ilw(vi02 + 8, 3);                   // 0x13f0
                R(18) = ftoi(R(16), 0);                        // 0x13f8
                x.set(8, ld(vi02 + 9), 0x3u);
                acc = blend(acc, x.MADD(R(4), bc(R(14), 0), acc, 0xBu), 0xBu); // 0x1400
                vi07 = vi16(vi02 + 4);
                acc = blend(acc, x.MADD(R(5), bc(R(14), 1), acc, 0xBu), 0xBu); // 0x1408
                st(vi05 + 2, R(20), 0xFu);
                {
                    const V old = R(20);                       // 0x1410 maddz vf20 | sq vf20, 2(vi06)
                    R(20) = x.MADD(R(6), bc(R(14), 2), acc, 0xFu);
                    st(vi06 + 2, old, 0xFu);
                }
                x.set(14, vmin(R(7), R(12)), 0x8u);            // 0x1418
                st(vi05 + 1, R(15), 0xFu);
                x.set(14, x.MUL(R(17), qv(), 0x7u), 0x7u);     // 0x1420 ibeq vi07, vi10 -> 0x14c0
                bool ex = vi07 == vi10;
                x.set(12, x.MUL(R(9), qv(), 0x7u), 0x7u);      // 0x1428
                R(19) = ld(vi02 + 10);
                ++verts;
                if (ex)
                    break;
                x.set(7, vmax(R(20), R(10)), 0x8u);            // 0x1430 ibne vi04, vi00 -> 0x1450
                adc = vi04 != 0;
                Q = vdiv(lane(R(7), 2), lane(R(20), 3));       // 0x1438
                R(21) = x.SUB(R(14), adc ? R(11) : R(10), 0xFu); // 0x1440 / 0x1450
                acc = x.MUL(R(3), one, 0xFu);                  // 0x1448 / 0x1458
                st(vi05 + 3, R(12), 0x7u);
                st(vi05 + 4, R(18), 0xFu);                     // 0x1460
                x.set(16, ld(vi07 + 8), 0x7u);                 // 0x1468
                R(17) = ftoi(R(21), 4);                        // 0x1470
                st(vi06 + 4, R(18), 0xFu);
                vi04 = ctx.ilw(vi07 + 8, 3);                   // 0x1478
                x.set(9, ld(vi07 + 9), 0x3u);                  // 0x1480
                x.set(13, vmin(R(7), R(12)), 0x8u);            // 0x1488
                vi02 = vi16(vi07 + 4);
                acc = blend(acc, x.MADD(R(4), bc(R(16), 0), acc, 0xBu), 0xBu); // 0x1490
                st(vi05 + 5, R(17), 0xFu);
                acc = blend(acc, x.MADD(R(5), bc(R(16), 1), acc, 0xBu), 0xBu); // 0x1498
                st(vi06 + 5, R(17), 0xFu);
                {
                    const V t = x.MADD(R(6), bc(R(16), 2), acc, 0xFu); // 0x14a0 maddz vf17 | lq vf16
                    R(16) = ld(vi07 + 10);
                    R(17) = t;
                }
                R(15) = ftoi(R(19), 0);                        // 0x14a8
                vi05 = vi16(vi05 + 6);
                x.set(13, x.MUL(R(20), qv(), 0x7u), 0x7u);     // 0x14b0 ibne vi02, vi10 -> 0x13b0
                ex = vi02 != vi10;
                x.set(14, x.MUL(R(8), qv(), 0x7u), 0x7u);      // 0x14b8
                vi06 = vi16(vi06 + 6);
                ++verts;
                if (!ex)
                    break;
            }
            vi[3] = vi03;
            vi[4] = vi04;
            vi[5] = vi05;
            vi[6] = vi06;
            ctx.cycles += 70u + 16u * verts;
            return litProjectEnd(x);
        }
        uint32_t litProjectEnd(Run &x)
        {
            Ctx &ctx = x.ctx;
            auto ld = [&](int32_t q) { return ctx.load(q); };
            int32_t *vi = x.g.vi;
            // 0x14c0: xgkick 0x3c3; vi07 = vi10; vi02 = 969.w; rotate; xgkick vi14; bal vi08, 0x2ef8 | vi14 = vi15
            if (!ctx.kick(0x3C3))
                return ~0u;
            const int32_t vi02 = ctx.ilw(969, 3);
            const int32_t a = vi[12], b = vi[13], c = vi[14];
            if (!ctx.kick(c))
                return ~0u;
            vi[2] = vi02;
            vi[7] = vi[10];
            vi[8] = 0x1510 / 8;
            vi[12] = b;
            vi[13] = c;
            vi[14] = a;
            vi[15] = a;
            // 0x2ef8 jr vi02 | 0x2f00 lq.yzw vf01, 967
            x.set(1, ld(967), 0xEu);
            const uint32_t target = static_cast<uint32_t>(static_cast<uint16_t>(vi02)) * 8u;
            if (target != 0x2F08u)
                return target == 0x2F18u || target == 0x2F68u || target == 0x2FB8u || target == 0x3008u || target == 0x30A8u ? target : ~0u;
            // 0x2f08 jr vi08 -> 0x1510 b 0x2c88 -> E-bit pair: vi15 = 0x3d
            vi[15] = 0x3D;
            return 0u;
        }

        // Shared set-up of the pair-by-pair passes below: short names for the registers and memory.
        struct Pass
        {
            Run &x;
            Ctx &ctx;
            int32_t *vi;
            V &acc;
            float &I;
            float &Q;
            explicit Pass(Run &run) : x(run), ctx(run.ctx), vi(run.g.vi), acc(run.g.acc), I(run.g.i), Q(run.g.q) {}
            VU_INLINE V &R(uint32_t n) { return x.g.r[n]; }
            VU_INLINE V ld(int32_t q) { return ctx.load(q); }
            VU_INLINE void st(int32_t q, V v, uint32_t m) { ctx.store(q, v, m); }
            VU_INLINE V iv() { return _mm_set1_ps(I); }
            VU_INLINE void set(uint32_t n, V v, uint32_t m) { x.set(n, v, m); }
            // mulax ACC, a, b.x / madday ACC, c, b.y (dest m); maddz of the third row is the caller's.
            VU_INLINE void acc2(V a, V c, V b, uint32_t m)
            {
                const V t = x.MUL(a, bc(b, 0), m);
                acc = blend(acc, x.MADD(c, bc(b, 1), t, m), m);
            }
        };

        // The first vertices of an extra pass by the loops of ps2_vu1_hle_bulk.h; the transcription goes on `first` vertices
        // further. PS2X_VU1_HLE_FX=0 turns them off.
        int32_t fxAhead(Run &x, bulk::Fx type)
        {
            static const bool on = []() { const char *v = std::getenv("PS2X_VU1_HLE_FX"); return !(v && v[0] == '0'); }();
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const int32_t *vi = x.g.vi;
            const int32_t first = on ? bulk::count(ctx, (vi[7] - vi[1]) / 4) : 0;
            if (first == 0)
                return 0;
            bulk::FxRows k;
            if (type == bulk::Fx::Specular)
            {
                k.r5 = x.ldq(968);
                k.r6 = x.ldq(969);
                k.r7 = x.ldq(970);
                k.r3 = x.ldq(971);
                k.r4 = x.MUL(blend(x.ADD(k.r3, bc(vf00, 3), 0x3u), k.r3, 0x4u), _mm_set1_ps(0.5f), 0x7u);
                const V c = x.MUL(x.MUL(_mm_set1_ps(96.0f), bc(x.ldq(973), 3), 0x7u), bc(k.r5, 3), 0x7u);
                k.colour = _mm_castps_si128(ftoi(vmin(c, _mm_set1_ps(255.0f)), 0));
            }
            else
            {
                k.r5 = x.ldq(972);
                k.r6 = x.ldq(973);
                k.r7 = x.ldq(974);
                k.r3 = x.ldq(975);
                k.r4 = x.SUB(vf00, _mm_shuffle_ps(k.r3, k.r3, _MM_SHUFFLE(3, 3, 3, 2)), 0x3u);
                const V c = x.MUL(x.MUL(_mm_set1_ps(192.0f), bc(k.r6, 3), 0x7u), bc(k.r7, 3), 0x7u);
                k.colour = _mm_castps_si128(ftoi(blend(vmin(c, _mm_set1_ps(255.0f)), _mm_set1_ps(std::bit_cast<float>(0x3EA8F5C3u)), 0x8u), 0));
            }
            const int32_t out = vi16(vi[14] + 1);
            if (!bulk::extraPassUsable(ctx, vi[1], vi[6], out, first, type, k))
                return 0;
            if (!bulk::extraPass(ctx, vi[1], vi[6], out, first, type, k))
            {
                ctx.bulkFailed = true;
                return 0;
            }
            ctx.cycles += 14u * static_cast<uint32_t>(first);
            return first;
        }

        // 0x3350 - 0x35a0 (bal target; pair by pair): environment-map pass. Texture coordinates from the normal (row
        // vectors 972-974) and the uv, colour from 973.w / 974.w, q and depth from the packet already built (vi06),
        // written to vi14.
        void runFxEnv(Run &x)
        {
            Pass p(x);
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V one = x.one;
            V &acc = p.acc;
            float &I = p.I;
            int32_t *vi = p.vi;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            const int32_t vi07 = vi[7];
            int32_t vi02, vi03, vi04, vi05 = vi[5];
            const int32_t first = fxAhead(x, bulk::Fx::Environment);
            x.set(5, p.ld(972), 0x3u);                          // 0x3350
            x.set(6, p.ld(973), 0x8u);
            R(3) = p.ld(975);
            vi03 = vi16(vi[1] + 4 * first);
            I = 192.0f;                                         // 0x3370
            x.set(9, vmax(vf00, p.iv()), 0x7u);
            I = std::bit_cast<float>(0x3EA8F5C3u);              // 0x3378 (0.33)
            x.set(9, vmin(vf00, p.iv()), 0x8u);                 // 0x3380
            x.set(16, p.ld(vi03 + 3), 0x7u);
            x.set(4, x.SUB(vf00, bc(R(3), 3), 0x2u), 0x2u);     // 0x3388
            x.set(4, x.SUB(vf00, bc(R(3), 2), 0x1u), 0x1u);     // 0x3390
            x.set(9, x.MUL(R(9), bc(R(6), 3), 0x7u), 0x7u);     // 0x3398
            x.set(6, p.ld(973), 0x3u);
            x.set(7, p.ld(974), 0x3u);
            p.acc2(R(5), R(6), R(16), 0x3u);                    // 0x33a0
            x.set(5, p.ld(vi03 + 1), 0xCu);
            vi02 = vi16(vi[6] + 3 * first);
            acc = blend(acc, x.MADD(R(7), bc(R(16), 2), acc, 0x3u), 0x3u); // 0x33b0
            x.set(11, p.ld(vi02), 0xCu);
            R(10) = vmax(R(9), R(9));                           // 0x33b8
            x.set(8, p.ld(974), 0x8u);
            p.st(vi[14], R(1), 0xEu);                           // 0x33c0
            x.set(1, x.MSUB(R(3), one, acc, 0x3u), 0x3u);
            acc = blend(acc, x.ADD(vf00, bc(R(5), 3), 0x2u), 0x2u); // 0x33c8
            x.set(13, x.MUL(R(4), bc(R(11), 2), 0x3u), 0x3u);   // 0x33d0
            R(16) = R(9);
            x.set(10, x.MUL(R(10), bc(R(8), 3), 0x7u), 0x7u);   // 0x33d8
            ctx.isw(vi[14], vi[9], 0x1u);
            x.set(12, x.ADD(R(1), bc(R(5), 2), 0x1u), 0x1u);    // 0x33e0
            vi04 = vi16(vi[14] + 1 + 3 * first);
            x.set(12, x.MADD(R(1), bc(R(3), 1), acc, 0x2u), 0x2u); // 0x33e8
            x.set(14, p.ld(vi03 + 7), 0x7u);
            x.set(17, x.MUL(R(16), bc(R(8), 3), 0x7u), 0x7u);   // 0x33f0
            I = 255.0f;
            x.set(10, vmin(R(10), p.iv()), 0x7u);               // 0x33f8
            x.set(15, p.ld(vi03 + 5), 0xCu);
            uint32_t verts = 0;
            for (;;)
            {
                R(18) = vmax(R(9), R(9));                       // 0x3400
                x.set(11, x.MUL(R(12), R(13), 0x3u), 0x3u);
                p.acc2(R(5), R(6), R(14), 0x3u);                // 0x3410
                R(10) = ftoi(R(10), 0);                         // 0x3418
                x.set(1, p.ld(vi02 + 3), 0xCu);                 // 0x3420
                acc = blend(acc, x.MADD(R(7), bc(R(14), 2), acc, 0x3u), 0x3u); // 0x3428
                x.set(15, x.MSUB(R(3), one, acc, 0x3u), 0x3u);  // 0x3430
                x.set(8, p.ld(vi03 + 11), 0x7u);
                acc = blend(acc, x.ADD(vf00, bc(R(15), 3), 0x2u), 0x2u); // 0x3438
                x.set(3, p.ld(vi03 + 9), 0xCu);
                x.set(19, x.MUL(R(4), bc(R(1), 2), 0x3u), 0x3u); // 0x3440
                x.set(16, vmin(R(17), p.iv()), 0x7u);           // 0x3448
                vi05 = vi16(vi03 + 4);
                x.set(15, x.ADD(R(15), bc(R(15), 2), 0x1u), 0x1u); // 0x3450
                p.st(vi04, R(11), 0xFu);
                x.set(15, x.MADD(R(15), bc(R(3), 1), acc, 0x2u), 0x2u); // 0x3458 ibeq vi05, vi07 -> 0x3598
                x.set(20, x.MUL(R(18), bc(R(8), 3), 0x7u), 0x7u); // 0x3460
                p.st(vi04 + 1, R(10), 0xFu);
                ++verts;
                if (vi05 == vi07)
                    break;
                {
                    const V i14 = ftoi(R(16), 0);               // 0x3468
                    R(21) = vmax(R(9), R(9));                   // 0x3470
                    x.set(1, x.MUL(R(15), R(19), 0x3u), 0x3u);  // 0x3478
                    p.acc2(R(5), R(6), R(8), 0x3u);             // 0x3480
                    x.set(11, p.ld(vi02 + 6), 0xCu);            // 0x3488
                    acc = blend(acc, x.MADD(R(7), bc(R(8), 2), acc, 0x3u), 0x3u); // 0x3490
                    x.set(8, x.MSUB(R(3), one, acc, 0x3u), 0x3u); // 0x3498
                    x.set(12, p.ld(vi05 + 11), 0x7u);
                    acc = blend(acc, x.ADD(vf00, bc(R(3), 3), 0x2u), 0x2u); // 0x34a0
                    R(14) = blend(i14, x.MUL(R(4), bc(R(11), 2), 0x3u), 0x3u); // 0x34a8
                    p.st(vi04 + 4, i14, 0xFu);
                }
                x.set(18, vmin(R(20), p.iv()), 0x7u);           // 0x34b0
                vi03 = vi16(vi05 + 4);
                x.set(13, x.ADD(R(8), bc(R(3), 2), 0x1u), 0x1u); // 0x34b8
                x.set(4, p.ld(vi05 + 9), 0xCu);
                x.set(13, x.MADD(R(8), bc(R(3), 1), acc, 0x2u), 0x2u); // 0x34c0 ibeq vi03, vi07 -> 0x3598
                x.set(17, x.MUL(R(21), bc(R(8), 3), 0x7u), 0x7u); // 0x34c8
                p.st(vi04 + 3, R(1), 0xFu);
                ++verts;
                if (vi03 == vi07)
                    break;
                {
                    const V i19 = ftoi(R(18), 0);               // 0x34d0
                    R(10) = vmax(R(9), R(9));                   // 0x34d8
                    x.set(11, x.MUL(R(13), R(14), 0x3u), 0x3u); // 0x34e0
                    p.acc2(R(5), R(6), R(12), 0x3u);            // 0x34e8
                    x.set(1, p.ld(vi02 + 9), 0xCu);             // 0x34f0
                    acc = blend(acc, x.MADD(R(7), bc(R(12), 2), acc, 0x3u), 0x3u); // 0x34f8
                    x.set(1, x.MSUB(R(3), one, acc, 0x3u), 0x3u); // 0x3500
                    x.set(8, p.ld(vi03 + 11), 0x7u);
                    acc = blend(acc, x.ADD(vf00, bc(R(4), 3), 0x2u), 0x2u); // 0x3508
                    R(19) = blend(i19, x.MUL(R(4), bc(R(1), 2), 0x3u), 0x3u); // 0x3510
                    p.st(vi04 + 7, i19, 0xFu);
                }
                x.set(21, vmin(R(17), p.iv()), 0x7u);           // 0x3518
                vi05 = vi16(vi03 + 4);
                x.set(15, x.ADD(R(1), bc(R(4), 2), 0x1u), 0x1u); // 0x3520
                x.set(3, p.ld(vi03 + 9), 0xCu);
                x.set(15, x.MADD(R(1), bc(R(3), 1), acc, 0x2u), 0x2u); // 0x3528 ibeq vi05, vi07 -> 0x3598
                x.set(20, x.MUL(R(10), bc(R(8), 3), 0x7u), 0x7u); // 0x3530
                p.st(vi04 + 6, R(11), 0xFu);
                ++verts;
                if (vi05 == vi07)
                    break;
                R(14) = ftoi(R(21), 0);                         // 0x3538
                p.acc2(R(5), R(6), R(8), 0x3u);                 // 0x3540
                x.set(11, p.ld(vi02 + 12), 0xCu);
                R(16) = R(9);                                   // 0x3548
                acc = blend(acc, x.MADD(R(7), bc(R(8), 2), acc, 0x3u), 0x3u); // 0x3550
                vi03 = vi16(vi05 + 4);
                x.set(11, x.MSUB(R(3), one, acc, 0x3u), 0x3u);  // 0x3558
                vi02 = vi16(vi02 + 12);
                x.set(13, x.MUL(R(4), bc(R(11), 2), 0x3u), 0x3u); // 0x3560
                p.st(vi04 + 10, R(14), 0xFu);
                x.set(1, x.MUL(R(15), R(19), 0x3u), 0x3u);      // 0x3568
                x.set(15, p.ld(vi05 + 9), 0xCu);
                acc = blend(acc, x.ADD(vf00, bc(R(3), 3), 0x2u), 0x2u); // 0x3570
                x.set(14, p.ld(vi05 + 11), 0x7u);
                x.set(12, x.ADD(R(11), bc(R(3), 2), 0x1u), 0x1u); // 0x3578
                vi04 = vi16(vi04 + 12);
                x.set(12, x.MADD(R(11), bc(R(3), 1), acc, 0x2u), 0x2u); // 0x3580
                x.set(17, x.MUL(R(16), bc(R(8), 3), 0x7u), 0x7u); // 0x3588 ibne vi03, vi07 -> 0x3400
                x.set(10, vmin(R(20), p.iv()), 0x7u);           // 0x3590
                p.st(vi04 - 3, R(1), 0xFu);
                ++verts;
                if (vi03 == vi07)
                    break;
            }
            vi[2] = vi02;
            vi[3] = vi03;
            vi[4] = vi04;
            vi[5] = vi05;
            ctx.cycles += 24u + 14u * verts;
        }

        // 0x35a8 - 0x38c8 (bal target; pair by pair): specular pass. The light direction (971) reflected in the normal
        // gives the texture coordinate; vertices whose reflection points away (sign z of the MSUB four pairs before each
        // FMAND) get colour 0 instead of 973.w * 968.w. vi10-13 are saved to 1012, as the microcode does.
        void runFxSpecular(Run &x)
        {
            Pass p(x);
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            V &acc = p.acc;
            float &I = p.I;
            int32_t *vi = p.vi;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            auto signZ = [](V v) { return (_mm_movemask_ps(v) & 4) != 0; };
            // addaz.x ACC, v, v.z / maddy.x d, vf01, v.y
            auto sum = [&](uint32_t d, uint32_t v)
            {
                acc = blend(acc, x.ADD(R(v), bc(R(v), 2), 0x1u), 0x1u);
                x.set(d, x.MADD(R(1), bc(R(v), 1), acc, 0x1u), 0x1u);
            };
            const int32_t vi07 = vi[7];
            const int32_t first = fxAhead(x, bulk::Fx::Specular);
            int32_t vi02, vi03, vi04, vi05 = vi[5], vi06 = vi16(vi[6] + 3 * first);
            x.set(1, x.ADD(vf00, bc(vf00, 3), 0x1u), 0x1u);     // 0x35a8
            x.set(3, p.ld(971), 0x7u);
            x.set(4, vmax(R(3), R(3)), 0x4u);                   // 0x35b0
            x.set(6, p.ld(969), 0x7u);
            x.set(4, x.ADD(R(3), bc(vf00, 3), 0x3u), 0x3u);     // 0x35b8
            x.set(5, p.ld(968), 0x7u);
            vi02 = vi16(vi[1] + 4 * first);
            I = 0.5f;                                           // 0x35c8
            x.set(9, p.ld(vi02 + 3), 0x7u);
            x.set(4, x.MUL(R(4), p.iv(), 0x7u), 0x7u);          // 0x35d8
            I = 96.0f;
            x.set(8, vmax(vf00, p.iv()), 0x7u);                 // 0x35e0
            x.set(6, p.ld(973), 0x8u);
            x.set(7, p.ld(970), 0x7u);
            p.acc2(R(5), R(6), R(9), 0x7u);                     // 0x35f0
            x.set(14, p.ld(vi02 + 7), 0x7u);
            x.set(8, x.MUL(R(8), bc(R(6), 3), 0x7u), 0x7u);     // 0x3600
            x.set(6, p.ld(968), 0x8u);
            x.set(9, x.MADD(R(7), bc(R(9), 2), acc, 0x7u), 0x7u); // 0x3608
            p.acc2(R(5), R(6), R(14), 0x7u);                    // 0x3610 / 0x3628
            x.set(8, x.MUL(R(8), bc(R(6), 3), 0x7u), 0x7u);     // 0x3618
            x.set(11, x.MUL(R(9), R(3), 0x7u), 0x7u);           // 0x3620
            x.set(3, p.ld(vi02 + 2), 0x8u);
            I = 255.0f;
            x.set(14, x.MADD(R(7), bc(R(14), 2), acc, 0x7u), 0x7u); // 0x3630
            x.set(16, p.ld(vi06), 0x4u);
            x.set(8, vmin(R(8), p.iv()), 0x7u);                 // 0x3638
            vi03 = vi16(vi[14] + 1 + 3 * first);
            p.st(vi[14], R(1), 0xEu);                           // 0x3640
            sum(16, 11);
            x.set(12, p.ld(vi06 + 3), 0x4u);
            x.set(9, ftoi(R(3), 0), 0x8u);                      // 0x3650
            x.set(16, p.ld(vi02 + 10), 0x8u);
            x.set(8, ftoi(R(8), 0), 0x7u);                      // 0x3658
            x.set(11, p.ld(vi02 + 6), 0x8u);
            x.set(11, x.MUL(R(14), R(3), 0x7u), 0x7u);          // 0x3660
            ctx.isw(1012, vi[11], 0x2u);
            x.set(10, x.MUL(R(9), bc(R(16), 0), 0x7u), 0x7u);   // 0x3668
            ctx.isw(1012, vi[10], 0x1u);
            acc = blend(acc, x.MUL(R(4), bc(R(16), 2), 0x7u), 0x7u); // 0x3670
            x.set(17, p.ld(vi06 + 6), 0x4u);
            x.set(18, vmax(R(8), R(8)), 0x7u);                  // 0x3678
            ctx.isw(1012, vi[12], 0x4u);
            x.set(9, vmax(R(8), R(8)), 0x7u);                   // 0x3680
            x.set(19, p.ld(vi02 + 11), 0x7u);
            x.set(10, x.MSUB(R(10), bc(R(16), 2), acc, 0x7u), 0x7u); // 0x3688
            bool lit = signZ(R(10));
            ctx.isw(vi[14], vi[9], 0x1u);
            sum(15, 11);                                        // 0x3690
            ctx.isw(1012, vi[13], 0x8u);
            p.acc2(R(5), R(6), R(19), 0x7u);                    // 0x36a0
            x.set(13, R(8), 0x7u);
            vi04 = lit ? 0x20 : 0;                              // 0x36a8 fmand
            x.set(19, x.MADD(R(7), bc(R(19), 2), acc, 0x7u), 0x7u); // 0x36b0
            x.set(10, R(16), 0x4u);
            uint32_t verts = 0;
            for (;;)
            {
                x.set(11, x.MUL(R(14), bc(R(15), 0), 0x7u), 0x7u); // 0x36b8 ibeq vi04, vi00
                x.set(16, x.MUL(R(19), R(3), 0x7u), 0x7u);      // 0x36c0
                x.set(1, p.ld(vi02 + 14), 0x8u);
                p.st(vi03 + 1, vi04 ? R(9) : vf00, 0xFu);
                acc = blend(acc, x.MUL(R(4), bc(R(12), 2), 0x7u), 0x7u); // 0x36e8
                x.set(14, p.ld(vi02 + 15), 0x7u);
                x.set(20, x.MSUB(R(11), bc(R(12), 2), acc, 0x7u), 0x7u); // 0x36f0
                lit = signZ(R(20));
                vi05 = vi16(vi02 + 4);
                sum(9, 16);                                     // 0x36f8
                x.set(1, p.ld(vi06 + 9), 0x4u);
                p.acc2(R(5), R(6), R(14), 0x7u);                // 0x3708
                vi06 = vi16(vi06 + 3);
                vi04 = lit ? 0x20 : 0;
                x.set(14, x.MADD(R(7), bc(R(14), 2), acc, 0x7u), 0x7u); // 0x3718
                x.set(20, R(12), 0x4u);
                x.set(15, vmax(R(8), R(8)), 0x7u);              // 0x3720 ibeq vi05, vi07 -> 0x38a0
                x.set(13, ftoi(R(11), 0), 0x8u);                // 0x3728
                p.st(vi03, R(10), 0x7u);
                ++verts;
                if (vi05 == vi07)
                    break;
                x.set(10, x.MUL(R(14), R(3), 0x7u), 0x7u);      // 0x3730 ibeq vi04, vi00
                x.set(11, x.MUL(R(19), bc(R(9), 0), 0x7u), 0x7u); // 0x3738
                x.set(3, p.ld(vi05 + 14), 0x8u);
                p.st(vi03 + 4, vi04 ? R(13) : vf00, 0xFu);
                x.set(19, p.ld(vi05 + 15), 0x7u);               // 0x3760
                x.set(9, vmax(R(8), R(8)), 0x7u);
                vi04 = vi16(vi05 + 4);
                sum(12, 10);                                    // 0x3760 / 0x3770
                acc = blend(acc, x.MUL(R(4), bc(R(17), 2), 0x7u), 0x7u); // 0x3778
                x.set(16, p.ld(vi06 + 9), 0x4u);
                x.set(21, x.MSUB(R(11), bc(R(17), 2), acc, 0x7u), 0x7u); // 0x3780
                lit = signZ(R(21));
                vi06 = vi16(vi06 + 3);
                p.acc2(R(5), R(6), R(19), 0x7u);                // 0x3788
                x.set(21, R(17), 0x4u);
                p.st(vi03 + 3, R(20), 0x7u);                    // 0x3790
                x.set(19, x.MADD(R(7), bc(R(19), 2), acc, 0x7u), 0x7u); // 0x3798 ibeq vi04, vi07 -> 0x38a0
                x.set(18, ftoi(R(16), 0), 0x8u);                // 0x37a0
                vi02 = lit ? 0x20 : 0;
                ++verts;
                if (vi04 == vi07)
                    break;
                x.set(17, x.MUL(R(19), R(3), 0x7u), 0x7u);      // 0x37a8 ibeq vi02, vi00
                x.set(10, x.MUL(R(14), bc(R(12), 0), 0x7u), 0x7u); // 0x37b0
                x.set(11, p.ld(vi04 + 14), 0x8u);
                p.st(vi03 + 7, vi02 ? R(18) : vf00, 0xFu);
                x.set(14, p.ld(vi04 + 15), 0x7u);               // 0x37d8
                x.set(13, vmax(R(8), R(8)), 0x7u);
                vi05 = vi16(vi04 + 4);
                sum(11, 17);                                    // 0x37d8 / 0x37e8
                acc = blend(acc, x.MUL(R(4), bc(R(1), 2), 0x7u), 0x7u); // 0x37f0
                x.set(12, p.ld(vi06 + 9), 0x4u);
                x.set(20, x.MSUB(R(10), bc(R(1), 2), acc, 0x7u), 0x7u); // 0x37f8
                lit = signZ(R(20));
                vi06 = vi16(vi06 + 3);
                p.acc2(R(5), R(6), R(14), 0x7u);                // 0x3800
                x.set(20, R(1), 0x4u);
                p.st(vi03 + 6, R(21), 0x7u);                    // 0x3808
                x.set(14, x.MADD(R(7), bc(R(14), 2), acc, 0x7u), 0x7u); // 0x3810 ibeq vi05, vi07 -> 0x38a0
                x.set(15, ftoi(R(1), 0), 0x8u);                 // 0x3818
                vi02 = lit ? 0x20 : 0;
                ++verts;
                if (vi05 == vi07)
                    break;
                x.set(21, x.MUL(R(19), bc(R(11), 0), 0x7u), 0x7u); // 0x3820 ibeq vi02, vi00
                x.set(22, x.MUL(R(14), R(3), 0x7u), 0x7u);      // 0x3828
                x.set(16, p.ld(vi05 + 14), 0x8u);
                p.st(vi03 + 10, vi02 ? R(15) : vf00, 0xFu);
                x.set(19, p.ld(vi05 + 15), 0x7u);               // 0x3850
                sum(15, 22);
                vi02 = vi16(vi05 + 4);
                acc = blend(acc, x.MUL(R(4), bc(R(16), 2), 0x7u), 0x7u); // 0x3860
                x.set(10, x.MSUB(R(21), bc(R(16), 2), acc, 0x7u), 0x7u); // 0x3868
                lit = signZ(R(10));
                x.set(17, p.ld(vi06 + 9), 0x4u);
                vi06 = vi16(vi06 + 3);
                x.set(18, vmax(R(8), R(8)), 0x7u);              // 0x3878
                x.set(10, R(16), 0x4u);
                p.acc2(R(5), R(6), R(19), 0x7u);                // 0x3880
                p.st(vi03 + 9, R(20), 0x7u);
                vi04 = lit ? 0x20 : 0;                          // 0x3888
                x.set(19, x.MADD(R(7), bc(R(19), 2), acc, 0x7u), 0x7u); // 0x3890 ibne vi02, vi07 -> 0x36b8
                x.set(9, ftoi(R(3), 0), 0x8u);                  // 0x3898
                vi03 = vi16(vi03 + 12);
                ++verts;
                if (vi02 == vi07)
                    break;
            }
            vi[2] = vi02;
            vi[3] = vi03;
            vi[4] = vi04;
            vi[5] = vi05;
            vi[6] = vi06;
            vi[10] = ctx.ilw(1012, 0);                          // 0x38a0
            vi[11] = ctx.ilw(1012, 1);
            vi[12] = ctx.ilw(1012, 2);
            vi[13] = ctx.ilw(1012, 3);
            ctx.cycles += 50u + 17u * verts;
        }

        // 0x3148 - 0x3340 (bal target; pair by pair): reflection by the normal alone. Texture coordinates from the normal
        // (row vectors 972-974, offset and scale 975) times q of the packet already built (vi06), one colour from 973.w /
        // 974.w; written to vi14, whose positions are there already.
        void runFxChrome(Run &x)
        {
            Pass p(x);
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V one = x.one;
            V &acc = p.acc;
            int32_t *vi = p.vi;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            const V k192 = _mm_set1_ps(192.0f), k255 = _mm_set1_ps(255.0f);
            float third;
            {
                const uint32_t bits = 0x3EA8F5C3u;
                std::memcpy(&third, &bits, 4);
            }
            const int32_t vi07 = vi[7], out = vi[14];
            const int32_t first = fxAhead(x, bulk::Fx::Chrome);
            int32_t vi03 = vi16(vi[1] + 4 * first), vi02 = vi16(vi[6] + 3 * first), vi04, vi05 = vi[5];
            p.set(5, p.ld(973), 0x8u);                            // 0x3148
            p.set(5, p.ld(972), 0x3u);
            R(3) = p.ld(975);                                   // 0x3158
            p.set(9, vmax(vf00, k192), 0x7u);                   // 0x3170
            p.set(10, p.ld(vi16(vi03 + 3)), 0x7u);
            p.set(9, vmin(vf00, _mm_set1_ps(third)), 0x8u);     // 0x3180
            p.set(6, p.ld(973), 0x3u);
            p.set(4, x.SUB(vf00, bc(R(3), 3), 0x2u), 0x2u);     // 0x3188
            p.set(7, p.ld(974), 0x3u);
            p.set(9, x.MUL(R(9), bc(R(5), 3), 0x7u), 0x7u);     // 0x3190
            // mulax.xy ACC, vf05, n.x / madday.xy vf06, n.y / maddaz.xy vf07, n.z
            const auto rows = [&](V n)
            {
                V t = x.MUL(R(5), bc(n, 0), 0x3u);
                t = x.MADD(R(6), bc(n, 1), t, 0x3u);
                acc = blend(acc, x.MADD(R(7), bc(n, 2), t, 0x3u), 0x3u);
            };
            rows(R(10));                                        // 0x3198 - 0x31a8
            R(10) = vmax(R(9), R(9));                           // 0x31b0
            p.set(8, p.ld(974), 0x8u);
            p.set(4, x.SUB(vf00, bc(R(3), 2), 0x1u), 0x1u);     // 0x31b8
            p.set(11, p.ld(vi02), 0xCu);
            R(15) = R(9);
            p.st(out, R(1), 0xEu);                              // 0x31c8
            p.set(1, x.MSUB(R(3), one, acc, 0x3u), 0x3u);
            p.set(10, x.MUL(R(10), bc(R(8), 3), 0x7u), 0x7u);
            p.set(13, x.MUL(R(4), bc(R(11), 2), 0x3u), 0x3u);   // 0x31d8
            p.set(14, p.ld(vi16(vi03 + 7)), 0x7u);
            p.set(16, x.MUL(R(15), bc(R(8), 3), 0x7u), 0x7u);
            ctx.isw(out, vi[9], 0x1u);
            p.set(12, x.ADD(vf00, R(1), 0x3u), 0x3u);           // 0x31e8
            p.set(10, vmin(R(10), k255), 0x7u);
            vi04 = vi16(out + 1 + 3 * first);
            uint32_t verts = 0;
            for (;;)
            {
                rows(R(14));                                    // 0x31f8 - 0x3218
                p.set(11, x.MUL(R(12), R(13), 0x3u), 0x3u);     // 0x3208
                R(17) = R(9);
                R(10) = ftoi(R(10), 0);
                p.set(1, p.ld(vi16(vi02 + 3)), 0xCu);
                p.set(8, p.ld(vi16(vi03 + 11)), 0x7u);
                p.set(1, x.MSUB(R(3), one, acc, 0x3u), 0x3u);   // 0x3220
                p.set(15, vmin(R(16), k255), 0x7u);
                vi05 = vi16(vi03 + 4);
                p.set(19, x.MUL(R(4), bc(R(1), 2), 0x3u), 0x3u); // 0x3230
                p.st(vi04, R(11), 0xFu);
                p.set(20, x.MUL(R(17), bc(R(8), 3), 0x7u), 0x7u); // 0x3238 ibeq vi05, vi07 -> 0x3340
                p.set(18, x.ADD(vf00, R(1), 0x3u), 0x3u);       // 0x3240
                p.st(vi16(vi04 + 1), R(10), 0xFu);
                ++verts;
                if (vi05 == vi07)
                    break;
                rows(R(8));                                     // 0x3248 - 0x3268
                R(15) = ftoi(R(15), 0);                         // 0x3258
                R(21) = R(9);
                p.set(1, x.MUL(R(18), R(19), 0x3u), 0x3u);      // 0x3260
                p.set(11, p.ld(vi16(vi02 + 6)), 0xCu);
                p.set(12, p.ld(vi16(vi05 + 11)), 0x7u);
                p.set(11, x.MSUB(R(3), one, acc, 0x3u), 0x3u);  // 0x3270
                p.set(17, vmin(R(20), k255), 0x7u);
                vi03 = vi16(vi05 + 4);
                p.set(14, x.MUL(R(4), bc(R(11), 2), 0x3u), 0x3u); // 0x3280
                p.st(vi16(vi04 + 4), R(15), 0xFu);
                p.set(16, x.MUL(R(21), bc(R(8), 3), 0x7u), 0x7u); // 0x3288 ibeq vi03, vi07 -> 0x3340
                p.set(13, x.ADD(vf00, R(11), 0x3u), 0x3u);      // 0x3290
                p.st(vi16(vi04 + 3), R(1), 0xFu);
                ++verts;
                if (vi03 == vi07)
                    break;
                rows(R(12));                                    // 0x3298 - 0x32b8
                R(17) = ftoi(R(17), 0);                         // 0x32a8
                R(10) = R(9);
                p.set(11, x.MUL(R(13), R(14), 0x3u), 0x3u);     // 0x32b0
                p.set(1, p.ld(vi16(vi02 + 9)), 0xCu);
                p.set(8, p.ld(vi16(vi03 + 11)), 0x7u);
                p.set(1, x.MSUB(R(3), one, acc, 0x3u), 0x3u);   // 0x32c0
                p.set(21, vmin(R(16), k255), 0x7u);
                vi05 = vi16(vi03 + 4);
                p.set(19, x.MUL(R(4), bc(R(1), 2), 0x3u), 0x3u); // 0x32d0
                p.st(vi16(vi04 + 7), R(17), 0xFu);
                p.set(20, x.MUL(R(10), bc(R(8), 3), 0x7u), 0x7u); // 0x32d8 ibeq vi05, vi07 -> 0x3340
                p.set(18, x.ADD(vf00, R(1), 0x3u), 0x3u);       // 0x32e0
                p.st(vi16(vi04 + 6), R(11), 0xFu);
                ++verts;
                if (vi05 == vi07)
                    break;
                rows(R(8));                                     // 0x32e8 - 0x3308
                p.set(11, p.ld(vi16(vi02 + 12)), 0xCu);
                R(16) = ftoi(R(21), 0);                         // 0x32f8
                R(15) = R(9);
                p.set(1, x.MUL(R(18), R(19), 0x3u), 0x3u);      // 0x3300
                p.set(14, p.ld(vi16(vi05 + 11)), 0x7u);
                p.set(11, x.MSUB(R(3), one, acc, 0x3u), 0x3u);  // 0x3310
                vi03 = vi16(vi05 + 4);
                vi02 = vi16(vi02 + 12);
                p.set(10, vmin(R(20), k255), 0x7u);             // 0x3320
                p.st(vi16(vi04 + 10), R(16), 0xFu);
                p.set(13, x.MUL(R(4), bc(R(11), 2), 0x3u), 0x3u); // 0x3328
                p.st(vi16(vi04 + 9), R(1), 0xFu);
                p.set(12, x.ADD(vf00, R(11), 0x3u), 0x3u);      // 0x3330 ibne vi03, vi07 -> 0x31f8
                p.set(16, x.MUL(R(15), bc(R(8), 3), 0x7u), 0x7u); // 0x3338
                vi04 = vi16(vi04 + 12);
                ++verts;
                if (vi03 == vi07)
                    break;
            }
            p.I = 255.0f;
            vi[2] = vi02;
            vi[3] = vi03;
            vi[4] = vi04;
            vi[5] = vi05;
            ctx.cycles += 24u + 11u * verts;
        }

        // Extra passes entered at 0x2ef8: 0x2f18 (chrome), 0x2f68 (environment map), 0x2fb8 (specular), 0x3008 (chrome, then
        // specular) and 0x30a8 (environment map, then specular). Each pass builds a packet at vi14, kicks its context packet
        // (0x3c0 / 0x3bd) and vi14 and rotates the buffers; the caller goes on at vi08 (0x1510: the end of the run, or the
        // clipper's 0x1ef0). False for another pc or a kick the engines would stop on.
        bool knownFxPass(uint32_t pc) { return pc == 0x2F18u || pc == 0x2F68u || pc == 0x2FB8u || pc == 0x3008u || pc == 0x30A8u; }
        bool runFxPasses(Run &x, uint32_t pc)
        {
            Ctx &ctx = x.ctx;
            int32_t *vi = x.g.vi;
            if (!knownFxPass(pc))
                return false;
            if (pc != 0x2FB8u)
            {
                const bool chrome = pc == 0x2F18u || pc == 0x3008u;
                vi[15] = static_cast<int32_t>(pc + 0x10u) / 8;
                vi[6] = vi16(vi[13] + 1);
                if (chrome)
                    runFxChrome(x);
                else
                    runFxEnv(x);
                if (ctx.bulkFailed || !ctx.kick(0x3C0) || !ctx.kick(vi[14]))
                    return false;
                const int32_t a = vi[12], b = vi[13], c = vi[14];
                if (pc == 0x2F18u || pc == 0x2F68u)
                {
                    vi[2] = 0x3C0;
                    vi[12] = b;
                    vi[13] = c;
                    vi[14] = a;
                    vi[15] = 0x3D; // 0x2c88
                    ctx.cycles += 20u;
                    return true;
                }
                vi[13] = a;
                vi[12] = c;
                vi[14] = b;
                x.set(1, ctx.load(967), 0xEu);
                vi[6] = vi16(vi[14] + 1);
                vi[15] = static_cast<int32_t>(pc + 0x60u) / 8;
            }
            else
            {
                vi[6] = vi16(vi[13] + 1);
                vi[15] = 0x2FC8 / 8;
            }
            runFxSpecular(x);
            vi[2] = 0x3BD;
            if (ctx.bulkFailed || !ctx.kick(0x3BD) || !ctx.kick(vi[14]))
                return false;
            const int32_t a = vi[12], b = vi[13], c = vi[14];
            vi[12] = b;
            vi[13] = c;
            vi[14] = a;
            vi[15] = 0x3D; // 0x2c88
            ctx.cycles += 30u;
            return true;
        }

        // The variant of the lit pipeline without extra passes ("lit", gameplay e015caa1): 0x11b0 - 0x13c8, projection
        // without clipping (path 0x236, pair by pair): GIF tag + STQ / RGBA / XYZF2-3 per vertex in vi14, XGKICK of the
        // packet at 0x3cd and of vi14, buffer swap. False on a kick the engines would stop on.
        bool litProjectPlainEnd(Run &x);
        bool runLitProjectPlain(Run &x)
        {
            Pass p(x);
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            const V one = x.one;
            V &acc = p.acc;
            float &I = p.I;
            float &Q = p.Q;
            int32_t *vi = p.vi;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            auto qv = [&]() { return _mm_set1_ps(Q); };
            vi[11] = static_cast<int32_t>(ctx.s.top & 0x3FFu); // 0xf80 xtop vi11
            const int32_t vi10 = vi[10];
            x.set(1, p.ld(1018), 0xEu);                         // 0x11b0
            vi[8] = vi16(0x8000);
            vi[9] = vi16(vi[8] | vi[9]);
            x.set(3, vmax(R(31), R(31)), 0x7u);                 // 0x11d0
            x.set(7, p.ld(1014), 0xCu);
            x.set(4, vmax(R(28), R(28)), 0x3u);                 // 0x11d8
            x.set(6, vmax(R(30), R(30)), 0x7u);                 // 0x11e0
            I = 255.0f;
            acc = blend(acc, x.MUL(vf00, p.iv(), 0x8u), 0x8u);  // 0x11e8
            const V z7 = bc(R(7), 2);
            x.set(3, x.MUL(R(31), z7, 0x8u), 0x8u);             // 0x11f0
            x.set(4, x.MUL(R(28), z7, 0x8u), 0x8u);
            x.set(5, x.MUL(R(29), z7, 0x8u), 0x8u);
            x.set(6, x.MUL(R(30), z7, 0x8u), 0x8u);             // 0x1208
            int32_t vi02 = vi[11];
            x.set(10, x.MUL(R(7), z7, 0x8u), 0x8u);             // 0x1210
            x.set(13, p.ld(vi02), 0x7u);
            x.set(10, x.SUB(vf00, R(2), 0x7u), 0x7u);           // 0x1218
            x.set(5, R(29), 0x3u);
            x.set(12, x.MADD(R(7), z7, acc, 0x8u), 0x8u);       // 0x1220
            const int32_t first = bulk::count(ctx, vi[9] & 0x3FF);
            if (first != 0)
            {
                R(11) = x.MSUB(vf00, _mm_set1_ps(2048.5f), R(10), 0xFu);
                if (!bulk::project<4>(ctx, vi02, vi[14] + 1, -1, first, x.g.r))
                {
                    ctx.bulkFailed = true;
                    return false;
                }
                vi02 = vi16(vi02 + 4 * first);
                x.set(13, p.ld(vi02), 0x7u);
                ctx.cycles += 13u * static_cast<uint32_t>(first);
            }
            x.set(12, p.ld(vi02 + 4), 0x7u);                    // 0x1228
            // mulaw.xyzw ACC, vf03, vf00w; maddax.xyw ACC, vf04, vx; madday.xyw ACC, vf05, vy; maddz.xyzw d, vf06, vz
            auto xf = [&](V v)
            {
                V a = x.MUL(R(3), one, 0xFu);
                a = blend(a, x.MADD(R(4), bc(v, 0), a, 0xBu), 0xBu);
                a = blend(a, x.MADD(R(5), bc(v, 1), a, 0xBu), 0xBu);
                acc = a;
                return x.MADD(R(6), bc(v, 2), a, 0xFu);
            };
            R(15) = p.ld(vi02 + 2);                             // 0x1238
            R(13) = xf(R(13));                                  // 0x1228 - 0x1240
            I = 2048.5f;
            acc = x.MUL(R(10), one, 0xFu);                      // 0x1248
            x.set(9, p.ld(vi02 + 5), 0x3u);
            R(11) = x.MSUB(vf00, p.iv(), acc, 0xFu);            // 0x1250
            int32_t vi04 = ctx.ilw(vi02 + 4, 3);
            R(15) = ftoi(R(15), 0);                             // 0x1258
            Q = vdiv(lane(R(7), 2), lane(R(13), 3));
            x.set(13, vmax(R(13), R(10)), 0x8u);                // 0x1260
            R(16) = p.ld(vi02 + 6);
            int32_t vi03 = ctx.ilw(vi02, 3);                    // 0x1268
            R(17) = xf(R(12));                                  // 0x1268 - 0x1280
            x.set(8, bc(vf00, 3), 0x4u);                        // 0x1270 mr32.z vf08, vf00
            x.set(8, p.ld(vi02 + 1), 0x3u);                     // 0x1278
            p.st(vi[14], R(1), 0xEu);                           // 0x1280
            x.set(13, vmin(R(13), R(12)), 0x8u);                // 0x1288
            ctx.isw(vi[14], vi[9], 0x1u);
            x.set(13, x.MUL(R(13), qv(), 0x7u), 0x7u);          // 0x1290
            x.set(9, bc(vf00, 3), 0x4u);                        // mr32.z vf09, vf00
            x.set(14, x.MUL(R(8), qv(), 0x7u), 0x7u);           // 0x1298
            int32_t vi05 = vi16(vi[14] + 1 + 3 * first);
            int32_t vi06 = vi[6];
            uint32_t verts = 0;
            for (;;)
            {
                x.set(7, vmax(R(17), R(10)), 0x8u);             // 0x12a0 ibne vi03, vi00 -> 0x12c0
                Q = vdiv(lane(R(7), 2), lane(R(17), 3));        // 0x12a8
                R(13) = x.SUB(R(13), vi03 != 0 ? R(11) : R(10), 0xFu); // 0x12b0 / 0x12c0
                acc = x.MUL(R(3), one, 0xFu);                   // 0x12b8 / 0x12c8
                p.st(vi05, R(14), 0x7u);
                x.set(12, p.ld(vi02 + 8), 0x7u);                // 0x12d0
                R(20) = ftoi(R(13), 4);                         // 0x12d8
                x.set(14, vmin(R(7), R(12)), 0x8u);             // 0x12e0
                vi03 = ctx.ilw(vi02 + 8, 3);
                acc = blend(acc, x.MADD(R(4), bc(R(12), 0), acc, 0xBu), 0xBu); // 0x12e8
                x.set(8, p.ld(vi02 + 9), 0x3u);
                acc = blend(acc, x.MADD(R(5), bc(R(12), 1), acc, 0xBu), 0xBu); // 0x12f0
                vi06 = vi16(vi02 + 4);
                p.st(vi05 + 2, R(20), 0xFu);                    // 0x12f8
                R(20) = x.MADD(R(6), bc(R(12), 2), acc, 0xFu);
                R(18) = ftoi(R(16), 0);                         // 0x1300
                p.st(vi05 + 1, R(15), 0xFu);
                x.set(14, x.MUL(R(17), qv(), 0x7u), 0x7u);      // 0x1308 ibeq vi06, vi10 -> 0x1390
                x.set(12, x.MUL(R(9), qv(), 0x7u), 0x7u);       // 0x1310
                R(19) = p.ld(vi02 + 10);
                ++verts;
                if (vi06 == vi10)
                    break;
                x.set(7, vmax(R(20), R(10)), 0x8u);             // 0x1318 ibne vi04, vi00 -> 0x1338
                Q = vdiv(lane(R(7), 2), lane(R(20), 3));        // 0x1320
                R(21) = x.SUB(R(14), vi04 != 0 ? R(11) : R(10), 0xFu); // 0x1328 / 0x1338
                acc = x.MUL(R(3), one, 0xFu);                   // 0x1330 / 0x1340
                p.st(vi05 + 3, R(12), 0x7u);
                x.set(17, p.ld(vi06 + 8), 0x7u);                // 0x1348
                x.set(13, vmin(R(7), R(12)), 0x8u);             // 0x1350
                vi04 = ctx.ilw(vi06 + 8, 3);
                R(14) = ftoi(R(21), 4);                         // 0x1358
                x.set(9, p.ld(vi06 + 9), 0x3u);
                acc = blend(acc, x.MADD(R(4), bc(R(17), 0), acc, 0xBu), 0xBu); // 0x1360
                vi02 = vi16(vi06 + 4);
                acc = blend(acc, x.MADD(R(5), bc(R(17), 1), acc, 0xBu), 0xBu); // 0x1368
                p.st(vi05 + 4, R(18), 0xFu);
                R(17) = x.MADD(R(6), bc(R(17), 2), acc, 0xFu);  // 0x1370
                R(16) = p.ld(vi06 + 10);
                R(15) = ftoi(R(19), 0);                         // 0x1378
                p.st(vi05 + 5, R(14), 0xFu);
                x.set(13, x.MUL(R(20), qv(), 0x7u), 0x7u);      // 0x1380 ibne vi02, vi10 -> 0x12a0
                x.set(14, x.MUL(R(8), qv(), 0x7u), 0x7u);       // 0x1388
                vi05 = vi16(vi05 + 6);
                ++verts;
                if (vi02 == vi10)
                    break;
            }
            vi[3] = vi03;
            vi[4] = vi04;
            vi[5] = vi05;
            vi[6] = vi06;
            ctx.cycles += 50u + 13u * verts;
            return litProjectPlainEnd(x);
        }
        bool litProjectPlainEnd(Run &x)
        {
            Ctx &ctx = x.ctx;
            int32_t *vi = x.g.vi;
            vi[2] = 0x3CD;                                      // 0x1390
            if (!ctx.kick(0x3CD) || !ctx.kick(vi[14]))
                return false;
            const int32_t old12 = vi[12];
            vi[12] = vi[13];
            vi[13] = old12;
            vi[14] = vi[12];
            vi[15] = 0x28; // 0x29c0
            return true;
        }

        // Whole stages (see decompressWhole): the decompression, 0x01e8 - 0x03c8 ...
        void litDecompressWhole(Run &x)
        {
            Ctx &ctx = x.ctx;
            const int32_t top = static_cast<int32_t>(ctx.s.top & 0x3FFu), n = static_cast<int32_t>(ctx.s.itop & 0x3FFu);
            x.vi(1) = top;
            x.vi(8) = 0x7FF0;
            x.vi(9) = n;
            x.vi(10) = vi16(top + 4 * n);
            x.vi(11) = vi16(top + ((4 * n + 12) & 0x7FF0));
            x.vi(15) = ctx.ilw(1023, 1);
            const int32_t ahead = n & ~1; // vf07 when the loop ends; its w and vf01 are live where a point light goes to the engine
            const V uv = x.ldq(top + 4 * ahead + 1);
            ctx.bulkFailed = !bulk::decompressLit(ctx, top, n);
            x.r(7) = ahead < n ? x.ldq(top + 4 * ahead + 1) : _mm_mul_ps(itof(uv, 0), _mm_set1_ps(1.0f / 4096.0f));
            x.r(1) = _mm_setr_ps(0.0f, 0.0f, 0.0f, 255.0f);
            ctx.cycles += 60u + 10u * static_cast<uint32_t>(n);
        }

        // ... and the projection, 0x12c0 - 0x14b8 (plain: 0x11b0 - 0x1388, one output buffer). False: a value it is not exact for.
        bool litProjectWhole(Run &x, bool plain)
        {
            Ctx &ctx = x.ctx;
            const V vf00 = x.r(0);
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            int32_t *vi = x.g.vi;
            const int32_t top = static_cast<int32_t>(ctx.s.top & 0x3FFu), n = vi[9];
            vi[11] = top;
            x.set(1, x.ldq(1018), 0xEu);
            vi[8] = -32768;
            vi[9] = vi16(-32768 | n);
            x.set(3, vmax(R(31), R(31)), 0x7u);
            x.set(7, x.ldq(1014), 0xCu);
            x.set(4, vmax(R(28), R(28)), 0x3u);
            x.set(6, vmax(R(30), R(30)), 0x7u);
            const V z7 = bc(R(7), 2);
            x.set(3, x.MUL(R(31), z7, 0x8u), 0x8u);
            x.set(4, x.MUL(R(28), z7, 0x8u), 0x8u);
            x.set(5, x.MUL(R(29), z7, 0x8u), 0x8u);
            x.set(6, x.MUL(R(30), z7, 0x8u), 0x8u);
            x.set(10, x.MUL(R(7), z7, 0x8u), 0x8u);
            x.set(10, x.SUB(vf00, R(2), 0x7u), 0x7u);
            x.set(5, R(29), 0x3u);
            x.set(12, x.MADD(R(7), z7, x.MUL(vf00, _mm_set1_ps(255.0f), 0x8u), 0x8u), 0x8u);
            R(11) = x.MSUB(vf00, _mm_set1_ps(2048.5f), x.MUL(R(10), x.one, 0xFu), 0xFu);
            x.g.i = 2048.5f;
            if (!bulk::project<4>(ctx, top, vi[14] + 1, plain ? -1 : vi[12] + 1, n, x.g.r))
            {
                ctx.bulkFailed = true;
                return false;
            }
            ctx.store(vi[14], R(1), 0xEu);
            ctx.isw(vi[14], vi[9], 0x1u);
            // The loop does two vertices a round and is ahead: Q of the vertex behind the batch, ACC of the one after.
            const auto rows = [&](V v)
            {
                V a = x.MUL(R(3), x.one, 0xFu);
                a = blend(a, x.MADD(R(4), bc(v, 0), a, 0xBu), 0xBu);
                return blend(a, x.MADD(R(5), bc(v, 1), a, 0xBu), 0xBu);
            };
            const V next = x.ldq(top + 4 * n);
            const float w = lane(x.MADD(R(6), bc(next, 2), rows(next), 0xFu), 3);
            x.set(7, vmax(_mm_set1_ps(w), R(10)), 0x8u);
            x.g.q = vdiv(lane(R(7), 2), w);
            x.g.acc = rows(x.ldq(top + 4 * (n + 1)));
            const int32_t round = (n - 1) & ~1; // first vertex of the last round
            R(19) = x.ldq(top + 4 * (round + 2) + 2);
            vi[3] = ctx.ilw(top + 4 * (round + 2), 3);
            vi[4] = ctx.ilw(top + 4 * ((n & 1) != 0 ? n : n + 1), 3);
            vi[5] = vi16(vi[14] + 1 + 3 * (n & ~1));
            vi[6] = plain ? vi16(top + 4 * (round + 1)) : vi16(vi[12] + 1 + 3 * (n & ~1));
            ctx.cycles += 70u + (plain ? 13u : 16u) * static_cast<uint32_t>(n);
            return true;
        }

        bool litStageDisabled(const char *name)
        {
            const char *v = std::getenv("PS2X_HLE_LIT_OFF"); // debugging aid: comma list (all)
            return v && std::strstr(v, name) != nullptr;
        }
    }

    namespace
    {
        // Two microcodes share the lit pipeline's decompression and lights and differ in where they put them, in the
        // buffers and in what follows.
        struct LitVariant
        {
            const InitConsts &init;
            uint32_t resumePc; // MSCNT entry: jr vi15 with vi15 = resumeVi15, to the decompression
            int32_t resumeVi15;
            uint32_t codeShift; // litFX pc - this pc, decompression and lights
        };
        constexpr LitVariant kLitFX = {kLitInit, 0x2C98u, 0x3D, 0u};
        constexpr LitVariant kLitPlain = {kLitPlainInit, 0x29D0u, 0x28, 0xA8u};

        // fxPasses: the microcode's extra passes are known too (region up to 0x38d0).
        Result runLit(Ctx &ctx, uint32_t entryPc, const LitVariant &v, bool plain, bool fxPasses)
        {
            static const bool allOff = litStageDisabled("all");
            static const bool lightsOff = litStageDisabled("lights");
            static const bool projOff = litStageDisabled("proj");
            static const bool clipOff = litStageDisabled("clip");
            static const bool passesOff = litStageDisabled("passes");
            VU1State &s = ctx.s;
            if (allOff)
                return Result::Decline;
            const bool init = entryPc == 0u;
            if (!init && (entryPc != v.resumePc || s.vi[15] != v.resumeVi15))
                return Result::Decline;
            if ((s.itop & 0x3FFu) == 0u)
                return Result::Decline; // the loops would not stop

            thread_local Regs g;
            for (uint32_t i = 0; i < 32u; ++i)
                g.r[i] = ld(s.vf[i]);
            g.r[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
            g.acc = ld(s.acc);
            g.q = s.q;
            g.i = s.i;
            for (uint32_t i = 0; i < 16u; ++i)
                g.vi[i] = s.vi[i];
            Run x{ctx, g};
            if (init)
            {
                runInit(x, v.init);
                if (!plain)
                    runLitDispatch(x);
            }
            // Whole stages when nothing is left to the engine, which would need the registers of the loops.
            const int32_t path = ctx.ilw(1023, 1);
            bool whole = ctx.bulk && wholeOn() && !lightsOff && !projOff;
            const bool project = path == (plain ? 0x236 : 0x258);
            if (!project && !(path == (plain ? 0x27A : 0x2A4) && !clipOff && (s.itop & 0x3FFu) >= 3u))
                whole = false;
            if (whole && !plain)
            {
                const uint32_t pass = static_cast<uint32_t>(static_cast<uint16_t>(ctx.ilw(969, 3))) * 8u;
                whole = pass == 0x2F08u || (fxPasses && !passesOff && knownFxPass(pass));
            }
            if (whole)
                litDecompressWhole(x);
            else
                runLitDecompress(x);
            uint32_t pc = 0x3D0u - v.codeShift;
            if (!lightsOff && !ctx.bulkFailed)
                pc = runLitLights(x) - v.codeShift;
            if (ctx.bulkFailed)
                return Result::Rollback;
            bool done = false;
            if (pc == 0x1020u - v.codeShift && !projOff)
            {
                if (plain && g.vi[15] == 0x236)
                {
                    if (!(whole ? litProjectWhole(x, true) && litProjectPlainEnd(x) : runLitProjectPlain(x)))
                        return Result::Rollback;
                    done = true;
                }
                else if (plain && g.vi[15] == 0x27A && !clipOff && (s.itop & 0x3FFu) >= 3u)
                {
                    g.vi[11] = static_cast<int32_t>(s.top & 0x3FFu); // 0xf80 xtop vi11
                    const Result r = runClipPath<kLitPlainClip>(x);
                    if (r != Result::Done)
                        return r;
                    done = true;
                }
                else if (!plain && g.vi[15] == 0x258)
                {
                    const uint32_t r = !whole ? runLitProject(x) : litProjectWhole(x, false) ? litProjectEnd(x) : ~0u;
                    if (r == ~0u)
                        return Result::Rollback;
                    done = r == 0u;
                    pc = r;
                    if (fxPasses && !passesOff && knownFxPass(r))
                    {
                        if (!runFxPasses(x, r))
                            return Result::Rollback;
                        done = true;
                    }
                }
                else if (!plain && g.vi[15] == 0x2A4 && !clipOff && (s.itop & 0x3FFu) >= 3u)
                {
                    // the extra pass of 969.w runs for every packet of the clipper: it must be one of the known ones
                    const uint32_t pass = static_cast<uint32_t>(static_cast<uint16_t>(ctx.ilw(969, 3))) * 8u;
                    if (pass == 0x2F08u || (fxPasses && !passesOff && knownFxPass(pass)))
                    {
                        g.vi[11] = static_cast<int32_t>(s.top & 0x3FFu); // 0x1028 xtop vi11
                        const Result r = runClipPath<kLitFXClip>(x);
                        if (r != Result::Done)
                            return r;
                        done = true;
                    }
                }
                if (done)
                    pc = v.resumePc;
            }
            for (uint32_t i = 1; i < 32u; ++i)
                st(s.vf[i], g.r[i]);
            st(s.acc, g.acc);
            s.q = g.q;
            s.i = g.i;
            for (uint32_t i = 1; i < 16u; ++i)
                s.vi[i] = vi16(g.vi[i]);
            s.pc = pc;
            return done ? Result::Done : Result::Continue;
        }
    }

    Result runLitFX(Ctx &ctx, uint32_t entryPc, bool) { return runLit(ctx, entryPc, kLitFX, false, false); }
    Result runLitFXPasses(Ctx &ctx, uint32_t entryPc, bool) { return runLit(ctx, entryPc, kLitFX, false, true); }
    Result runLitPlain(Ctx &ctx, uint32_t entryPc, bool) { return runLit(ctx, entryPc, kLitPlain, true, false); }

    // ---- the day/night pipeline for models with normals, with a reflection pass (GTA SA interiors) -------------------
    //
    // 4 qwords a vertex (position, uv, two colours, normal). The setup is buildingDN's with other buffers, the strip cull is
    // buildingDN's word for word with 4 qwords a vertex and every integer register one higher (vi01 -> vi02 ...). Path 0xfd
    // only (no clipper): projection into two packets, then the second one gets uv from the normals and one colour.
    namespace
    {
        constexpr InitConsts kPrelitInit = {0x1C0, 0x2AC, 0x316, 0x236, 0x26B, {0x289, 0x287, 0x285, 0x148, 0xFB, 0xFD}};

        // 0x0140 - 0x0340: decompression.
        void runPrelitDecompress(Run &x)
        {
            Ctx &ctx = x.ctx;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            const V vf00 = R(0), one = x.one;
            V &acc = x.g.acc;
            const int32_t vi01 = static_cast<int32_t>(ctx.s.top & 0x3FFu), vi09 = static_cast<int32_t>(ctx.s.itop & 0x3FFu);
            const int32_t vi10 = vi16(vi01 + 4 * vi09);
            int32_t vi02 = vi01, vi03 = 0;
            x.set(14, x.ldq(963), 0x3u);
            x.set(5, x.ldq(964), 0x7u);
            x.set(4, x.ldq(1020), 0x1u);
            x.set(3, x.ADD(vf00, bc(R(14), 0), 0x7u), 0x7u);
            x.set(3, x.MUL(vf00, bc(R(14), 1), 0x8u), 0x8u);
            x.set(4, x.MUL(R(5), bc(R(4), 0), 0x7u), 0x7u);
            x.set(4, x.SUB(vf00, vf00, 0x8u), 0x8u);
            R(5) = vmax(vf00, _mm_set1_ps(255.0f));
            x.set(6, x.ADD(vf00, _mm_set1_ps(1.0f / 4096.0f), 0x1u), 0x1u);
            x.set(7, x.ADD(vf00, _mm_set1_ps(1.0f / 256.0f), 0x2u), 0x2u);
            x.set(8, x.ADD(vf00, _mm_set1_ps(256.0f), 0x4u), 0x4u);
            x.g.i = 1.0f / 128.0f;
            x.set(9, x.MUL(vf00, _mm_set1_ps(x.g.i), 0x8u), 0x8u);
            R(1) = x.ldq(1019);
            const V byte = bc(R(7), 1), high = bc(R(8), 2), uvScale = bc(R(6), 0), unit = bc(R(9), 3);
            // Two colours in one: the high bytes are the one, the low bytes the other; mixed by vf03, plus the ambient.
            auto highBytes = [&](V c) { return itof(ftoi(x.MUL(c, byte, 0xFu), 0), 0); };
            auto lowBytes = [&](V c, V h) { acc = x.MUL(c, one, 0xFu); return x.MSUB(h, high, acc, 0xFu); };
            auto mix = [&](V h, V l)
            {
                acc = x.ADD(l, x.Z, 0xFu);
                acc = x.MSUB(l, R(3), acc, 0xFu);
                const V m = x.MADD(h, R(3), acc, 0xFu);
                acc = x.MUL(R(4), one, 0xFu);
                return vmin(x.MADD(m, R(1), acc, 0xFu), R(5));
            };
            x.set(10, itof(x.ldq(vi02), 0), 0x7u);
            R(14) = itof(x.ldq(vi02 + 2), 0);
            x.set(12, x.ldq(vi02 + 1), 0x3u);
            R(15) = x.ldq(vi02 + 3);
            R(13) = highBytes(R(14));
            x.set(11, itof(R(12), 0), 0x3u);
            R(12) = itof(R(15), 0);
            R(14) = lowBytes(R(14), R(13));
            uint32_t verts = 0;
            for (;;)
            {
                // 0x220: finish the vertex at vi02 (vf10 position, vf11 uv, vf13 / vf14 colours, vf12 normal), begin the next one
                x.set(15, x.MUL(R(11), uvScale, 0x3u), 0x3u);
                R(17) = x.ldq(vi02 + 6);
                R(11) = itof(R(17), 0);
                R(13) = mix(R(13), R(14));
                R(14) = ftoi(x.MUL(R(11), byte, 0xFu), 0);
                R(16) = x.MUL(R(12), unit, 0xFu);
                ctx.store(vi02 + 1, R(15), 0x3u);
                x.set(10, x.MUL(R(10), unit, 0x7u), 0x7u);
                x.set(9, itof(x.ldq(vi02 + 4), 0), 0x7u);
                x.set(8, itof(x.ldq(vi02 + 5), 0), 0x3u);
                R(15) = itof(x.ldq(vi02 + 7), 0);
                ctx.store(vi02 + 3, R(16), 0xFu);
                R(16) = itof(R(14), 0);
                ctx.store(vi02, R(10), 0x7u);
                vi03 = vi16(vi02 + 4);
                R(17) = lowBytes(R(11), R(16));
                ctx.store(vi02 + 2, R(13), 0xFu);
                ++verts;
                if (vi03 == vi10)
                    break;
                // 0x2b0: the same with the registers of the other half
                x.set(11, x.MUL(R(9), unit, 0x7u), 0x7u);
                R(10) = x.ldq(vi03 + 6);
                R(13) = x.MUL(R(15), unit, 0xFu);
                R(15) = itof(R(10), 0);
                R(16) = mix(R(16), R(17));
                ctx.store(vi03 + 3, R(13), 0xFu);
                R(13) = highBytes(R(15));
                x.set(9, x.MUL(R(8), uvScale, 0x3u), 0x3u);
                ctx.store(vi03 + 1, R(9), 0x3u);
                R(12) = itof(x.ldq(vi03 + 7), 0);
                x.set(8, x.ldq(vi03 + 5), 0x3u);
                x.set(9, x.ldq(vi03 + 4), 0x7u);
                ctx.store(vi03, R(11), 0x7u);
                x.set(11, itof(R(8), 0), 0x3u);
                x.set(10, itof(R(9), 0), 0x7u);
                vi02 = vi16(vi03 + 4);
                R(14) = lowBytes(R(15), R(13));
                ctx.store(vi03 + 2, R(16), 0xFu);
                ++verts;
                if (vi02 == vi10)
                    break;
            }
            x.vi(1) = vi01;
            x.vi(9) = vi09;
            x.vi(10) = vi10;
            ctx.cycles += 50u + 18u * verts;
        }

        // 0x07e8 - 0x0a28: projection into the packets at vi14 and vi12, both kicks and the rotation of the buffers.
        bool runPrelitProject(Run &x)
        {
            Ctx &ctx = x.ctx;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            const V vf00 = R(0), one = x.one;
            V &acc = x.g.acc;
            float &Q = x.g.q;
            const int32_t vi10 = x.vi(10), vi14 = x.vi(14), vi12 = x.vi(12);
            int32_t vi02 = x.vi(11);
            x.set(1, x.ldq(1018), 0xEu);
            x.vi(9) = vi16(-32768 | x.vi(9));
            x.set(3, R(31), 0x7u);
            x.set(7, x.ldq(1014), 0xCu);
            x.set(4, vmax(R(28), R(28)), 0x3u);
            x.set(6, R(30), 0x7u);
            const V z7 = bc(R(7), 2);
            acc = blend(acc, x.MUL(vf00, _mm_set1_ps(255.0f), 0x8u), 0x8u);
            for (uint32_t i = 0; i < 4u; ++i)
            {
                static constexpr uint32_t kFrom[4] = {31, 28, 29, 30};
                x.set(3 + i, x.MUL(R(kFrom[i]), z7, 0x8u), 0x8u);
            }
            x.set(10, x.MUL(R(7), z7, 0x8u), 0x8u);
            x.set(10, x.SUB(vf00, R(2), 0x7u), 0x7u);
            x.set(5, R(29), 0x3u);
            x.set(12, x.MADD(R(7), z7, acc, 0x8u), 0x8u);
            x.g.i = 2048.5f;
            acc = x.MUL(R(10), one, 0xFu);
            R(11) = x.MSUB(vf00, _mm_set1_ps(x.g.i), acc, 0xFu);
            const int32_t first = bulk::count(ctx, x.vi(9) & 0x3FF);
            if (first != 0)
            {
                if (!bulk::project<4>(ctx, vi02, vi14 + 1, vi12 + 1, first, x.g.r))
                {
                    ctx.bulkFailed = true;
                    return false;
                }
                vi02 = vi16(vi02 + 4 * first);
            }
            auto xf = [&](V v)
            {
                acc = x.MUL(R(3), one, 0xFu);
                acc = blend(acc, x.MADD(R(4), bc(v, 0), acc, 0xBu), 0xBu);
                acc = blend(acc, x.MADD(R(5), bc(v, 1), acc, 0xBu), 0xBu);
                return x.MADD(R(6), bc(v, 2), acc, 0xFu);
            };
            auto timesQ = [&](uint32_t d, uint32_t s) { x.set(d, x.MUL(R(s), _mm_set1_ps(Q), 0x7u), 0x7u); };
            auto divide = [&](uint32_t w) { Q = vdiv(lane(R(7), 2), lane(R(w), 3)); };
            x.set(13, x.ldq(vi02), 0x7u);
            x.set(9, x.ldq(vi02 + 5), 0x3u);
            R(13) = xf(R(13));
            R(15) = ftoi(x.ldq(vi02 + 2), 0);
            x.set(12, x.ldq(vi02 + 4), 0x7u);
            int32_t vi04 = ctx.ilw(vi02 + 4, 3), vi03 = ctx.ilw(vi02, 3);
            R(16) = x.ldq(vi02 + 6);
            divide(13);
            x.set(13, vmax(R(13), R(10)), 0x8u);
            x.set(8, x.ldq(vi02 + 1), 0x3u);
            x.set(8, bc(vf00, 3), 0x4u);
            x.set(9, bc(vf00, 3), 0x4u);
            R(17) = xf(R(12));
            ctx.store(vi14, R(1), 0xEu);
            ctx.isw(vi14, x.vi(9), 0x1u);
            x.set(13, vmin(R(13), R(12)), 0x8u);
            timesQ(13, 13);
            timesQ(14, 8);
            int32_t vi05 = vi16(vi14 + 1 + 3 * first), vi06 = vi16(vi12 + 1 + 3 * first);
            uint32_t verts = 0;
            for (;;)
            {
                // 0x8d8
                x.set(7, vmax(R(17), R(10)), 0x8u);
                divide(17);
                R(13) = x.SUB(R(13), vi03 != 0 ? R(11) : R(10), 0xFu);
                ctx.store(vi05, R(14), 0x7u);
                x.set(14, x.ldq(vi02 + 8), 0x7u);
                R(20) = ftoi(R(13), 4);
                ctx.store(vi06 + 1, R(15), 0xFu);
                vi03 = ctx.ilw(vi02 + 8, 3);
                R(18) = ftoi(R(16), 0);
                x.set(8, x.ldq(vi02 + 9), 0x3u);
                const int32_t vi07 = vi16(vi02 + 4);
                ctx.store(vi05 + 2, R(20), 0xFu);
                ctx.store(vi06 + 2, R(20), 0xFu);
                R(20) = xf(R(14));
                x.set(14, vmin(R(7), R(12)), 0x8u);
                ctx.store(vi05 + 1, R(15), 0xFu);
                timesQ(14, 17);
                timesQ(12, 9);
                R(19) = x.ldq(vi02 + 10);
                ++verts;
                if (vi07 == vi10)
                    break;
                // 0x958
                x.set(7, vmax(R(20), R(10)), 0x8u);
                divide(20);
                R(21) = x.SUB(R(14), vi04 != 0 ? R(11) : R(10), 0xFu);
                ctx.store(vi05 + 3, R(12), 0x7u);
                ctx.store(vi05 + 4, R(18), 0xFu);
                ctx.store(vi06 + 4, R(18), 0xFu);
                x.set(16, x.ldq(vi07 + 8), 0x7u);
                R(17) = ftoi(R(21), 4);
                vi04 = ctx.ilw(vi07 + 8, 3);
                x.set(9, x.ldq(vi07 + 9), 0x3u);
                x.set(13, vmin(R(7), R(12)), 0x8u);
                vi02 = vi16(vi07 + 4);
                ctx.store(vi05 + 5, R(17), 0xFu);
                ctx.store(vi06 + 5, R(17), 0xFu);
                R(17) = xf(R(16));
                R(16) = x.ldq(vi07 + 10);
                R(15) = ftoi(R(19), 0);
                timesQ(13, 20);
                timesQ(14, 8);
                vi05 = vi16(vi05 + 6);
                vi06 = vi16(vi06 + 6);
                ++verts;
                if (vi02 == vi10)
                    break;
            }
            // 0x9e8: the state for this material, the packet, and the buffers in turn
            if (!ctx.kick(0x3C8) || !ctx.kick(vi14))
                return false;
            x.vi(7) = vi10;
            x.vi(12) = x.vi(13);
            x.vi(13) = vi14;
            x.vi(14) = vi12;
            x.vi(8) = 0x146;
            ctx.cycles += 60u + 16u * verts + 16u * static_cast<uint32_t>(first);
            return true;
        }

        // 0x16c8 - 0x1908: uv from the normals (vf05 - vf07) and one colour into the packet at vi14, whose positions the
        // projection has written; Q comes from the packet just drawn (vi13).
        bool runPrelitReflection(Run &x)
        {
            Ctx &ctx = x.ctx;
            auto R = [&](uint32_t n) -> V & { return x.g.r[n]; };
            const V vf00 = R(0), one = x.one;
            V &acc = x.g.acc;
            const int32_t vi07 = x.vi(7), vi14 = x.vi(14);
            int32_t vi03 = x.vi(1), vi02 = vi16(x.vi(13) + 1), vi04 = vi16(vi14 + 1), vi05 = 0;
            x.vi(6) = vi02;
            x.set(1, x.ldq(971), 0xEu);
            ctx.store(vi14, R(1), 0xEu);
            ctx.isw(vi14, x.vi(9), 0x1u);
            x.set(5, x.ldq(973), 0x8u);
            x.set(5, x.ldq(972), 0x3u);
            R(3) = x.ldq(975);
            x.set(6, x.ldq(973), 0x3u);
            x.set(7, x.ldq(974), 0x3u);
            x.set(8, x.ldq(974), 0x8u);
            x.set(9, vmax(vf00, _mm_set1_ps(192.0f)), 0x7u);
            x.set(9, vmin(vf00, _mm_set1_ps(0.33f)), 0x8u);
            x.set(9, x.MUL(R(9), bc(R(5), 3), 0x7u), 0x7u);
            x.set(4, x.SUB(vf00, bc(R(3), 3), 0x2u), 0x2u);
            x.set(4, x.SUB(vf00, bc(R(3), 2), 0x1u), 0x1u);
            x.g.i = 255.0f;
            const V limit = _mm_set1_ps(255.0f);
            // the normal in register n through the two rows, less vf03: uv before the scale
            auto look = [&](uint32_t d, uint32_t n)
            {
                acc = blend(acc, x.MUL(R(5), bc(R(n), 0), 0x3u), 0x3u);
                acc = blend(acc, x.MADD(R(6), bc(R(n), 1), acc, 0x3u), 0x3u);
                acc = blend(acc, x.MADD(R(7), bc(R(n), 2), acc, 0x3u), 0x3u);
                x.set(d, x.MSUB(R(3), one, acc, 0x3u), 0x3u);
            };
            auto shade = [&](uint32_t d, uint32_t s) { x.set(d, x.MUL(R(s), bc(R(8), 3), 0x7u), 0x7u); };
            auto clamp = [&](uint32_t d, uint32_t s) { x.set(d, vmin(R(s), limit), 0x7u); };
            auto scale = [&](uint32_t d, uint32_t s) { x.set(d, x.MUL(R(4), bc(R(s), 2), 0x3u), 0x3u); };
            auto plus0 = [&](uint32_t d, uint32_t s) { x.set(d, x.ADD(vf00, R(s), 0x3u), 0x3u); };
            auto times = [&](uint32_t d, uint32_t a, uint32_t b) { x.set(d, x.MUL(R(a), R(b), 0x3u), 0x3u); };
            x.set(10, x.ldq(vi03 + 3), 0x7u);
            look(1, 10);
            R(10) = vmax(R(9), R(9));
            x.set(11, x.ldq(vi02), 0xCu);
            R(15) = R(9);
            shade(10, 10);
            scale(13, 11);
            x.set(14, x.ldq(vi03 + 7), 0x7u);
            shade(16, 15);
            plus0(12, 1);
            clamp(10, 10);
            uint32_t verts = 0;
            for (;;)
            {
                // 0x1788: four vertices, each with its own registers
                times(11, 12, 13);
                R(17) = R(9);
                R(10) = ftoi(R(10), 0);
                x.set(1, x.ldq(vi02 + 3), 0xCu);
                look(1, 14);
                x.set(8, x.ldq(vi03 + 11), 0x7u);
                clamp(15, 16);
                vi05 = vi16(vi03 + 4);
                scale(19, 1);
                ctx.store(vi04, R(11), 0xFu);
                shade(20, 17);
                plus0(18, 1);
                ctx.store(vi04 + 1, R(10), 0xFu);
                ++verts;
                if (vi05 == vi07)
                    break;
                // 0x17d8
                R(15) = ftoi(R(15), 0);
                R(21) = R(9);
                times(1, 18, 19);
                x.set(11, x.ldq(vi02 + 6), 0xCu);
                look(11, 8);
                x.set(12, x.ldq(vi05 + 11), 0x7u);
                clamp(17, 20);
                vi03 = vi16(vi05 + 4);
                scale(14, 11);
                ctx.store(vi04 + 4, R(15), 0xFu);
                shade(16, 21);
                plus0(13, 11);
                ctx.store(vi04 + 3, R(1), 0xFu);
                ++verts;
                if (vi03 == vi07)
                    break;
                // 0x1828
                R(17) = ftoi(R(17), 0);
                R(10) = R(9);
                times(11, 13, 14);
                x.set(1, x.ldq(vi02 + 9), 0xCu);
                look(1, 12);
                x.set(8, x.ldq(vi03 + 11), 0x7u);
                clamp(21, 16);
                vi05 = vi16(vi03 + 4);
                scale(19, 1);
                ctx.store(vi04 + 7, R(17), 0xFu);
                shade(20, 10);
                plus0(18, 1);
                ctx.store(vi04 + 6, R(11), 0xFu);
                ++verts;
                if (vi05 == vi07)
                    break;
                // 0x1878
                x.set(11, x.ldq(vi02 + 12), 0xCu);
                R(16) = ftoi(R(21), 0);
                R(15) = R(9);
                times(1, 18, 19);
                look(11, 8);
                x.set(14, x.ldq(vi05 + 11), 0x7u);
                vi03 = vi16(vi05 + 4);
                vi02 = vi16(vi02 + 12);
                clamp(10, 20);
                ctx.store(vi04 + 10, R(16), 0xFu);
                scale(13, 11);
                ctx.store(vi04 + 9, R(1), 0xFu);
                plus0(12, 11);
                shade(16, 15);
                vi04 = vi16(vi04 + 12);
                ++verts;
                if (vi03 == vi07)
                    break;
            }
            // 0x18d0
            if (!ctx.kick(0x3C5) || !ctx.kick(vi14))
                return false;
            const int32_t vi12 = x.vi(12);
            x.vi(12) = x.vi(13);
            x.vi(13) = vi14;
            x.vi(14) = vi12;
            x.vi(2) = 0x3C5;
            x.vi(3) = vi03;
            x.vi(4) = vi04;
            x.vi(5) = vi05;
            x.vi(15) = 0x28;
            ctx.cycles += 50u + 11u * verts;
            return true;
        }
    }

    Result runPrelitEnv(Ctx &ctx, uint32_t entryPc, bool)
    {
        static const bool off = []() { const char *v = std::getenv("PS2X_VU1_HLE_PRELIT"); return v && v[0] == '0'; }();
        VU1State &s = ctx.s;
        const bool init = entryPc == 0u;
        if (off || (!init && (entryPc != 0x1468u || s.vi[15] != 0x28)))
            return Result::Decline;
        const int32_t itop = static_cast<int32_t>(s.itop & 0x3FFu), flags = ctx.ilw(1023, 0), cull = ctx.ilw(1023, 3);
        const int32_t path = init ? ((flags & 3) == 1 ? 0xFD : 0) : ctx.ilw(1023, 1);
        if (itop == 0 || path != 0xFD || (cull != 0 && ((flags & 4) != 0 || itop < 3)))
            return Result::Decline;
        thread_local Regs g;
        for (uint32_t i = 0; i < 32u; ++i)
            g.r[i] = ld(s.vf[i]);
        g.r[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        g.acc = ld(s.acc);
        g.q = s.q;
        g.i = s.i;
        for (uint32_t i = 0; i < 16u; ++i)
            g.vi[i] = s.vi[i];
        Run x{ctx, g};
        if (init)
            runInit(x, kPrelitInit);
        runPrelitDecompress(x);
        g.vi[11] = static_cast<int32_t>(s.top & 0x3FFu);
        if (cull != 0)
            (void)runStripCull<4>(x); // all culled: drawn anyway, as in buildingDN
        if (ctx.bulkFailed || !runPrelitProject(x) || !runPrelitReflection(x))
            return Result::Rollback;
        for (uint32_t i = 1; i < 32u; ++i)
            st(s.vf[i], g.r[i]);
        st(s.acc, g.acc);
        s.q = g.q;
        s.i = g.i;
        for (uint32_t i = 1; i < 16u; ++i)
            s.vi[i] = vi16(g.vi[i]);
        s.pc = 0x1468u;
        return Result::Done;
    }

    // The skin pipeline's MSCAL init (0x0000 - 0x0138, the same code with its own buffers and paths).
    void runSkinInit(Ctx &ctx)
    {
        VU1State &s = ctx.s;
        thread_local Regs g;
        for (uint32_t i = 0; i < 32u; ++i)
            g.r[i] = ld(s.vf[i]);
        g.r[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        g.acc = ld(s.acc);
        g.q = s.q;
        g.i = s.i;
        for (uint32_t i = 0; i < 16u; ++i)
            g.vi[i] = s.vi[i];
        Run x{ctx, g};
        runInit(x, kSkinInit);
        for (uint32_t i = 1; i < 32u; ++i)
            st(s.vf[i], g.r[i]);
        s.i = g.i;
        for (uint32_t i = 1; i < 16u; ++i)
            s.vi[i] = vi16(g.vi[i]);
        ctx.cycles += 40u;
    }

    // ---- sprites: point list to rotated quads (gameplay 81e9f8e7) -------------------------------------------------
    //
    // Layout (pcs in bytes):
    //   0x0000  MSCAL init: 1015-1017 (screen scale / offset -> vf30.xy), 1019 (colour scale), buffers vi01-04.
    //   0x03c8  MSCNT entry: b 0x68.
    //   0x0068  per point (4 qwords in: xyz, colour, size / half width / sin / cos, uv rectangle): 12 qwords out (two
    //           triangles as a strip of 6 vertices after the tag), software pipelined 2 deep, then XGKICK and swap.
    Result runSprites(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)mscal;
        static const bool off = std::getenv("PS2X_HLE_SPRITES_OFF") != nullptr;
        if (off || (entryPc != 0u && entryPc != 0x3C8u))
            return Result::Decline;
        VU1State &s = ctx.s;
        thread_local Regs g;
        for (uint32_t i = 0; i < 32u; ++i)
            g.r[i] = ld(s.vf[i]);
        g.r[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        g.acc = ld(s.acc);
        g.q = s.q;
        g.i = s.i;
        for (uint32_t i = 0; i < 16u; ++i)
            g.vi[i] = s.vi[i];
        Run x{ctx, g};
        const V vf00 = g.r[0];
        int32_t *vi = g.vi;
        float &I = g.i;
        auto R = [&](uint32_t n) -> V & { return g.r[n]; };
        auto q = [&](int32_t a) { return ctx.load(a); };
        auto sq = [&](int32_t a, uint32_t n, uint32_t m) { ctx.store(a, g.r[n], m); };
        auto iv = [&]() { return _mm_set1_ps(I); };
        // d.m = a + b.c, a - b.c, a * b.c
        auto add = [&](uint32_t d, uint32_t a, uint32_t b, uint32_t c, uint32_t m) { x.set(d, x.ADD(g.r[a], bc(g.r[b], c), m), m); };
        auto sub = [&](uint32_t d, uint32_t a, uint32_t b, uint32_t c, uint32_t m) { x.set(d, x.SUB(g.r[a], bc(g.r[b], c), m), m); };
        auto mul = [&](uint32_t d, uint32_t a, uint32_t b, uint32_t c, uint32_t m) { x.set(d, x.MUL(g.r[a], bc(g.r[b], c), m), m); };
        auto addv = [&](uint32_t d, uint32_t a, uint32_t b, uint32_t m) { x.set(d, x.ADD(g.r[a], g.r[b], m), m); };
        auto ftoi4 = [&](uint32_t d, uint32_t a) { x.set(d, ftoi(g.r[a], 4), 0x7u); };
        constexpr uint32_t X = 0, Y = 1, Z = 2, W = 3;

        if (entryPc == 0u)
        {
            I = 0.5f;                                   // 0x0000
            x.set(29, q(1015), 0x7u);
            x.set(30, q(1016), 0x7u);
            x.set(31, q(1017), 0x3u);
            x.set(1, x.MUL(R(29), iv(), 0x3u), 0x3u);   // 0x0020
            addv(30, 30, 31, 0x3u);
            x.set(30, x.SUB(R(30), R(1), 0x3u), 0x3u);
            R(28) = q(1019);
            vi[1] = static_cast<int32_t>(s.top & 0x3FFu);
            vi[2] = 0x78;
            vi[3] = 0xF0;
            vi[4] = 0x259;
            ctx.cycles += 16u;
        }
        int32_t vi05 = vi[1];                           // 0x0068
        R(1) = itof(q(vi05 + 3), 0);
        x.set(2, q(975), 0xEu);                         // 0x0078
        I = 1.0f / 4096.0f;
        R(1) = x.MUL(R(1), iv(), 0xFu);                 // 0x0088
        int32_t vi08 = vi[3];
        add(10, 0, 0, W, 0x4u);                         // 0x0090
        int32_t vi06 = static_cast<int32_t>(s.itop & 0x3FFu);
        const int32_t points = vi06;
        add(3, 0, 0, W, 0x4u);
        sq(vi08, 2, 0xEu);                              // 0x00a0
        add(2, 0, 0, W, 0x4u);
        add(2, 0, 1, Z, 0x1u);                          // 0x00a8
        add(2, 0, 1, W, 0x2u);                          // 0x00b0
        R(9) = q(vi05 + 1);
        add(1, 0, 0, W, 0x4u);                          // 0x00b8
        addv(10, 0, 1, 0x2u);                           // 0x00c0
        R(8) = q(vi05 + 2);
        addv(10, 0, 2, 0x1u);                           // 0x00c8
        R(11) = itof(R(9), 0);                          // 0x00d0
        ctx.isw(vi08, vi16(0x8000) | vi06, 0x1u);
        addv(3, 0, 1, 0x1u);                            // 0x00d8
        R(5) = q(vi05 + 7);
        add(6, 0, 8, Z, 0x1u);                          // 0x00e0
        x.set(7, q(vi05), 0x7u);
        add(6, 0, 8, W, 0x2u);                          // 0x00e8
        x.set(30, x.Z, 0xCu);
        addv(3, 0, 2, 0x2u);                            // 0x00f0
        const int32_t vi07 = vi08;
        R(5) = itof(R(5), 0);                           // 0x00f8
        vi08 = vi16(vi08 + 1);
        R(11) = x.MUL(R(11), R(28), 0xFu);              // 0x0100
        x.set(4, R(7), 0x7u);
        add(30, 30, 6, X, 0x4u);                        // 0x0108
        sq(vi08 + 5, 2, 0x7u);                          // 0x0110
        mul(2, 6, 8, X, 0x3u);
        add(30, 30, 6, Y, 0x8u);                        // 0x0118
        x.set(9, R(7), 0x7u);
        R(11) = ftoi(R(11), 0);                         // 0x0120
        sq(vi08, 1, 0x7u);
        sq(vi08 + 10, 1, 0x7u);                         // 0x0128
        R(1) = x.MUL(R(5), iv(), 0xFu);
        sub(4, 4, 2, Y, 0x1u);                          // 0x0130
        mul(30, 30, 8, Y, 0xCu);                        // 0x0138
        x.set(8, R(7), 0x7u);
        sub(4, 4, 2, X, 0x2u);                          // 0x0140
        add(5, 9, 2, Y, 0x1u);
        add(5, 9, 2, X, 0x2u);                          // 0x0150
        add(8, 8, 2, Y, 0x1u);
        add(8, 8, 2, X, 0x2u);                          // 0x0160
        sub(9, 7, 2, Y, 0x1u);
        sub(9, 7, 2, X, 0x2u);                          // 0x0170
        add(4, 4, 30, Z, 0x1u);
        add(7, 5, 30, Z, 0x1u);                         // 0x0180
        sub(4, 4, 30, W, 0x2u);
        sub(7, 5, 30, W, 0x2u);                         // 0x0190
        sub(8, 8, 30, Z, 0x1u);
        sub(5, 9, 30, Z, 0x1u);                         // 0x01a0
        add(8, 8, 30, W, 0x2u);
        add(5, 9, 30, W, 0x2u);                         // 0x01b0
        sq(vi08 + 3, 10, 0x7u);
        addv(4, 4, 30, 0x3u);                           // 0x01b8
        ctx.isw(vi08 + 6, 0, 0x8u);
        addv(9, 7, 30, 0x3u);                           // 0x01c0
        ctx.isw(vi08 + 11, 0, 0x8u);
        addv(8, 8, 30, 0x3u);                           // 0x01c8
        vi05 = vi16(vi05 + 4);
        addv(7, 5, 30, 0x3u);                           // 0x01d0
        sq(vi08 + 8, 3, 0x7u);
        ftoi4(4, 4);                                    // 0x01d8
        vi06 = vi16(vi06 - 1);
        ftoi4(9, 9);                                    // 0x01e0
        sq(vi08 + 1, 11, 0xFu);
        ftoi4(8, 8);                                    // 0x01e8 iblez vi06 -> 0x0360
        ftoi4(7, 7);                                    // 0x01f0
        vi08 = vi16(vi08 + 12);
        while (vi06 > 0)
        {
            add(10, 0, 1, Z, 0x1u);                     // 0x01f8
            x.set(5, q(vi05), 0x7u);
            add(10, 0, 1, W, 0x2u);                     // 0x0200
            R(3) = q(vi05 + 1);
            add(1, 0, 0, W, 0x4u);                      // 0x0208
            R(6) = q(vi05 + 2);
            add(10, 0, 0, W, 0x4u);                     // 0x0210
            R(12) = q(vi05 + 7);
            addv(14, 0, 10, 0x1u);                      // 0x0218
            addv(14, 0, 1, 0x2u);                       // 0x0220
            x.set(2, R(5), 0x7u);
            R(15) = itof(R(3), 0);                      // 0x0228
            x.set(30, x.Z, 0xCu);
            addv(11, 0, 1, 0x1u);                       // 0x0230
            x.set(3, R(5), 0x7u);
            add(14, 0, 0, W, 0x4u);                     // 0x0238
            sq(vi08, 1, 0x7u);
            add(13, 0, 6, Z, 0x1u);                     // 0x0240
            sq(vi08 - 10, 4, 0x7u);
            add(13, 0, 6, W, 0x2u);                     // 0x0248
            addv(11, 0, 10, 0x2u);                      // 0x0250
            sq(vi08 - 8, 9, 0x7u);
            R(9) = itof(R(12), 0);                      // 0x0258
            sq(vi08 + 3, 14, 0x7u);
            R(12) = x.MUL(R(15), R(28), 0xFu);          // 0x0260
            sq(vi08 + 5, 10, 0x7u);
            add(11, 0, 0, W, 0x4u);                     // 0x0268
            sq(vi08 - 6, 8, 0x7u);
            add(30, 30, 13, X, 0x4u);                   // 0x0270
            ctx.isw(vi08 + 6, 0, 0x8u);
            sq(vi08 - 5, 8, 0x7u);                      // 0x0278
            mul(8, 13, 6, X, 0x3u);
            add(30, 30, 13, Y, 0x8u);                   // 0x0280
            sq(vi08 - 3, 7, 0x7u);
            R(7) = ftoi(R(12), 0);                      // 0x0288
            sq(vi08 + 8, 11, 0x7u);
            sq(vi08 + 10, 1, 0x7u);                     // 0x0290
            R(1) = x.MUL(R(9), iv(), 0xFu);
            sub(2, 2, 8, Y, 0x1u);                      // 0x0298
            sq(vi08 - 1, 4, 0x7u);
            mul(30, 30, 6, Y, 0xCu);                    // 0x02a0
            x.set(6, R(5), 0x7u);
            sub(2, 2, 8, X, 0x2u);                      // 0x02a8
            add(4, 3, 8, Y, 0x1u);                      // 0x02b0
            sq(vi08 + 1, 7, 0xFu);
            add(3, 3, 8, X, 0x2u);                      // 0x02b8
            ctx.isw(vi08 + 11, 0, 0x8u);
            add(6, 6, 8, Y, 0x1u);                      // 0x02c0
            vi08 = vi16(vi08 + 12);
            add(6, 6, 8, X, 0x2u);                      // 0x02c8
            vi05 = vi16(vi05 + 4);
            sub(3, 5, 8, Y, 0x1u);                      // 0x02d0
            sub(8, 5, 8, X, 0x2u);
            add(2, 2, 30, Z, 0x1u);                     // 0x02e0
            add(5, 4, 30, Z, 0x1u);
            sub(2, 2, 30, W, 0x2u);                     // 0x02f0
            sub(5, 3, 30, W, 0x2u);
            sub(6, 6, 30, Z, 0x1u);                     // 0x0300
            sub(8, 3, 30, Z, 0x1u);
            add(6, 6, 30, W, 0x2u);                     // 0x0310
            add(8, 8, 30, W, 0x2u);
            addv(2, 2, 30, 0x3u);                       // 0x0320
            addv(3, 5, 30, 0x3u);
            addv(6, 6, 30, 0x3u);                       // 0x0330
            addv(5, 8, 30, 0x3u);
            ftoi4(4, 2);                                // 0x0340
            vi06 = vi16(vi06 - 1);
            ftoi4(9, 3);
            ftoi4(8, 6);                                // 0x0350 ibgtz vi06 -> 0x01f8
            ftoi4(7, 5);
        }
        sq(vi08 - 10, 4, 0x7u);                         // 0x0360
        sq(vi08 - 8, 9, 0x7u);
        sq(vi08 - 6, 8, 0x7u);
        sq(vi08 - 5, 8, 0x7u);
        sq(vi08 - 3, 7, 0x7u);
        sq(vi08 - 1, 4, 0x7u);
        if (!ctx.kick(vi07))                            // 0x03a0
            return Result::Rollback;
        const int32_t old1 = vi[1], old3 = vi[3];
        vi[1] = vi[2];
        vi[2] = old1;
        vi[3] = vi[4];
        vi[4] = old3;
        vi[5] = old3;
        vi[6] = old1;
        vi[7] = vi07;
        vi[8] = vi08;
        vi[9] = 0;
        ctx.cycles += 21u + 69u * static_cast<uint32_t>(points);
        for (uint32_t i = 1; i < 32u; ++i)
            st(s.vf[i], g.r[i]);
        s.i = g.i;
        for (uint32_t i = 1; i < 16u; ++i)
            s.vi[i] = vi16(vi[i]);
        s.pc = 0x3C8u;
        return Result::Done;
    }

    // ---- grass: plants on the ground around the camera (GTA SA gameplay 81e9a863 and others) ----------------------
    //
    // One run takes a list of triangles and draws thousands of blades: 2-3 ms on the trace engine, a third of all VU1
    // time in green areas. Its loops are straight blocks of 88 - 155 pairs, too long for the AOT generator. Pair by
    // pair, made with a translator that follows the issue cycles (which DIV / SQRT a Q read sees, which CLIPs an FCAND).
    //
    // Layout (pcs in bytes):
    //   0x0000  MSCAL init; 0x1120: the blade models at 736 from integers to floats, once per upload (735.w).
    //   0x0858  MSCNT entry: b 0x160.
    //   0x0180  per triangle (6 qwords: 3 corners, colour, normal ..., random seed): 0x02e0 makes 8 random points in it at a
    //           time into the list at 928 (3 qwords per point).
    //   0x0868  draws the list: 4 points per packet (buffer 993.z, swapped with 993.w after XGKICK);
    //   0x09b0  one point: 8 quads of the blade model (4 vertices each), projection, fade by distance, clip judgement.
    namespace
    {
        template <uint32_t M>
        VU_INLINE V mix(V dst, V src) { return _mm_blend_ps(dst, src, M); }
        VU_INLINE float floatBits(uint32_t bits)
        {
            float f;
            std::memcpy(&f, &bits, 4);
            return f;
        }
        VU_INLINE uint32_t laneBits(V v, uint32_t c)
        {
            alignas(16) uint32_t t[4];
            _mm_store_si128(reinterpret_cast<__m128i *>(t), _mm_castps_si128(v));
            return t[c];
        }
        // RNEXT n times: bit 0 = bit 4 ^ bit 22, shifted in from the right; up to 5 steps at once.
        template <uint32_t N>
        VU_INLINE uint32_t rng(uint32_t r)
        {
            for (uint32_t i = 0; i < N / 5u; ++i)
                r = ((r << 5) | ((r ^ (r >> 18)) & 0x1Fu)) & 0x7FFFFFu;
            for (uint32_t i = 0; i < N % 5u; ++i)
                r = ((r << 1) | (((r >> 4) ^ (r >> 22)) & 1u)) & 0x7FFFFFu;
            return r;
        }
        VU_INLINE V rngValue(uint32_t r) { return _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(0x3F800000u | r))); }
        VU_INLINE float vsqrt(float v) { return std::sqrt(std::fabs(normalizeOperand(v))); }
        // CLIPw.xyz: +x -x +y -y +z -z (bits 0-5).
        VU_INLINE uint32_t outside(V v, V w)
        {
            static constexpr uint8_t kSpread[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
            const uint32_t bits = laneBits(w, 3);
            const __m128i limit = _mm_set1_epi32((bits & 0x7F800000u) != 0u ? static_cast<int>(bits & 0x7FFFFFFFu) : 0x007FFFFF);
            const __m128i i = _mm_castps_si128(v);
            const __m128i n = _mm_xor_si128(i, _mm_set1_epi32(static_cast<int>(0x80000000u)));
            const uint32_t over = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(i, limit)))) & 7u;
            const uint32_t under = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(n, limit)))) & 7u;
            return static_cast<uint32_t>(kSpread[over]) | (static_cast<uint32_t>(kSpread[under]) << 1);
        }

        bool grassTemplates(Ctx &ctx, Regs &g, uint32_t &random)
        {
            VU1State &s = ctx.s;
            (void)s;
            const V vf00 = g.r[0], zero = _mm_setzero_ps();
            float I = g.i;
            uint32_t R = random;
            V v1 = g.r[1];
            V v2 = g.r[2];
            V v3 = g.r[3];
            V v4 = g.r[4];
            V v5 = g.r[5];
            V v6 = g.r[6];
            V v7 = g.r[7];
            V v8 = g.r[8];
            V v9 = g.r[9];
            V v10 = g.r[10];
            V v11 = g.r[11];
            V v12 = g.r[12];
            int32_t i2 = g.vi[2];
            int32_t i3 = g.vi[3];
            i2 = 736;
            v6 = mix<7>(v6, ctx.load(i2 + 1));
            I = floatBits(0x39800000u);
            v1 = mix<1>(v1, fmac<AR_ADD>(vf00, _mm_set1_ps(I), zero, 1));
            v5 = ctx.load(i2 + 2);
            v2 = mix<7>(v2, itof(v6, 0));                                         // 1140
            v10 = mix<7>(v10, ctx.load(i2));
            v7 = mix<7>(v7, ctx.load(i2 + 3));
            v2 = mix<7>(v2, fmac<AR_MUL>(v2, bc(v1, 0), zero, 7));
            v6 = ctx.load(i2 + 5);
            v5 = itof(v5, 0);
            v3 = mix<7>(v3, ctx.load(i2 + 4));
            v10 = mix<7>(v10, itof(v10, 0));
            i3 = vi16(i2 + 192);
            v7 = mix<7>(v7, itof(v7, 0));
            i2 = vi16(i2 + 6);
            v6 = itof(v6, 0);
            ctx.store(i2 - 5, v2, 7);
            do
            {
                v12 = mix<7>(v12, itof(v3, 0));
                v4 = mix<7>(v4, ctx.load(i2 + 1));
                v11 = mix<7>(v11, fmac<AR_MUL>(v10, bc(v1, 0), zero, 7));             // 1180
                v2 = ctx.load(i2 + 2);
                v10 = fmac<AR_MUL>(v5, bc(v1, 0), zero, 15);
                v5 = mix<7>(v5, ctx.load(i2 + 3));
                v9 = mix<7>(v9, fmac<AR_MUL>(v7, bc(v1, 0), zero, 7));
                v3 = mix<7>(v3, ctx.load(i2 + 4));
                v8 = mix<7>(v8, itof(v4, 0));
                v4 = ctx.load(i2 + 5);
                v12 = mix<7>(v12, fmac<AR_MUL>(v12, bc(v1, 0), zero, 7));
                v7 = mix<7>(v7, ctx.load(i2));
                ctx.store(i2 - 6, v11, 7);
                v11 = fmac<AR_MUL>(v6, bc(v1, 0), zero, 15);
                ctx.store(i2 - 4, v10, 15);
                ctx.store(i2 - 3, v9, 7);
                v6 = mix<7>(v6, fmac<AR_MUL>(v8, bc(v1, 0), zero, 7));                // 11c0
                ctx.store(i2 - 2, v12, 7);
                v10 = mix<7>(v10, itof(v7, 0));
                i2 = vi16(i2 + 6);
                v7 = mix<7>(v7, itof(v5, 0));
                ctx.store(i2 - 7, v11, 15);
                v5 = itof(v2, 0);
                ctx.store(i2 - 5, v6, 7);
                v6 = itof(v4, 0);
            } while (i2 != i3);
            v2 = mix<7>(v2, itof(v3, 0));
            v10 = mix<7>(v10, fmac<AR_MUL>(v10, bc(v1, 0), zero, 7));
            v5 = fmac<AR_MUL>(v5, bc(v1, 0), zero, 15);
            v7 = mix<7>(v7, fmac<AR_MUL>(v7, bc(v1, 0), zero, 7));                // 1200
            v2 = mix<7>(v2, fmac<AR_MUL>(v2, bc(v1, 0), zero, 7));
            ctx.store(i2 - 6, v10, 7);
            ctx.store(i2 - 4, v5, 15);
            v5 = fmac<AR_MUL>(v6, bc(v1, 0), zero, 15);
            ctx.store(i2 - 3, v7, 7);
            ctx.store(i2 - 2, v2, 7);
            ctx.store(i2 - 1, v5, 15);
            g.i = I;
            random = R;
            g.r[1] = v1;
            g.r[2] = v2;
            g.r[3] = v3;
            g.r[4] = v4;
            g.r[5] = v5;
            g.r[6] = v6;
            g.r[7] = v7;
            g.r[8] = v8;
            g.r[9] = v9;
            g.r[10] = v10;
            g.r[11] = v11;
            g.r[12] = v12;
            g.vi[2] = i2;
            g.vi[3] = i3;
            return true;
        }

        bool grassBlades(Ctx &ctx, Regs &g, uint32_t &random)
        {
            VU1State &s = ctx.s;
            (void)s;
            const V vf00 = g.r[0], zero = _mm_setzero_ps();
            float I = g.i;
            uint32_t R = random;
            V v1 = g.r[1];
            V v2 = g.r[2];
            V v3 = g.r[3];
            V v4 = g.r[4];
            V v5 = g.r[5];
            V v6 = g.r[6];
            V v7 = g.r[7];
            V v8 = g.r[8];
            V v9 = g.r[9];
            V v10 = g.r[10];
            V v12 = g.r[12];
            V v13 = g.r[13];
            V v14 = g.r[14];
            V v15 = g.r[15];
            V v16 = g.r[16];
            V v17 = g.r[17];
            V v18 = g.r[18];
            V v19 = g.r[19];
            V v20 = g.r[20];
            V v21 = g.r[21];
            V v22 = g.r[22];
            V v23 = g.r[23];
            V v24 = g.r[24];
            V v25 = g.r[25];
            V v26 = g.r[26];
            V v27 = g.r[27];
            V v28 = g.r[28];
            V v29 = g.r[29];
            V v30 = g.r[30];
            V v31 = g.r[31];
            V acc = g.acc;
            int32_t i1 = g.vi[1];
            int32_t i5 = g.vi[5];
            int32_t i8 = g.vi[8];
            int32_t i9 = g.vi[9];
            int32_t i10 = g.vi[10];
            int32_t i11 = g.vi[11];
            int32_t i12 = g.vi[12];
            float q0c30 = 0.0f, q0c98 = 0.0f, q0ce8 = 0.0f, q0d48 = 0.0f, q0ee0 = 0.0f, q0f18 = 0.0f, q0f50 = 0.0f, q0fe8 = 0.0f;
            uint32_t c0d10 = 0u, c0d68 = 0u, c0d90 = 0u, c0dd8 = 0u, c0fe0 = 0u, c1028 = 0u, c1050 = 0u, c1088 = 0u;
            v4 = mix<7>(v4, ctx.load(735));
            v9 = mix<3>(v9, ctx.load(734));
            v15 = mix<7>(v15, ctx.load(1019));                                    // 09c0
            v4 = mix<7>(v4, fmac<AR_SUB>(v4, v13, zero, 7));
            v4 = mix<7>(v4, fmac<AR_MUL>(v4, v4, zero, 7));
            R = rng<6>(R);
            v3 = mix<1>(v3, rngValue(R));
            v1 = mix<1>(v1, fmac<AR_ADD>(v4, bc(v4, 1), zero, 1));
            R = rng<6>(R);
            v3 = mix<4>(v3, fmac<AR_ADD>(vf00, bc(v8, 1), zero, 4));
            v9 = mix<4>(v9, rngValue(R));
            v1 = mix<1>(v1, fmac<AR_ADD>(v1, bc(v4, 2), zero, 1));
            v3 = mix<2>(v3, fmac<AR_ADD>(vf00, bc(v8, 0), zero, 2));
            v4 = mix<1>(v4, fmac<AR_SUB>(v3, bc(vf00, 3), zero, 1));
            v15 = mix<7>(v15, fmac<AR_MUL>(v14, v15, zero, 7));                   // 0a40
            v14 = mix<1>(v14, fmac<AR_MUL>(v1, bc(v9, 1), zero, 1));
            R = rng<6>(R);
            v3 = mix<1>(v3, fmac<AR_ADD>(vf00, bc(v8, 0), zero, 1));
            v1 = mix<1>(v1, rngValue(R));
            v4 = mix<2>(v4, fmac<AR_ADD>(vf00, bc(v4, 0), zero, 2));
            v1 = mix<6>(v1, ctx.load(995));
            v9 = mix<4>(v9, fmac<AR_SUB>(v9, bc(vf00, 3), zero, 4));
            I = floatBits(0x40000000u);
            v2 = mix<1>(v2, fmac<AR_ADD>(v14, bc(v9, 0), zero, 1));
            v14 = mix<2>(v14, ctx.load(996));
            v14 = mix<1>(v14, fmac<AR_SUB>(v1, bc(vf00, 3), zero, 1));
            i8 = vi16(static_cast<int32_t>(laneBits(v13, 3)));
            v4 = mix<3>(v4, fmac<AR_MUL>(v4, bc(v1, 1), zero, 3));
            i8 = vi16(i8 + 736);
            v4 = mix<4>(v4, fmac<AR_MUL>(v9, bc(v1, 2), zero, 4));                // 0a80
            v1 = mix<11>(v1, ctx.load(1008));
            v30 = mix<1>(v30, vmax(v2, vf00));
            v28 = mix<7>(v28, ctx.load(i8 + 1));
            v14 = mix<1>(v14, fmac<AR_MUL>(v14, _mm_set1_ps(I), zero, 1));
            I = floatBits(0x3f800000u);
            v16 = mix<2>(v16, fmac<AR_ADD>(vf00, bc(v8, 3), zero, 2));
            v21 = ctx.load(i8 + 2);
            v9 = mix<7>(v9, fmac<AR_ADD>(v3, v4, zero, 7));
            v4 = ctx.load(1011);
            v26 = mix<1>(v26, vmin(v30, bc(vf00, 3)));
            v14 = mix<1>(v14, fmac<AR_SUB>(v14, _mm_set1_ps(I), zero, 1));
            v19 = ctx.load(i8 + 5);
            v16 = mix<1>(v16, fmac<AR_ADD>(vf00, bc(v8, 2), zero, 1));
            v20 = mix<1>(v20, fmac<AR_ADD>(vf00, bc(v21, 2), zero, 1));           // 0ac0
            v15 = mix<8>(v15, fmac<AR_MUL>(v14, bc(v26, 0), zero, 8));
            v26 = mix<1>(v26, fmac<AR_MUL>(v14, bc(v14, 1), zero, 1));
            v14 = mix<1>(v14, ctx.load(996));
            v25 = mix<3>(v25, fmac<AR_ADD>(v21, v16, zero, 3));
            v21 = mix<7>(v21, ctx.load(i8 + 3));
            v17 = mix<1>(v17, fmac<AR_ADD>(vf00, bc(v19, 2), zero, 1));
            v26 = mix<1>(v26, fmac<AR_MUL>(v14, bc(v26, 0), zero, 1));
            v18 = mix<3>(v18, fmac<AR_ADD>(v19, v16, zero, 3));
            v19 = mix<7>(v19, ctx.load(i8 + 4));
            v14 = mix<1>(v14, fmac<AR_ADD>(v14, v26, zero, 1));
            v20 = mix<4>(v20, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
            v10 = mix<4>(v10, fmac<AR_ADD>(vf00, bc(v14, 0), zero, 4));
            v14 = mix<7>(v14, ctx.load(i8));
            v17 = mix<4>(v17, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
            v25 = mix<4>(v25, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));          // 0b40
            v20 = mix<2>(v20, fmac<AR_ADD>(vf00, bc(v21, 3), zero, 2));
            v17 = mix<2>(v17, fmac<AR_ADD>(vf00, bc(v19, 3), zero, 2));
            ctx.store(996, v10, 4);
            acc = fmac<AR_MUL>(v4, bc(vf00, 3), zero, 15);
            v1 = mix<4>(v1, ctx.load(996));
            v15 = ftoi(v15, 0);
            v20 = mix<3>(v20, fmac<AR_ADD>(v20, v16, zero, 3));
            v17 = mix<3>(v17, fmac<AR_ADD>(v17, v16, zero, 3));
            v10 = mix<4>(v10, fmac<AR_MUL>(v14, bc(v1, 2), zero, 4));
            v18 = mix<4>(v18, fmac<AR_MUL>(v28, bc(v1, 2), zero, 4));             // 0b80
            v2 = mix<4>(v2, fmac<AR_MUL>(v21, bc(v1, 2), zero, 4));
            v1 = mix<4>(v1, fmac<AR_MUL>(v19, bc(v1, 2), zero, 4));
            v14 = mix<3>(v14, fmac<AR_ADD>(v14, bc(v10, 2), zero, 3));
            v28 = mix<3>(v28, fmac<AR_ADD>(v28, bc(v18, 2), zero, 3));
            v21 = mix<3>(v21, fmac<AR_ADD>(v21, bc(v2, 2), zero, 3));
            v19 = mix<3>(v19, fmac<AR_ADD>(v19, bc(v1, 2), zero, 3));
            v22 = mix<7>(v22, fmac<AR_MUL>(v14, v9, zero, 7));
            v14 = mix<7>(v14, fmac<AR_MUL>(v28, v9, zero, 7));                    // 0bc0
            v23 = mix<7>(v23, fmac<AR_MUL>(v21, v9, zero, 7));
            v28 = mix<7>(v28, fmac<AR_MUL>(v19, v9, zero, 7));
            v21 = mix<7>(v21, fmac<AR_ADD>(v22, v13, zero, 7));
            v14 = mix<7>(v14, fmac<AR_ADD>(v14, v13, zero, 7));
            v2 = mix<11>(v2, ctx.load(1009));
            v19 = mix<7>(v19, fmac<AR_ADD>(v23, v13, zero, 7));
            v3 = ctx.load(1010);
            v28 = mix<7>(v28, fmac<AR_ADD>(v28, v13, zero, 7));
            acc = mix<11>(acc, fmac<AR_MADD>(v1, bc(v21, 0), acc, 11));
            acc = mix<11>(acc, fmac<AR_MADD>(v2, bc(v21, 1), acc, 11));           // 0c00
            v21 = fmac<AR_MADD>(v3, bc(v21, 2), acc, 15);
            acc = fmac<AR_MUL>(v4, bc(vf00, 3), zero, 15);
            acc = mix<11>(acc, fmac<AR_MADD>(v1, bc(v14, 0), acc, 11));
            acc = mix<11>(acc, fmac<AR_MADD>(v2, bc(v14, 1), acc, 11));
            v26 = mix<11>(v26, ctx.load(992));
            v14 = fmac<AR_MADD>(v3, bc(v14, 2), acc, 15);
            acc = fmac<AR_MUL>(v4, bc(vf00, 3), zero, 15);
            q0c30 = vdiv(lane(vf00, 3), lane(v21, 3));
            v18 = mix<4>(v18, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
            v6 = mix<8>(v6, fmac<AR_SUB>(v21, bc(v26, 1), zero, 8));              // 0c40
            acc = mix<11>(acc, fmac<AR_MADD>(v1, bc(v19, 0), acc, 11));
            v5 = mix<8>(v5, fmac<AR_SUB>(v14, bc(v26, 1), zero, 8));
            acc = mix<11>(acc, fmac<AR_MADD>(v2, bc(v19, 1), acc, 11));
            v6 = mix<8>(v6, fmac<AR_MUL>(v6, bc(v26, 0), zero, 8));
            v23 = mix<1>(v23, fmac<AR_ADD>(vf00, _mm_set1_ps(q0c30), zero, 1));
            v19 = fmac<AR_MADD>(v3, bc(v19, 2), acc, 15);
            acc = fmac<AR_MUL>(v4, bc(vf00, 3), zero, 15);
            v5 = mix<8>(v5, fmac<AR_MUL>(v5, bc(v26, 0), zero, 8));               // 0c80
            acc = mix<11>(acc, fmac<AR_MADD>(v1, bc(v28, 0), acc, 11));
            v6 = mix<8>(v6, vmax(v6, vf00));
            v23 = mix<7>(v23, fmac<AR_MUL>(v21, bc(v23, 0), zero, 7));
            q0c98 = vdiv(lane(vf00, 3), lane(v14, 3));
            acc = mix<11>(acc, fmac<AR_MADD>(v2, bc(v28, 1), acc, 11));
            v26 = mix<4>(v26, ctx.load(1021));
            v7 = mix<8>(v7, fmac<AR_SUB>(v19, bc(v26, 1), zero, 8));
            v5 = mix<8>(v5, vmax(v5, vf00));
            v28 = fmac<AR_MADD>(v3, bc(v28, 2), acc, 15);
            acc = mix<4>(acc, fmac<AR_ADD>(vf00, v26, zero, 4));                  // 0cc0
            v24 = mix<7>(v24, ctx.load(1022));
            v20 = mix<8>(v20, vmin(v6, v26));
            v22 = mix<2>(v22, fmac<AR_ADD>(vf00, _mm_set1_ps(q0c98), zero, 2));
            v30 = mix<7>(v30, ctx.load(1017));
            v6 = mix<8>(v6, fmac<AR_MUL>(v7, bc(v26, 0), zero, 8));
            ctx.store(i5, v25, 7);
            v25 = mix<4>(v25, fmac<AR_MADD>(v24, bc(v21, 3), acc, 4));
            v25 = mix<3>(v25, fmac<AR_MUL>(v21, v24, zero, 3));
            q0ce8 = vdiv(lane(vf00, 3), lane(v19, 3));
            ctx.store(i5 + 3, v20, 7);
            v20 = mix<7>(v20, fmac<AR_ADD>(v23, v30, zero, 7));
            v7 = mix<8>(v7, fmac<AR_SUB>(v28, bc(v26, 1), zero, 8));
            v21 = mix<4>(v21, fmac<AR_MADD>(v24, bc(v14, 3), acc, 4));            // 0d00
            v6 = mix<8>(v6, vmax(v6, vf00));
            c0d10 = outside(v25, v21);
            v21 = mix<3>(v21, fmac<AR_MUL>(v14, v24, zero, 3));
            i9 = vi16(i5 + 72);
            v1 = mix<4>(v1, fmac<AR_ADD>(vf00, _mm_set1_ps(q0ce8), zero, 4));
            i8 = vi16(i8 + 6);
            ctx.store(i5 + 7, v17, 7);
            v17 = mix<8>(v17, vmin(v5, v26));
            v17 = mix<7>(v17, fmac<AR_MUL>(v14, bc(v22, 1), zero, 7));
            i10 = 32767;
            v25 = ftoi(v20, 4);
            i10 = vi16(i10 + 1);
            ctx.store(i5 + 5, v18, 7);                                            // 0d40
            v18 = mix<7>(v18, fmac<AR_MUL>(v19, bc(v1, 2), zero, 7));
            v5 = mix<8>(v5, fmac<AR_MUL>(v7, bc(v26, 0), zero, 8));
            q0d48 = vdiv(lane(vf00, 3), lane(v28, 3));
            v14 = mix<3>(v14, fmac<AR_MUL>(v19, v24, zero, 3));
            i1 = 1;
            v17 = mix<7>(v17, fmac<AR_ADD>(v17, v30, zero, 7));
            i11 = vi16(i1 + 32767);
            v20 = mix<8>(v20, vmin(v6, v26));
            i11 = vi16(i10 & i11);
            c0d68 = outside(v21, v14);
            i1 = vi16(static_cast<int32_t>(laneBits(v25, 3)));
            v14 = mix<4>(v14, fmac<AR_MADD>(v24, bc(v19, 3), acc, 4));
            i11 = vi16(i1 | i11);
            v20 = mix<7>(v20, fmac<AR_ADD>(v18, v30, zero, 7));
            v25 = mix<8>(v25, _mm_castsi128_ps(_mm_set1_epi32(i11)));
            v5 = mix<8>(v5, vmax(v5, vf00));                                      // 0d80
            ctx.store(i5 + 1, v15, 15);
            v19 = mix<7>(v19, fmac<AR_MUL>(v28, _mm_set1_ps(q0d48), zero, 7));
            i5 = vi16(i5 + 9);
            c0d90 = outside(v14, v19);
            i1 = 1;
            ctx.store(i5 - 7, v25, 15);
            v25 = mix<3>(v25, fmac<AR_MUL>(v28, v24, zero, 3));
            v18 = mix<8>(v18, vmin(v5, v26));
            i11 = vi16(i1 + 32767);
            v18 = mix<7>(v18, fmac<AR_ADD>(v19, v30, zero, 7));
            i11 = vi16(i10 & i11);
            R = rng<32>(R);
            do
            {
                v25 = mix<4>(v25, fmac<AR_MADD>(v24, bc(v28, 3), acc, 4));
                v17 = ftoi(v17, 4);
                v19 = mix<4>(v19, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));          // 0dc0
                v28 = mix<7>(v28, ctx.load(i8 + 1));
                v14 = mix<4>(v14, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                v27 = ctx.load(i8 + 2);
                acc = fmac<AR_MUL>(v4, bc(vf00, 3), zero, 15);
                v23 = mix<7>(v23, ctx.load(i8));
                c0dd8 = outside(v25, v28);
                v18 = ftoi(v18, 4);
                v25 = ctx.load(i8 + 5);
                v19 = mix<1>(v19, fmac<AR_ADD>(vf00, bc(v27, 2), zero, 1));
                i1 = (c0d10 | c0d68 | c0d90) != 0u ? 1 : 0;
                v19 = mix<2>(v19, fmac<AR_ADD>(vf00, bc(v27, 3), zero, 2));
                v22 = mix<3>(v22, fmac<AR_ADD>(v27, v16, zero, 3));
                v1 = mix<4>(v1, ctx.load(996));
                v26 = mix<1>(v26, fmac<AR_ADD>(vf00, bc(v25, 2), zero, 1));           // 0e00
                v26 = mix<2>(v26, fmac<AR_ADD>(vf00, bc(v25, 3), zero, 2));
                v21 = mix<3>(v21, fmac<AR_ADD>(v25, v16, zero, 3));
                v27 = mix<7>(v27, ctx.load(i8 + 3));
                v19 = mix<3>(v19, fmac<AR_ADD>(v19, v16, zero, 3));
                v25 = mix<7>(v25, ctx.load(i8 + 4));
                v12 = mix<4>(v12, fmac<AR_MUL>(v23, bc(v1, 2), zero, 4));
                v10 = mix<4>(v10, fmac<AR_MUL>(v28, bc(v1, 2), zero, 4));
                v2 = mix<4>(v2, fmac<AR_MUL>(v27, bc(v1, 2), zero, 4));
                v1 = mix<4>(v1, fmac<AR_MUL>(v25, bc(v1, 2), zero, 4));
                v14 = mix<3>(v14, fmac<AR_ADD>(v26, v16, zero, 3));                   // 0e40
                v23 = mix<3>(v23, fmac<AR_ADD>(v23, bc(v12, 2), zero, 3));
                v28 = mix<3>(v28, fmac<AR_ADD>(v28, bc(v10, 2), zero, 3));
                v27 = mix<3>(v27, fmac<AR_ADD>(v27, bc(v2, 2), zero, 3));
                v25 = mix<3>(v25, fmac<AR_ADD>(v25, bc(v1, 2), zero, 3));
                v29 = mix<7>(v29, fmac<AR_MUL>(v23, v9, zero, 7));
                v23 = mix<7>(v23, fmac<AR_MUL>(v28, v9, zero, 7));
                v31 = mix<7>(v31, fmac<AR_MUL>(v27, v9, zero, 7));
                v28 = mix<7>(v28, fmac<AR_MUL>(v25, v9, zero, 7));                    // 0e80
                v27 = mix<7>(v27, fmac<AR_ADD>(v29, v13, zero, 7));
                v23 = mix<7>(v23, fmac<AR_ADD>(v23, v13, zero, 7));
                v25 = mix<7>(v25, fmac<AR_ADD>(v31, v13, zero, 7));
                v28 = mix<7>(v28, fmac<AR_ADD>(v28, v13, zero, 7));
                acc = mix<11>(acc, fmac<AR_MADD>(v1, bc(v27, 0), acc, 11));
                acc = mix<11>(acc, fmac<AR_MADD>(v2, bc(v27, 1), acc, 11));
                v27 = fmac<AR_MADD>(v3, bc(v27, 2), acc, 15);
                acc = fmac<AR_MUL>(v4, bc(vf00, 3), zero, 15);                        // 0ec0
                acc = mix<11>(acc, fmac<AR_MADD>(v1, bc(v23, 0), acc, 11));
                acc = mix<11>(acc, fmac<AR_MADD>(v2, bc(v23, 1), acc, 11));
                v26 = mix<11>(v26, ctx.load(992));
                v23 = fmac<AR_MADD>(v3, bc(v23, 2), acc, 15);
                acc = fmac<AR_MUL>(v4, bc(vf00, 3), zero, 15);
                q0ee0 = vdiv(lane(vf00, 3), lane(v27, 3));
                v21 = mix<4>(v21, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                v6 = mix<8>(v6, fmac<AR_SUB>(v27, bc(v26, 1), zero, 8));
                i12 = vi16(static_cast<int32_t>(laneBits(v17, 3)));
                acc = mix<11>(acc, fmac<AR_MADD>(v1, bc(v25, 0), acc, 11));
                i12 = vi16(i12 | i11);
                v20 = ftoi(v20, 4);                                                   // 0f00
                i11 = vi16(i1 + 32767);
                v5 = mix<8>(v5, fmac<AR_SUB>(v23, bc(v26, 1), zero, 8));
                i1 = (c0d68 | c0d90 | c0dd8) != 0u ? 1 : 0;
                acc = mix<11>(acc, fmac<AR_MADD>(v2, bc(v25, 1), acc, 11));
                v17 = mix<8>(v17, _mm_castsi128_ps(_mm_set1_epi32(i12)));
                v6 = mix<8>(v6, fmac<AR_MUL>(v6, bc(v26, 0), zero, 8));
                q0f18 = vdiv(lane(vf00, 3), lane(v23, 3));
                v31 = mix<1>(v31, fmac<AR_ADD>(vf00, _mm_set1_ps(q0ee0), zero, 1));
                i12 = vi16(i10 & i11);
                v25 = fmac<AR_MADD>(v3, bc(v25, 2), acc, 15);
                i11 = vi16(i1 + 32767);
                acc = fmac<AR_MUL>(v4, bc(vf00, 3), zero, 15);
                i1 = vi16(static_cast<int32_t>(laneBits(v20, 3)));
                v5 = mix<8>(v5, fmac<AR_MUL>(v5, bc(v26, 0), zero, 8));
                i11 = vi16(i10 & i11);
                acc = mix<11>(acc, fmac<AR_MADD>(v1, bc(v28, 0), acc, 11));           // 0f40
                i10 = vi16(i1 | i12);
                v20 = mix<8>(v20, vmax(v6, vf00));
                i1 = vi16(static_cast<int32_t>(laneBits(v18, 3)));
                v31 = mix<7>(v31, fmac<AR_MUL>(v27, bc(v31, 0), zero, 7));
                q0f50 = vdiv(lane(vf00, 3), lane(v25, 3));
                acc = mix<11>(acc, fmac<AR_MADD>(v2, bc(v28, 1), acc, 11));
                v22 = mix<4>(v22, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                v6 = mix<8>(v6, fmac<AR_SUB>(v25, bc(v26, 1), zero, 8));
                v29 = mix<2>(v29, fmac<AR_ADD>(vf00, _mm_set1_ps(q0f18), zero, 2));
                i11 = vi16(i1 | i11);
                v5 = mix<8>(v5, vmax(v5, vf00));
                v18 = mix<8>(v18, _mm_castsi128_ps(_mm_set1_epi32(i11)));
                v28 = fmac<AR_MADD>(v3, bc(v28, 2), acc, 15);                         // 0f80
                acc = mix<4>(acc, fmac<AR_ADD>(vf00, v26, zero, 4));
                i8 = vi16(i8 + 6);
                v19 = mix<8>(v19, vmin(v20, v26));
                ctx.store(i5, v22, 7);
                v1 = mix<4>(v1, fmac<AR_ADD>(vf00, _mm_set1_ps(q0f50), zero, 4));
                ctx.store(i5 + 1, v15, 15);
                v7 = mix<8>(v7, fmac<AR_MUL>(v6, bc(v26, 0), zero, 8));
                v20 = mix<8>(v20, _mm_castsi128_ps(_mm_set1_epi32(i10)));
                v27 = mix<4>(v27, fmac<AR_MADD>(v24, bc(v27, 3), acc, 4));
                ctx.store(i5 + 3, v19, 7);
                v27 = mix<3>(v27, fmac<AR_MUL>(v27, v24, zero, 3));
                ctx.store(i5 - 5, v17, 15);
                v19 = mix<7>(v19, fmac<AR_ADD>(v31, v30, zero, 7));
                ctx.store(i5 + 5, v21, 7);
                v6 = mix<8>(v6, fmac<AR_SUB>(v28, bc(v26, 1), zero, 8));              // 0fc0
                ctx.store(i5 - 3, v20, 15);
                ctx.store(i5 + 7, v14, 7);
                v14 = mix<4>(v14, fmac<AR_MADD>(v24, bc(v23, 3), acc, 4));
                v20 = mix<7>(v20, fmac<AR_MUL>(v25, bc(v1, 2), zero, 7));
                ctx.store(i5 - 1, v18, 15);
                v20 = mix<8>(v20, vmax(v7, vf00));
                c0fe0 = outside(v27, v27);
                v14 = mix<3>(v14, fmac<AR_MUL>(v23, v24, zero, 3));
                q0fe8 = vdiv(lane(vf00, 3), lane(v28, 3));
                v17 = mix<8>(v17, vmin(v5, v26));
                i10 = 32767;
                v17 = mix<7>(v17, fmac<AR_MUL>(v23, bc(v29, 1), zero, 7));
                i10 = vi16(i10 + 1);
                v18 = ftoi(v19, 4);                                                   // 1000
                i1 = (c0d90 | c0dd8 | c0fe0) != 0u ? 1 : 0;
                v5 = mix<8>(v5, fmac<AR_MUL>(v6, bc(v26, 0), zero, 8));
                i11 = vi16(i1 + 32767);
                v23 = mix<3>(v23, fmac<AR_MUL>(v25, v24, zero, 3));
                i11 = vi16(i10 & i11);
                v17 = mix<7>(v17, fmac<AR_ADD>(v17, v30, zero, 7));
                v20 = mix<8>(v20, vmin(v20, v26));
                i1 = vi16(static_cast<int32_t>(laneBits(v18, 3)));
                c1028 = outside(v14, v23);
                i11 = vi16(i1 | i11);
                v23 = mix<4>(v23, fmac<AR_MADD>(v24, bc(v25, 3), acc, 4));
                v20 = mix<7>(v20, fmac<AR_ADD>(v20, v30, zero, 7));
                v18 = mix<8>(v18, _mm_castsi128_ps(_mm_set1_epi32(i11)));
                v5 = mix<8>(v5, vmax(v5, vf00));                                      // 1040
                i5 = vi16(i5 + 9);
                v25 = mix<7>(v25, fmac<AR_MUL>(v28, _mm_set1_ps(q0fe8), zero, 7));
                i1 = (c0dd8 | c0fe0 | c1028) != 0u ? 1 : 0;
                c1050 = outside(v23, v25);
                i11 = vi16(i1 + 32767);
                ctx.store(i5 - 7, v18, 15);
                v18 = mix<8>(v18, vmin(v5, v26));
                i11 = vi16(i10 & i11);
                v18 = mix<7>(v18, fmac<AR_ADD>(v25, v30, zero, 7));
                v25 = mix<3>(v25, fmac<AR_MUL>(v28, v24, zero, 3));
                R = rng<32>(R);
                c0d10 = c0fe0; // the next turn reads the last three
                c0d68 = c1028;
                c0d90 = c1050;
            } while (i5 != i9);
            v25 = mix<4>(v25, fmac<AR_MADD>(v24, bc(v28, 3), acc, 4));
            v17 = ftoi(v17, 4);                                                   // 1080
            c1088 = outside(v25, v28);
            i1 = (c0fe0 | c1028 | c1050) != 0u ? 1 : 0;
            i8 = vi16(static_cast<int32_t>(laneBits(v17, 3)));
            i8 = vi16(i8 | i11);
            i11 = vi16(i1 + 32767);
            v20 = ftoi(v20, 4);
            i1 = (c1028 | c1050 | c1088) != 0u ? 1 : 0;
            v17 = mix<8>(v17, _mm_castsi128_ps(_mm_set1_epi32(i8)));
            i8 = vi16(i10 & i11);
            v18 = ftoi(v18, 4);                                                   // 10c0
            i11 = vi16(i1 + 32767);
            i1 = vi16(static_cast<int32_t>(laneBits(v20, 3)));
            i11 = vi16(i10 & i11);
            i10 = vi16(i1 | i8);
            i1 = vi16(static_cast<int32_t>(laneBits(v18, 3)));
            i11 = vi16(i1 | i11);
            v18 = mix<8>(v18, _mm_castsi128_ps(_mm_set1_epi32(i11)));
            v20 = mix<8>(v20, _mm_castsi128_ps(_mm_set1_epi32(i10)));
            ctx.store(i5 - 5, v17, 15);                                           // 1100
            ctx.store(i5 - 1, v18, 15);
            ctx.store(i5 - 3, v20, 15);
            g.q = q0fe8;
            s.clip = (c0fe0 << 18) | (c1028 << 12) | (c1050 << 6) | c1088;
            ctx.cycles += 780u;
            g.i = I;
            random = R;
            g.r[1] = v1;
            g.r[2] = v2;
            g.r[3] = v3;
            g.r[4] = v4;
            g.r[5] = v5;
            g.r[6] = v6;
            g.r[7] = v7;
            g.r[9] = v9;
            g.r[10] = v10;
            g.r[12] = v12;
            g.r[14] = v14;
            g.r[15] = v15;
            g.r[16] = v16;
            g.r[17] = v17;
            g.r[18] = v18;
            g.r[19] = v19;
            g.r[20] = v20;
            g.r[21] = v21;
            g.r[22] = v22;
            g.r[23] = v23;
            g.r[24] = v24;
            g.r[25] = v25;
            g.r[26] = v26;
            g.r[27] = v27;
            g.r[28] = v28;
            g.r[29] = v29;
            g.r[30] = v30;
            g.r[31] = v31;
            g.acc = acc;
            g.vi[1] = i1;
            g.vi[5] = i5;
            g.vi[8] = i8;
            g.vi[9] = i9;
            g.vi[10] = i10;
            g.vi[11] = i11;
            g.vi[12] = i12;
            return true;
        }

        bool grassDraw(Ctx &ctx, Regs &g, uint32_t &random)
        {
            VU1State &s = ctx.s;
            (void)s;
            const V vf00 = g.r[0], zero = _mm_setzero_ps();
            float I = g.i;
            uint32_t R = random;
            V v8 = g.r[8];
            V v13 = g.r[13];
            V v14 = g.r[14];
            int32_t i1 = g.vi[1];
            int32_t i4 = g.vi[4];
            int32_t i5 = g.vi[5];
            int32_t i6 = g.vi[6];
            int32_t i7 = g.vi[7];
            i4 = 928;
            uint32_t turns = 0u;
            do
            {
                if (++turns > 4096u)
                    return false; // the counter never meets 0: the engine runs to its budget
                i5 = ctx.ilw(993, 2);
                v13 = mix<14>(v13, ctx.load(733));
                i7 = 16384;                                                           // 0880
                i6 = 32;
                i7 = vi16(i7 + i7);
                i6 = vi16(i7 | i6);
                ctx.store(i5, v13, 14);
                ctx.isw(i5, i6, 1);
                i5 = vi16(i5 + 1);
                v13 = ctx.load(i4);
                v14 = ctx.load(i4 + 2);                                               // 08c0
                v8 = ctx.load(i4 + 1);
                i7 = 284;
                i6 = vi16(i4 + 3);
                g.i = I;
                random = R;
                g.r[8] = v8;
                g.r[13] = v13;
                g.r[14] = v14;
                g.vi[1] = i1;
                g.vi[4] = i4;
                g.vi[5] = i5;
                g.vi[6] = i6;
                g.vi[7] = i7;
                grassBlades(ctx, g, random);
                I = g.i;
                R = random;
                v8 = g.r[8];
                v13 = g.r[13];
                v14 = g.r[14];
                i1 = g.vi[1];
                i4 = g.vi[4];
                i5 = g.vi[5];
                i6 = g.vi[6];
                i7 = g.vi[7];
                v13 = ctx.load(i6);
                v14 = ctx.load(i6 + 2);
                v8 = ctx.load(i6 + 1);
                i7 = 289;
                i4 = vi16(i6 + 3);                                                    // 0900
                g.i = I;
                random = R;
                g.r[8] = v8;
                g.r[13] = v13;
                g.r[14] = v14;
                g.vi[1] = i1;
                g.vi[4] = i4;
                g.vi[5] = i5;
                g.vi[6] = i6;
                g.vi[7] = i7;
                grassBlades(ctx, g, random);
                I = g.i;
                R = random;
                v8 = g.r[8];
                v13 = g.r[13];
                v14 = g.r[14];
                i1 = g.vi[1];
                i4 = g.vi[4];
                i5 = g.vi[5];
                i6 = g.vi[6];
                i7 = g.vi[7];
                v13 = ctx.load(i4);
                v14 = ctx.load(i4 + 2);
                v8 = ctx.load(i4 + 1);
                i7 = 294;
                i6 = vi16(i4 + 3);
                g.i = I;
                random = R;
                g.r[8] = v8;
                g.r[13] = v13;
                g.r[14] = v14;
                g.vi[1] = i1;
                g.vi[4] = i4;
                g.vi[5] = i5;
                g.vi[6] = i6;
                g.vi[7] = i7;
                grassBlades(ctx, g, random);
                I = g.i;
                R = random;
                v8 = g.r[8];
                v13 = g.r[13];
                v14 = g.r[14];
                i1 = g.vi[1];
                i4 = g.vi[4];
                i5 = g.vi[5];
                i6 = g.vi[6];
                i7 = g.vi[7];
                v13 = ctx.load(i6);
                v14 = ctx.load(i6 + 2);
                v8 = ctx.load(i6 + 1);                                                // 0940
                i7 = 299;
                i4 = vi16(i6 + 3);
                g.i = I;
                random = R;
                g.r[8] = v8;
                g.r[13] = v13;
                g.r[14] = v14;
                g.vi[1] = i1;
                g.vi[4] = i4;
                g.vi[5] = i5;
                g.vi[6] = i6;
                g.vi[7] = i7;
                grassBlades(ctx, g, random);
                I = g.i;
                R = random;
                v8 = g.r[8];
                v13 = g.r[13];
                v14 = g.r[14];
                i1 = g.vi[1];
                i4 = g.vi[4];
                i5 = g.vi[5];
                i6 = g.vi[6];
                i7 = g.vi[7];
                i1 = ctx.ilw(993, 2);
                i6 = ctx.ilw(993, 3);
                i5 = ctx.ilw(994, 1);
                if (!ctx.kick(i1))
                    return false;
                ctx.isw(993, i6, 4);
                i5 = vi16(i5 - 4);                                                    // 0980
                ctx.isw(993, i1, 8);
                ctx.isw(994, i5, 2);
            } while (i5 != 0);
            g.i = I;
            random = R;
            g.r[8] = v8;
            g.r[13] = v13;
            g.r[14] = v14;
            g.vi[1] = i1;
            g.vi[4] = i4;
            g.vi[5] = i5;
            g.vi[6] = i6;
            g.vi[7] = i7;
            return true;
        }

        bool grassPoints(Ctx &ctx, Regs &g, uint32_t &random)
        {
            VU1State &s = ctx.s;
            (void)s;
            const V vf00 = g.r[0], zero = _mm_setzero_ps();
            float I = g.i;
            uint32_t R = random;
            V v1 = g.r[1];
            V v2 = g.r[2];
            V v3 = g.r[3];
            V v4 = g.r[4];
            V v5 = g.r[5];
            V v6 = g.r[6];
            V v7 = g.r[7];
            V v8 = g.r[8];
            V v9 = g.r[9];
            V v10 = g.r[10];
            V v11 = g.r[11];
            V v12 = g.r[12];
            V v13 = g.r[13];
            V v14 = g.r[14];
            V acc = g.acc;
            int32_t i1 = g.vi[1];
            int32_t i2 = g.vi[2];
            int32_t i3 = g.vi[3];
            int32_t i4 = g.vi[4];
            int32_t i5 = g.vi[5];
            float q0398 = 0.0f, q0410 = 0.0f, q0480 = 0.0f, q04f8 = 0.0f, q0578 = 0.0f, q05f0 = 0.0f, q0688 = 0.0f, q0708 = 0.0f;
            uint32_t turns = 0u;
            i1 = ctx.ilw(993, 0);
            i2 = static_cast<int32_t>(s.itop & 0x3FFu);
            ctx.isw(994, i2, 1);
            ctx.isw(994, i1, 4);
            do
            {
                i1 = ctx.ilw(994, 2);                                                 // 0180
                v10 = mix<4>(v10, ctx.load(734));
                I = floatBits(0x3a000000u);
                i2 = 2047;
                v5 = ctx.load(i1);
                v6 = ctx.load(i1 + 1);
                v7 = ctx.load(i1 + 3);
                v11 = ctx.load(i1 + 2);
                v9 = ctx.load(i1 + 5);                                                // 01c0
                i3 = vi16(i1 + 6);
                v8 = ctx.load(i1 + 4);
                ctx.isw(994, i3, 4);
                v10 = mix<1>(v10, fmac<AR_ADD>(vf00, bc(v7, 3), zero, 1));
                R = laneBits(v9, 0) & 0x7FFFFFu;
                i1 = vi16(static_cast<int32_t>(laneBits(v6, 3)));
                v6 = mix<8>(v6, itof(v6, 0));
                ctx.store(995, v9, 15);
                v7 = mix<8>(v7, itof(v9, 0));
                i3 = vi16(static_cast<int32_t>(laneBits(v9, 3)));
                v10 = mix<1>(v10, fmac<AR_MUL>(v10, bc(v10, 2), zero, 1));            // 0200
                i4 = 2047;
                v6 = mix<8>(v6, fmac<AR_MUL>(v6, _mm_set1_ps(I), zero, 8));
                I = floatBits(0x3a000000u);
                v9 = mix<2>(v9, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 2));
                i3 = vi16(i3 & i4);
                v5 = mix<8>(v5, fmac<AR_MUL>(v7, _mm_set1_ps(I), zero, 8));
                v10 = mix<2>(v10, _mm_castsi128_ps(_mm_set1_epi32(i3)));
                I = floatBits(0x3b800000u);
                v6 = mix<8>(v6, ftoi(v6, 0));
                ctx.store(996, v10, 1);
                ctx.store(996, v9, 2);
                v5 = mix<8>(v5, ftoi(v5, 0));
                i3 = vi16(static_cast<int32_t>(laneBits(v6, 3)));
                i3 = vi16(i3 & i2);
                i5 = vi16(static_cast<int32_t>(laneBits(v5, 3)));
                i4 = vi16(i5 & i4);
                v10 = mix<1>(v10, _mm_castsi128_ps(_mm_set1_epi32(i4)));
                R = rng<6>(R);
                v9 = mix<1>(v9, rngValue(R));
                v10 = mix<3>(v10, itof(v10, 0));
                R = rng<6>(R);
                v9 = mix<2>(v9, rngValue(R));
                i2 = vi16(i1 & i2);                                                   // 02c0
                v11 = itof(v11, 0);
                v9 = mix<8>(v9, _mm_castsi128_ps(_mm_set1_epi32(i3)));
                v10 = mix<3>(v10, fmac<AR_MUL>(v10, _mm_set1_ps(I), zero, 3));
                i1 = 16;
                v12 = mix<3>(v12, fmac<AR_SUB>(v9, bc(vf00, 3), zero, 3));
                i3 = 928;
                for (;;)
                {
                    if (++turns > 8192u)
                        return false;
                    i4 = vi16(i1 - 8);
                    R = rng<2>(R);
                    if (i4 < 0) // no room for 8 points: draw what is there
                    {
                        i4 = 16;                                                              // 0300
                        i4 = vi16(i4 - i1);
                        R = rng<2>(R);
                        if (i4 != 0)
                        {
                            i3 = 103;
                            ctx.isw(994, i4, 2);
                            g.i = I;
                            random = R;
                            g.r[1] = v1;
                            g.r[2] = v2;
                            g.r[3] = v3;
                            g.r[4] = v4;
                            g.r[5] = v5;
                            g.r[6] = v6;
                            g.r[7] = v7;
                            g.r[8] = v8;
                            g.r[9] = v9;
                            g.r[10] = v10;
                            g.r[11] = v11;
                            g.r[12] = v12;
                            g.r[13] = v13;
                            g.r[14] = v14;
                            g.acc = acc;
                            g.vi[1] = i1;
                            g.vi[2] = i2;
                            g.vi[3] = i3;
                            g.vi[4] = i4;
                            g.vi[5] = i5;
                            if (!grassDraw(ctx, g, random))
                                return false;
                            I = g.i;
                            R = random;
                            v1 = g.r[1];
                            v2 = g.r[2];
                            v3 = g.r[3];
                            v4 = g.r[4];
                            v5 = g.r[5];
                            v6 = g.r[6];
                            v7 = g.r[7];
                            v8 = g.r[8];
                            v9 = g.r[9];
                            v10 = g.r[10];
                            v11 = g.r[11];
                            v12 = g.r[12];
                            v13 = g.r[13];
                            v14 = g.r[14];
                            acc = g.acc;
                            i1 = g.vi[1];
                            i2 = g.vi[2];
                            i3 = g.vi[3];
                            i4 = g.vi[4];
                            i5 = g.vi[5];
                            q0398 = 0.0f, q0410 = 0.0f, q0480 = 0.0f, q04f8 = 0.0f, q0578 = 0.0f, q05f0 = 0.0f, q0688 = 0.0f, q0708 = 0.0f;
                        }
                        i1 = 16;
                        i3 = 928;                                                             // 0340
                    }
                    v9 = mix<3>(v9, fmac<AR_ADD>(vf00, v12, zero, 3));
                    v9 = mix<4>(v9, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                    v12 = mix<1>(v12, fmac<AR_MUL>(v10, v12, zero, 1));
                    R = rng<6>(R);
                    v3 = mix<8>(v3, vmax(v9, v9));
                    v2 = mix<1>(v2, rngValue(R));
                    v13 = mix<8>(v13, vmax(v11, v11));
                    v1 = mix<4>(v1, fmac<AR_SUB>(v9, bc(v9, 0), zero, 4));                // 0380
                    v12 = mix<1>(v12, fmac<AR_ADD>(v12, bc(v10, 1), zero, 1));
                    v12 = mix<4>(v12, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                    v1 = mix<8>(v1, vmax(v9, v9));
                    q0398 = vsqrt(lane(v9, 1));
                    v9 = mix<4>(v9, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                    R = rng<6>(R);
                    v12 = mix<1>(v12, vmin(v12, bc(vf00, 3)));
                    v2 = mix<2>(v2, rngValue(R));
                    v2 = mix<8>(v2, vmax(v11, v11));
                    v12 = mix<8>(v12, vmax(v11, v11));
                    v2 = mix<4>(v2, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));            // 03c0
                    v3 = mix<3>(v3, fmac<AR_SUB>(v2, bc(vf00, 3), zero, 3));
                    v2 = mix<2>(v2, fmac<AR_ADD>(vf00, _mm_set1_ps(q0398), zero, 2));
                    R = rng<6>(R);
                    v4 = mix<7>(v4, fmac<AR_MUL>(v11, bc(v12, 0), zero, 7));
                    v1 = mix<1>(v1, rngValue(R));
                    v10 = mix<4>(v10, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                    v12 = mix<3>(v12, fmac<AR_ADD>(vf00, v3, zero, 3));
                    v5 = mix<8>(v5, fmac<AR_SUB>(vf00, bc(v2, 1), zero, 8));
                    v4 = mix<8>(v4, vmax(v11, v11));
                    v3 = mix<1>(v3, fmac<AR_MUL>(v10, v3, zero, 1));                      // 0400
                    R = rng<6>(R);
                    v9 = mix<2>(v9, fmac<AR_MUL>(v2, bc(v9, 0), zero, 2));
                    v1 = mix<2>(v1, rngValue(R));
                    v9 = mix<1>(v9, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 1));
                    q0410 = vsqrt(lane(v12, 1));
                    v3 = mix<4>(v3, fmac<AR_MUL>(v1, bc(v2, 1), zero, 4));
                    v1 = mix<4>(v1, fmac<AR_SUB>(v2, bc(v12, 0), zero, 4));
                    v2 = mix<3>(v2, fmac<AR_SUB>(v1, bc(vf00, 3), zero, 3));
                    acc = mix<7>(acc, fmac<AR_MUL>(v5, bc(v9, 0), zero, 7));
                    v1 = mix<1>(v1, fmac<AR_ADD>(v3, bc(v10, 1), zero, 1));
                    R = rng<6>(R);                                                        // 0440
                    acc = mix<7>(acc, fmac<AR_MADD>(v6, bc(v9, 1), acc, 7));
                    v9 = mix<1>(v9, rngValue(R));
                    v3 = mix<2>(v3, fmac<AR_ADD>(vf00, _mm_set1_ps(q0410), zero, 2));
                    v14 = mix<7>(v14, fmac<AR_MADD>(v7, bc(v3, 2), acc, 7));
                    v13 = mix<1>(v13, vmin(v1, bc(vf00, 3)));
                    v1 = mix<3>(v1, fmac<AR_ADD>(vf00, v2, zero, 3));
                    v5 = mix<8>(v5, fmac<AR_SUB>(vf00, bc(v3, 1), zero, 8));
                    R = rng<6>(R);
                    v3 = mix<1>(v3, fmac<AR_MUL>(v10, v2, zero, 1));
                    v9 = mix<2>(v9, rngValue(R));
                    v12 = mix<2>(v12, fmac<AR_MUL>(v3, bc(v12, 0), zero, 2));
                    v13 = mix<7>(v13, fmac<AR_MUL>(v11, bc(v13, 0), zero, 7));            // 0480
                    q0480 = vsqrt(lane(v1, 1));
                    v12 = mix<1>(v12, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 1));
                    v1 = mix<4>(v1, fmac<AR_MUL>(v1, bc(v3, 1), zero, 4));
                    v2 = mix<3>(v2, fmac<AR_SUB>(v9, bc(vf00, 3), zero, 3));
                    v9 = mix<1>(v9, fmac<AR_ADD>(v3, bc(v10, 1), zero, 1));
                    acc = mix<7>(acc, fmac<AR_MUL>(v5, bc(v12, 0), zero, 7));
                    ctx.store(i3 + 5, v13, 15);
                    R = rng<6>(R);
                    acc = mix<7>(acc, fmac<AR_MADD>(v6, bc(v12, 1), acc, 7));
                    v12 = mix<1>(v12, rngValue(R));
                    v3 = mix<7>(v3, fmac<AR_MADD>(v7, bc(v1, 2), acc, 7));
                    v13 = mix<2>(v13, fmac<AR_ADD>(vf00, _mm_set1_ps(q0480), zero, 2));   // 04c0
                    v12 = mix<4>(v12, fmac<AR_SUB>(v12, bc(v1, 0), zero, 4));
                    v13 = mix<1>(v13, vmin(v9, bc(vf00, 3)));
                    v9 = mix<3>(v9, fmac<AR_ADD>(vf00, v2, zero, 3));
                    v5 = mix<8>(v5, fmac<AR_SUB>(vf00, bc(v13, 1), zero, 8));
                    ctx.store(i3 + 3, v3, 15);
                    R = rng<6>(R);
                    v3 = mix<1>(v3, fmac<AR_MUL>(v10, v2, zero, 1));
                    v12 = mix<2>(v12, rngValue(R));
                    v1 = mix<2>(v1, fmac<AR_MUL>(v13, bc(v1, 0), zero, 2));
                    ctx.store(i3 + 2, v4, 15);
                    v2 = mix<7>(v2, fmac<AR_MUL>(v11, bc(v13, 0), zero, 7));
                    q04f8 = vsqrt(lane(v9, 1));
                    v1 = mix<1>(v1, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 1));              // 0500
                    v12 = mix<4>(v12, fmac<AR_MUL>(v12, bc(v13, 1), zero, 4));
                    v12 = mix<3>(v12, fmac<AR_SUB>(v12, bc(vf00, 3), zero, 3));
                    v4 = mix<1>(v4, fmac<AR_ADD>(v3, bc(v10, 1), zero, 1));
                    acc = mix<7>(acc, fmac<AR_MUL>(v5, bc(v1, 0), zero, 7));
                    ctx.store(i3 + 8, v2, 15);
                    acc = mix<7>(acc, fmac<AR_MADD>(v6, bc(v1, 1), acc, 7));
                    R = rng<6>(R);
                    v1 = mix<7>(v1, fmac<AR_MADD>(v7, bc(v12, 2), acc, 7));
                    v2 = mix<1>(v2, rngValue(R));
                    v3 = mix<2>(v3, fmac<AR_ADD>(vf00, _mm_set1_ps(q04f8), zero, 2));
                    v9 = mix<4>(v9, fmac<AR_SUB>(v9, bc(v9, 0), zero, 4));                // 0540
                    v3 = mix<1>(v3, vmin(v4, bc(vf00, 3)));
                    v4 = mix<3>(v4, fmac<AR_ADD>(vf00, v12, zero, 3));
                    v5 = mix<8>(v5, fmac<AR_SUB>(vf00, bc(v3, 1), zero, 8));
                    ctx.store(i3 + 6, v1, 15);
                    v1 = mix<1>(v1, fmac<AR_MUL>(v10, v12, zero, 1));
                    R = rng<6>(R);
                    v9 = mix<2>(v9, fmac<AR_MUL>(v3, bc(v9, 0), zero, 2));
                    v2 = mix<2>(v2, rngValue(R));
                    v12 = mix<7>(v12, fmac<AR_MUL>(v11, bc(v3, 0), zero, 7));
                    ctx.store(i3 + 13, v8, 15);
                    v9 = mix<1>(v9, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 1));
                    q0578 = vsqrt(lane(v4, 1));
                    v9 = mix<4>(v9, fmac<AR_MUL>(v9, bc(v3, 1), zero, 4));                // 0580
                    v2 = mix<3>(v2, fmac<AR_SUB>(v2, bc(vf00, 3), zero, 3));
                    v3 = mix<8>(v3, vmax(v9, v9));
                    acc = mix<7>(acc, fmac<AR_MUL>(v5, bc(v9, 0), zero, 7));
                    ctx.store(i3 + 11, v12, 15);
                    acc = mix<7>(acc, fmac<AR_MADD>(v6, bc(v9, 1), acc, 7));
                    v3 = mix<7>(v3, fmac<AR_MADD>(v7, bc(v9, 2), acc, 7));
                    R = rng<6>(R);
                    v1 = mix<1>(v1, fmac<AR_ADD>(v1, bc(v10, 1), zero, 1));
                    v12 = mix<1>(v12, rngValue(R));
                    v4 = mix<2>(v4, fmac<AR_ADD>(vf00, _mm_set1_ps(q0578), zero, 2));
                    v9 = mix<4>(v9, fmac<AR_SUB>(v10, bc(v4, 0), zero, 4));               // 05c0
                    v9 = mix<3>(v9, fmac<AR_ADD>(vf00, v2, zero, 3));
                    v1 = mix<1>(v1, vmin(v1, bc(vf00, 3)));
                    ctx.store(i3 + 9, v3, 15);
                    v5 = mix<8>(v5, fmac<AR_SUB>(vf00, bc(v4, 1), zero, 8));
                    v9 = mix<4>(v9, fmac<AR_MUL>(v9, bc(v4, 1), zero, 4));
                    R = rng<6>(R);
                    v3 = mix<8>(v3, vmax(v9, v9));
                    v12 = mix<2>(v12, rngValue(R));
                    v1 = mix<7>(v1, fmac<AR_MUL>(v11, bc(v1, 0), zero, 7));
                    q05f0 = vsqrt(lane(v9, 1));
                    v3 = mix<1>(v3, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 1));
                    i2 = vi16(i2 - 8);
                    v9 = mix<2>(v9, fmac<AR_MUL>(v4, bc(v4, 0), zero, 2));                // 0600
                    i1 = vi16(i1 - 8);
                    v4 = mix<1>(v4, fmac<AR_MUL>(v10, v2, zero, 1));
                    v12 = mix<8>(v12, v9);
                    v2 = mix<3>(v2, fmac<AR_SUB>(v12, bc(vf00, 3), zero, 3));
                    v1 = mix<8>(v1, v11);
                    acc = mix<7>(acc, fmac<AR_MUL>(v5, bc(v3, 0), zero, 7));
                    acc = mix<7>(acc, fmac<AR_MADD>(v6, bc(v9, 1), acc, 7));
                    v9 = mix<2>(v9, fmac<AR_ADD>(vf00, _mm_set1_ps(q05f0), zero, 2));
                    v3 = mix<7>(v3, fmac<AR_MADD>(v7, bc(v9, 2), acc, 7));
                    ctx.store(i3 + 14, v1, 15);
                    v9 = mix<4>(v9, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                    v1 = mix<8>(v1, v11);
                    v12 = mix<1>(v12, fmac<AR_ADD>(v4, bc(v10, 1), zero, 1));             // 0640
                    v5 = mix<8>(v5, fmac<AR_SUB>(vf00, bc(v9, 1), zero, 8));
                    v4 = mix<3>(v4, fmac<AR_ADD>(vf00, v2, zero, 3));
                    ctx.store(i3 + 12, v3, 15);
                    R = rng<6>(R);
                    v9 = mix<4>(v9, fmac<AR_SUB>(v9, bc(v9, 0), zero, 4));
                    v3 = mix<1>(v3, rngValue(R));
                    v1 = mix<1>(v1, vmin(v12, bc(vf00, 3)));
                    v12 = mix<1>(v12, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 1));
                    v12 = mix<2>(v12, fmac<AR_MUL>(v9, bc(v9, 0), zero, 2));
                    v9 = mix<4>(v9, fmac<AR_MUL>(v9, bc(v9, 1), zero, 4));
                    v1 = mix<7>(v1, fmac<AR_MUL>(v11, bc(v1, 0), zero, 7));               // 0680
                    acc = mix<7>(acc, fmac<AR_MUL>(v5, bc(v12, 0), zero, 7));
                    q0688 = vsqrt(lane(v4, 1));
                    R = rng<6>(R);
                    acc = mix<7>(acc, fmac<AR_MADD>(v6, bc(v12, 1), acc, 7));
                    v3 = mix<2>(v3, rngValue(R));
                    v12 = mix<7>(v12, fmac<AR_MADD>(v7, bc(v9, 2), acc, 7));
                    v14 = mix<8>(v14, vmax(v9, v9));
                    ctx.store(i3 + 17, v1, 15);
                    v9 = mix<1>(v9, fmac<AR_MUL>(v10, v2, zero, 1));
                    v9 = mix<4>(v9, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                    v1 = mix<3>(v1, fmac<AR_SUB>(v3, bc(vf00, 3), zero, 3));
                    ctx.store(i3 + 15, v12, 15);
                    v12 = mix<2>(v12, fmac<AR_ADD>(vf00, _mm_set1_ps(q0688), zero, 2));   // 06c0
                    v2 = mix<1>(v2, fmac<AR_ADD>(v9, bc(v10, 1), zero, 1));
                    R = rng<6>(R);
                    v9 = mix<4>(v9, fmac<AR_SUB>(v9, bc(v4, 0), zero, 4));
                    v12 = mix<1>(v12, rngValue(R));
                    v9 = mix<3>(v9, fmac<AR_ADD>(vf00, v1, zero, 3));
                    v5 = mix<8>(v5, fmac<AR_SUB>(vf00, bc(v12, 1), zero, 8));
                    v1 = mix<2>(v1, fmac<AR_MUL>(v12, bc(v4, 0), zero, 2));
                    v9 = mix<4>(v9, fmac<AR_MUL>(v9, bc(v12, 1), zero, 4));
                    v4 = mix<1>(v4, vmin(v2, bc(vf00, 3)));
                    R = rng<6>(R);                                                        // 0700
                    v3 = mix<1>(v3, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 1));
                    v12 = mix<2>(v12, rngValue(R));
                    v1 = mix<8>(v1, vmax(v9, v9));
                    q0708 = vsqrt(lane(v9, 1));
                    v2 = mix<1>(v2, fmac<AR_MUL>(v10, v1, zero, 1));
                    v4 = mix<8>(v4, v11);
                    v4 = mix<7>(v4, fmac<AR_MUL>(v11, bc(v4, 0), zero, 7));
                    acc = mix<7>(acc, fmac<AR_MUL>(v5, bc(v3, 0), zero, 7));
                    acc = mix<7>(acc, fmac<AR_MADD>(v6, bc(v1, 1), acc, 7));
                    v1 = mix<7>(v1, fmac<AR_MADD>(v7, bc(v9, 2), acc, 7));
                    ctx.store(i3 + 20, v4, 15);
                    v4 = mix<1>(v4, fmac<AR_ADD>(v2, bc(v10, 1), zero, 1));
                    v9 = mix<2>(v9, fmac<AR_ADD>(vf00, _mm_set1_ps(q0708), zero, 2));     // 0740
                    v9 = mix<4>(v9, fmac<AR_ADD>(vf00, bc(vf00, 3), zero, 4));
                    ctx.store(i3, v14, 15);
                    ctx.store(i3 + 18, v1, 15);
                    v1 = mix<1>(v1, vmin(v4, bc(vf00, 3)));
                    v5 = mix<8>(v5, fmac<AR_SUB>(vf00, bc(v9, 1), zero, 8));
                    ctx.store(i3 + 10, v8, 15);
                    v9 = mix<4>(v9, fmac<AR_SUB>(v9, bc(v9, 0), zero, 4));
                    v1 = mix<8>(v1, v11);
                    v1 = mix<7>(v1, fmac<AR_MUL>(v11, bc(v1, 0), zero, 7));
                    ctx.store(i3 + 16, v8, 15);
                    v4 = mix<1>(v4, fmac<AR_ADD>(vf00, bc(v5, 3), zero, 1));
                    ctx.store(i3 + 19, v8, 15);
                    v4 = mix<2>(v4, fmac<AR_MUL>(v9, bc(v9, 0), zero, 2));
                    ctx.store(i3 + 22, v8, 15);
                    v9 = mix<4>(v9, fmac<AR_MUL>(v9, bc(v9, 1), zero, 4));                // 0780
                    ctx.store(i3 + 7, v8, 15);
                    ctx.store(i3 + 23, v1, 15);
                    v1 = mix<8>(v1, vmax(v9, v9));
                    acc = mix<7>(acc, fmac<AR_MUL>(v5, bc(v4, 0), zero, 7));
                    ctx.store(i3 + 4, v8, 15);
                    acc = mix<7>(acc, fmac<AR_MADD>(v6, bc(v4, 1), acc, 7));
                    ctx.store(i3 + 1, v8, 15);
                    v1 = mix<7>(v1, fmac<AR_MADD>(v7, bc(v9, 2), acc, 7));
                    i3 = vi16(i3 + 24);
                    v12 = mix<3>(v12, fmac<AR_SUB>(v12, bc(vf00, 3), zero, 3));
                    ctx.store(i3 - 3, v1, 15);
                    g.q = q0708;
                    ctx.cycles += 156u;
                    if (i2 == 0)
                    break;
                }
                i2 = 16;
                i1 = vi16(i2 - i1);                                                   // 07c0
                R = rng<2>(R);
                if (i1 != 0)
                {
                    i3 = 254;
                    ctx.isw(994, i1, 2);
                    g.i = I;
                    random = R;
                    g.r[1] = v1;
                    g.r[2] = v2;
                    g.r[3] = v3;
                    g.r[4] = v4;
                    g.r[5] = v5;
                    g.r[6] = v6;
                    g.r[7] = v7;
                    g.r[8] = v8;
                    g.r[9] = v9;
                    g.r[10] = v10;
                    g.r[11] = v11;
                    g.r[12] = v12;
                    g.r[13] = v13;
                    g.r[14] = v14;
                    g.acc = acc;
                    g.vi[1] = i1;
                    g.vi[2] = i2;
                    g.vi[3] = i3;
                    g.vi[4] = i4;
                    g.vi[5] = i5;
                    if (!grassDraw(ctx, g, random))
                        return false;
                    I = g.i;
                    R = random;
                    v1 = g.r[1];
                    v2 = g.r[2];
                    v3 = g.r[3];
                    v4 = g.r[4];
                    v5 = g.r[5];
                    v6 = g.r[6];
                    v7 = g.r[7];
                    v8 = g.r[8];
                    v9 = g.r[9];
                    v10 = g.r[10];
                    v11 = g.r[11];
                    v12 = g.r[12];
                    v13 = g.r[13];
                    v14 = g.r[14];
                    acc = g.acc;
                    i1 = g.vi[1];
                    i2 = g.vi[2];
                    i3 = g.vi[3];
                    i4 = g.vi[4];
                    i5 = g.vi[5];
                    q0398 = 0.0f, q0410 = 0.0f, q0480 = 0.0f, q04f8 = 0.0f, q0578 = 0.0f, q05f0 = 0.0f, q0688 = 0.0f, q0708 = 0.0f;
                }
                i1 = ctx.ilw(994, 0);
                i1 = vi16(i1 - 1);
                ctx.isw(994, i1, 1);                                                  // 0800
                ctx.cycles += 70u;
            } while (i1 != 0);
            i2 = ctx.ilw(993, 0);
            i1 = ctx.ilw(993, 1);
            i3 = i2;
            i2 = i1;
            i1 = i3;
            ctx.isw(993, i2, 1);                                                  // 0840
            ctx.isw(993, i1, 2);
            g.i = I;
            random = R;
            g.r[1] = v1;
            g.r[2] = v2;
            g.r[3] = v3;
            g.r[4] = v4;
            g.r[5] = v5;
            g.r[6] = v6;
            g.r[7] = v7;
            g.r[8] = v8;
            g.r[9] = v9;
            g.r[10] = v10;
            g.r[11] = v11;
            g.r[12] = v12;
            g.r[13] = v13;
            g.r[14] = v14;
            g.acc = acc;
            g.vi[1] = i1;
            g.vi[2] = i2;
            g.vi[3] = i3;
            g.vi[4] = i4;
            g.vi[5] = i5;
            return true;
        }

        bool grassInit(Ctx &ctx, Regs &g, uint32_t &random)
        {
            VU1State &s = ctx.s;
            (void)s;
            const V vf00 = g.r[0], zero = _mm_setzero_ps();
            float I = g.i;
            uint32_t R = random;
            V v1 = g.r[1];
            V v2 = g.r[2];
            V v3 = g.r[3];
            V v4 = g.r[4];
            V v5 = g.r[5];
            V v6 = g.r[6];
            V v7 = g.r[7];
            V v8 = g.r[8];
            V v24 = g.r[24];
            V v26 = g.r[26];
            V v29 = g.r[29];
            V v30 = g.r[30];
            V v31 = g.r[31];
            int32_t i1 = g.vi[1];
            int32_t i2 = g.vi[2];
            int32_t i3 = g.vi[3];
            v1 = mix<4>(v1, fmac<AR_SUB>(v1, v1, zero, 4));                       // 0000
            v4 = mix<4>(v4, _mm_shuffle_ps(vf00, vf00, _MM_SHUFFLE(0, 3, 2, 1)));
            v2 = mix<4>(v2, fmac<AR_SUB>(v2, v2, zero, 4));
            v3 = mix<4>(v3, fmac<AR_SUB>(v3, v3, zero, 4));
            I = floatBits(0x3f000000u);
            v8 = mix<8>(v8, fmac<AR_MUL>(vf00, _mm_set1_ps(I), zero, 8));
            v1 = mix<11>(v1, ctx.load(1008));
            v2 = mix<11>(v2, ctx.load(1009));
            v3 = mix<11>(v3, ctx.load(1010));
            v4 = mix<11>(v4, ctx.load(1011));
            v5 = mix<8>(v5, fmac<AR_MUL>(v8, v1, zero, 8));
            v30 = mix<7>(v30, ctx.load(1016));
            v6 = mix<8>(v6, fmac<AR_MUL>(v8, v2, zero, 8));                       // 0040
            v31 = mix<3>(v31, ctx.load(1017));
            v7 = mix<8>(v7, fmac<AR_MUL>(v8, v3, zero, 8));
            v8 = mix<8>(v8, fmac<AR_MUL>(v8, v4, zero, 8));
            v29 = mix<7>(v29, ctx.load(1015));
            v1 = mix<3>(v1, fmac<AR_SUB>(v1, bc(v5, 3), zero, 3));
            v2 = mix<3>(v2, fmac<AR_SUB>(v2, bc(v6, 3), zero, 3));
            v3 = mix<3>(v3, fmac<AR_SUB>(v3, bc(v7, 3), zero, 3));
            v26 = ctx.load(1021);
            v4 = mix<3>(v4, fmac<AR_SUB>(v4, bc(v8, 3), zero, 3));
            v24 = mix<6>(v24, ctx.load(1022));
            v30 = mix<3>(v30, fmac<AR_ADD>(v30, v31, zero, 3));
            v26 = mix<1>(v26, _mm_shuffle_ps(v26, v26, _MM_SHUFFLE(0, 3, 2, 1)));
            v1 = mix<3>(v1, fmac<AR_MUL>(v1, v29, zero, 3));                      // 0080
            v24 = mix<1>(v24, _mm_shuffle_ps(v26, v26, _MM_SHUFFLE(0, 3, 2, 1)));
            v2 = mix<3>(v2, fmac<AR_MUL>(v2, v29, zero, 3));
            v3 = mix<3>(v3, fmac<AR_MUL>(v3, v29, zero, 3));
            v4 = mix<7>(v4, fmac<AR_MUL>(v4, v29, zero, 7));
            ctx.store(1021, v26, 15);
            ctx.store(1022, v24, 15);
            ctx.store(1017, v30, 15);
            i3 = static_cast<int32_t>(s.top & 0x3FFu);
            i2 = 144;                                                             // 00c0
            i1 = 433;
            ctx.store(1011, v4, 15);
            v4 = mix<12>(v4, ctx.load(1014));
            v4 = mix<1>(v4, vmax(vf00, vf00));
            I = floatBits(0x437f0000u);
            v4 = mix<2>(v4, fmac<AR_ADD>(vf00, _mm_set1_ps(I), zero, 2));
            ctx.store(1008, v1, 15);
            ctx.store(1009, v2, 15);
            ctx.store(1010, v3, 15);
            ctx.isw(993, i3, 1);                                                  // 0100
            v4 = _mm_shuffle_ps(v4, v4, _MM_SHUFFLE(0, 3, 2, 1));
            i3 = 72;
            ctx.isw(993, i1, 8);
            i1 = ctx.ilw(735, 3);
            v4 = _mm_shuffle_ps(v4, v4, _MM_SHUFFLE(0, 3, 2, 1));
            ctx.isw(993, i3, 2);
            ctx.isw(993, i2, 4);
            ctx.store(992, v4, 15);
            if (i1 != 0)
            {
                i1 = 44;
                ctx.isw(735, 0, 8);
                g.i = I;
                random = R;
                g.r[1] = v1;
                g.r[2] = v2;
                g.r[3] = v3;
                g.r[4] = v4;
                g.r[5] = v5;
                g.r[6] = v6;
                g.r[7] = v7;
                g.r[8] = v8;
                g.r[24] = v24;
                g.r[26] = v26;
                g.r[29] = v29;
                g.r[30] = v30;
                g.r[31] = v31;
                g.vi[1] = i1;
                g.vi[2] = i2;
                g.vi[3] = i3;
                grassTemplates(ctx, g, random);
                I = g.i;
                R = random;
                v1 = g.r[1];
                v2 = g.r[2];
                v3 = g.r[3];
                v4 = g.r[4];
                v5 = g.r[5];
                v6 = g.r[6];
                v7 = g.r[7];
                v8 = g.r[8];
                v24 = g.r[24];
                v26 = g.r[26];
                v29 = g.r[29];
                v30 = g.r[30];
                v31 = g.r[31];
                i1 = g.vi[1];
                i2 = g.vi[2];
                i3 = g.vi[3];
            }
            ctx.cycles += 49u;
            g.i = I;
            random = R;
            g.r[1] = v1;
            g.r[2] = v2;
            g.r[3] = v3;
            g.r[4] = v4;
            g.r[5] = v5;
            g.r[6] = v6;
            g.r[7] = v7;
            g.r[8] = v8;
            g.r[24] = v24;
            g.r[26] = v26;
            g.r[29] = v29;
            g.r[30] = v30;
            g.r[31] = v31;
            g.vi[1] = i1;
            g.vi[2] = i2;
            g.vi[3] = i3;
            return true;
        }
    }

    Result runGrass(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)mscal;
        static const bool off = std::getenv("PS2X_HLE_GRASS_OFF") != nullptr;
        if (off || (entryPc != 0u && entryPc != 0x858u))
            return Result::Decline;
        VU1State &s = ctx.s;
        thread_local Regs g;
        for (uint32_t i = 0; i < 32u; ++i)
            g.r[i] = ld(s.vf[i]);
        g.r[0] = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
        g.acc = ld(s.acc);
        g.q = s.q;
        g.i = s.i;
        for (uint32_t i = 0; i < 16u; ++i)
            g.vi[i] = s.vi[i];
        uint32_t random = s.r & 0x7FFFFFu;
        if ((entryPc == 0u && !grassInit(ctx, g, random)) || !grassPoints(ctx, g, random))
            return Result::Rollback;
        for (uint32_t i = 1; i < 32u; ++i)
            st(s.vf[i], g.r[i]);
        st(s.acc, g.acc);
        s.q = g.q;
        s.i = g.i;
        s.r = 0x3F800000u | random;
        for (uint32_t i = 1; i < 16u; ++i)
            s.vi[i] = vi16(g.vi[i]);
        s.pc = 0x858u;
        return Result::Done;
    }
}
}
