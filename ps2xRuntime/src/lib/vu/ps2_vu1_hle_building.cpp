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

#include "ps2_vu1_hle_impl.h"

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
            void set(uint32_t d, V v, uint32_t m) { g.r[d] = blend(g.r[d], v, m); }
            void setAcc(V v, uint32_t m) { g.acc = blend(g.acc, v, m); }
            V ldq(int32_t q) { return ctx.load(q); }
            V ADD(V a, V b, uint32_t m) { return fmac<AR_ADD>(a, b, Z, m); }
            V SUB(V a, V b, uint32_t m) { return fmac<AR_SUB>(a, b, Z, m); }
            V MUL(V a, V b, uint32_t m) { return fmac<AR_MUL>(a, b, Z, m); }
            V MADD(V a, V b, V acc, uint32_t m) { return fmac<AR_MADD>(a, b, acc, m); }
            V MSUB(V a, V b, V acc, uint32_t m) { return fmac<AR_MSUB>(a, b, acc, m); }
            int32_t &vi(uint32_t n) { return g.vi[n]; }
        };

        // 0x0000 - 0x0138 (MSCAL init). Returns vi15 (also stored to 1023.y).
        void runInit(Run &x)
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
            x.vi(12) = 0x1E6;
            x.vi(14) = 0x1E6;
            int32_t vi15;
            if (vi03 != 0)
            {
                const int32_t vi05 = vi02 & 4;
                const int32_t vi06 = vi02 & 8;
                x.vi(5) = vi05;
                x.vi(6) = vi06;
                x.vi(13) = 0x289;
                if (vi05 != 0)
                    vi15 = vi06 == 0 ? 0x487 : 0x369;
                else
                    vi15 = vi06 == 0 ? 0x32E : 0x1FD;
            }
            else
            {
                const int32_t vi04 = vi02 & 1;
                x.vi(4) = vi04;
                x.vi(13) = 0x2DA;
                vi15 = vi04 == 0 ? 0x128 : 0x16C;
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
            ctx.cycles += 60u + 8u * verts;
        }

        // 0x0770 - 0x0910: strip cull (pair by pair). Returns vi02 (non-zero: all culled).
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
            x.set(7, x.ldq(vi01 + 3), 0x7u);
            x.set(3, x.ADD(vf00, bc(R(29), 3), 0x4u), 0x4u);
            x.set(4, R(30), 0x3u);
            x.set(4, x.ADD(vf00, bc(R(30), 3), 0x4u), 0x4u);
            const V c0 = R(1), c1 = R(3), c2 = R(4), c3 = R(5);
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
            int32_t vi04 = vi16(vi01 + 6);
            x.set(7, xf(R(7)), 0x7u);
            x.set(8, x.ldq(vi04), 0x7u);
            x.set(8, xf(R(8)), 0x7u);
            x.set(9, x.ldq(vi01), 0x7u);
            x.set(10, xf(R(9)), 0x7u);
            acc = blend(acc, fmac<AR_OPMULA>(R(8), R(7), x.Z, 0x7u), 0x7u);
            x.set(9, x.ldq(vi04 + 3), 0x7u);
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
            int32_t vi02 = vi01c;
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
                x.set(12, x.ldq(vi04 + 6), 0x7u);
                x.set(8, fmac<AR_OPMSUB>(R(11), R(10), acc, 0x7u), 0x7u);
                vi07 = vi16(vi04 + 3);
                vi06 = mac & vi03;
                x.set(7, x.MUL(R(8), R(7), 0x7u), 0x7u);
                x.set(12, xf(R(12)), 0x7u);
                vi06 = vi16(vi06 + 0x7FE0) & vi01c;
                vi05 |= vi06;
                ctx.isw(vi04, vi05, 0x8u);
                vi02 &= vi06;
                mac = dot(R(7));
                vi06 = ctx.ilw(vi04 + 3, 3);
                ++tris;
                if (vi07 == vi10)
                    break;
                // 0x8b8
                x.set(7, vmax(R(11), R(11)), 0x7u);
                x.set(8, R(12), 0x7u);
                acc = blend(acc, fmac<AR_OPMULA>(R(8), R(7), x.Z, 0x7u), 0x7u);
                x.set(9, x.ldq(vi07 + 6), 0x7u);
                x.set(11, fmac<AR_OPMSUB>(R(7), R(8), acc, 0x7u), 0x7u);
                vi04 = vi16(vi07 + 3);
                vi05 = mac & vi03;
                x.set(10, x.MUL(R(11), R(10), 0x7u), 0x7u);
                x.set(9, xf(R(9)), 0x7u);
                vi05 = vi16(vi05 + 0x7FE0) & vi01c;
                vi06 |= vi05;
                ctx.isw(vi07, vi06, 0x8u);
                vi02 &= vi05;
                mac = dot(R(10));
                vi05 = ctx.ilw(vi07 + 3, 3);
                ++tris;
                if (vi04 == vi10)
                    break;
            }
            x.vi(1) = vi01c;
            x.vi(2) = vi02;
            x.vi(3) = vi03;
            x.vi(4) = vi04;
            x.vi(5) = vi05;
            x.vi(6) = vi06;
            x.vi(7) = vi07;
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
            int32_t vi04 = vi16(vi14 + 1);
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
            ctx.cycles += 40u + 12u * verts;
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
        runDecompress(x);
        // 0x4b0: vi03 = 1023.w, vi02 = 1023.x, vi04 = 4 & vi02; xtop vi11
        g.vi[3] = cull;
        g.vi[2] = flags;
        g.vi[4] = 4 & flags;
        g.vi[11] = static_cast<int32_t>(s.top & 0x3FFu);
        if (cull != 0)
        {
            // All culled (vi02 != 0): 0x928 sets vi15 = 0x4bb and 0x930 jr vi15 follows it at once, so the jump reads
            // the old vi15 (the branch-after-integer-write rule the engine models) and the batch is drawn anyway.
            if (runStripCull(x) != 0)
                g.vi[15] = 0x4BB;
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
        if (!project)
        {
            // Other paths (clipper 0xfe8 and the rest): the engine runs them from the jr target.
            writeBack();
            s.pc = static_cast<uint32_t>(path) * 8u;
            return Result::Continue;
        }
        const bool kicked = runProject(x);
        writeBack();
        s.pc = 0x25E8u;
        return kicked ? Result::Done : Result::Rollback;
    }
}
}
