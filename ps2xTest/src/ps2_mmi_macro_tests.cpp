#include "MiniTest.h"
#include "ps2_runtime_macros.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

// Lane order of the PS2_* MMI macros in ps2_runtime_macros.h, against expected values written out
// by hand from the EE Core Instruction Set Manual. Macros take (rs, rt) like the generated code.
namespace
{
    __m128i fromH(const uint16_t (&h)[8])
    {
        __m128i v;
        std::memcpy(&v, h, sizeof(v));
        return v;
    }
    __m128i fromW(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
    {
        const uint32_t w[4] = {w0, w1, w2, w3};
        __m128i v;
        std::memcpy(&v, w, sizeof(v));
        return v;
    }
    __m128i fromD(uint64_t d0, uint64_t d1)
    {
        const uint64_t d[2] = {d0, d1};
        __m128i v;
        std::memcpy(&v, d, sizeof(v));
        return v;
    }
    std::string hex(__m128i v)
    {
        uint32_t w[4];
        std::memcpy(w, &v, sizeof(w));
        char buf[64];
        std::snprintf(buf, sizeof(buf), "{%08X %08X %08X %08X}", w[0], w[1], w[2], w[3]);
        return buf;
    }
    void same(TestCase &t, __m128i got, __m128i want, const char *what)
    {
        t.IsTrue(std::memcmp(&got, &want, sizeof(got)) == 0,
                 std::string(what) + ": got " + hex(got) + " want " + hex(want) + " (w0 first)");
    }

    // rt.h[i] = 0x1000 + i, rs.h[i] = 0x2000 + i: every output halfword names its source lane.
    const uint16_t kRtH[8] = {0x1000, 0x1001, 0x1002, 0x1003, 0x1004, 0x1005, 0x1006, 0x1007};
    const uint16_t kRsH[8] = {0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006, 0x2007};
    // Word i of rt / rs built from those halfwords.
    constexpr uint32_t rtW(int i) { return (static_cast<uint32_t>(0x1000 + 2 * i + 1) << 16) | static_cast<uint32_t>(0x1000 + 2 * i); }
    constexpr uint32_t rsW(int i) { return (static_cast<uint32_t>(0x2000 + 2 * i + 1) << 16) | static_cast<uint32_t>(0x2000 + 2 * i); }
    const __m128i rt = fromH(kRtH);
    const __m128i rs = fromH(kRsH);
}

void register_ps2_mmi_macro_tests()
{
    MiniTest::Case("PS2MmiMacros", [](TestCase &tc)
    {
        // Tests run after this lambda returns, so the inputs live at namespace scope (rt, rs).
        tc.Run("PEXEW swaps w0 and w2", [&](TestCase &t)
        {
            same(t, PS2_PEXEW(rt), fromW(rtW(2), rtW(1), rtW(0), rtW(3)), "PEXEW");
        });

        tc.Run("PROT3W rotates the low three words", [&](TestCase &t)
        {
            same(t, PS2_PROT3W(rt), fromW(rtW(1), rtW(2), rtW(0), rtW(3)), "PROT3W");
        });

        tc.Run("PEXEH swaps h0 and h2 in each doubleword", [&](TestCase &t)
        {
            const uint16_t want[8] = {0x1002, 0x1001, 0x1000, 0x1003, 0x1006, 0x1005, 0x1004, 0x1007};
            same(t, PS2_PEXEH(rt), fromH(want), "PEXEH");
        });

        tc.Run("PINTH interleaves rt low half with rs high half", [&](TestCase &t)
        {
            const uint16_t want[8] = {0x1000, 0x2004, 0x1001, 0x2005, 0x1002, 0x2006, 0x1003, 0x2007};
            same(t, PS2_PINTH(rs, rt), fromH(want), "PINTH");
        });

        tc.Run("PINTEH interleaves the even halfwords of rt and rs", [&](TestCase &t)
        {
            const uint16_t want[8] = {0x1000, 0x2000, 0x1002, 0x2002, 0x1004, 0x2004, 0x1006, 0x2006};
            same(t, PS2_PINTEH(rs, rt), fromH(want), "PINTEH");
        });

        tc.Run("PEXTLW/PEXTUW/PEXTLH/PEXTUH interleave with rt in the even lanes", [&](TestCase &t)
        {
            same(t, PS2_PEXTLW(rs, rt), fromW(rtW(0), rsW(0), rtW(1), rsW(1)), "PEXTLW");
            same(t, PS2_PEXTUW(rs, rt), fromW(rtW(2), rsW(2), rtW(3), rsW(3)), "PEXTUW");
            const uint16_t lh[8] = {0x1000, 0x2000, 0x1001, 0x2001, 0x1002, 0x2002, 0x1003, 0x2003};
            const uint16_t uh[8] = {0x1004, 0x2004, 0x1005, 0x2005, 0x1006, 0x2006, 0x1007, 0x2007};
            same(t, PS2_PEXTLH(rs, rt), fromH(lh), "PEXTLH");
            same(t, PS2_PEXTUH(rs, rt), fromH(uh), "PEXTUH");
        });

        tc.Run("PEXTLB/PEXTUB interleave bytes with rt in the even lanes", [&](TestCase &t)
        {
            uint8_t b_rt[16], b_rs[16], lb[16], ub[16];
            for (int i = 0; i < 16; ++i)
            {
                b_rt[i] = static_cast<uint8_t>(0x10 + i);
                b_rs[i] = static_cast<uint8_t>(0x80 + i);
            }
            for (int i = 0; i < 8; ++i)
            {
                lb[2 * i] = b_rt[i];
                lb[2 * i + 1] = b_rs[i];
                ub[2 * i] = b_rt[8 + i];
                ub[2 * i + 1] = b_rs[8 + i];
            }
            __m128i vrt, vrs, wl, wu;
            std::memcpy(&vrt, b_rt, 16);
            std::memcpy(&vrs, b_rs, 16);
            std::memcpy(&wl, lb, 16);
            std::memcpy(&wu, ub, 16);
            same(t, PS2_PEXTLB(vrs, vrt), wl, "PEXTLB");
            same(t, PS2_PEXTUB(vrs, vrt), wu, "PEXTUB");
        });

        tc.Run("PPACW/PPACH/PPACB pack rt into the low doubleword and rs into the high", [&](TestCase &t)
        {
            same(t, PS2_PPACW(rs, rt), fromW(rtW(0), rtW(2), rsW(0), rsW(2)), "PPACW");
            const uint16_t h[8] = {0x1000, 0x1002, 0x1004, 0x1006, 0x2000, 0x2002, 0x2004, 0x2006};
            same(t, PS2_PPACH(rs, rt), fromH(h), "PPACH");
            // Low byte of each halfword: 0x00,0x02,..,0x0E for rt (0x10xx) and rs (0x20xx).
            uint8_t b[16];
            for (int i = 0; i < 8; ++i)
            {
                b[i] = static_cast<uint8_t>(i);
                b[8 + i] = static_cast<uint8_t>(i);
            }
            // PPACB takes even bytes: bytes 0,2,..14 of rt are the low bytes of h0..h7 = 0x00..0x07.
            __m128i wb;
            std::memcpy(&wb, b, 16);
            same(t, PS2_PPACB(rs, rt), wb, "PPACB");
        });

        tc.Run("PCPYLD puts rt.d0 low and rs.d0 high", [&](TestCase &t)
        {
            const __m128i a = fromD(0x1111111122222222ull, 0x3333333344444444ull);
            const __m128i b = fromD(0x5555555566666666ull, 0x7777777788888888ull);
            same(t, PS2_PCPYLD(a, b), fromD(0x5555555566666666ull, 0x1111111122222222ull), "PCPYLD");
        });

        tc.Run("PSLLVW/PSRLVW/PSRAVW shift rt.w0/w2 by rs and sign-extend to doublewords", [&](TestCase &t)
        {
            // rs.w0 = 36 (uses 36 & 31 = 4), rs.w2 = 31; rs.w1/w3 and rt.w1/w3 are ignored.
            const __m128i sa = fromW(36u, 1u, 31u, 1u);
            const __m128i v = fromW(0x80000001u, 0xDEADBEEFu, 0x00000003u, 0xCAFEBABEu);
            same(t, PS2_PSLLVW(sa, v), fromD(0x0000000000000010ull, 0xFFFFFFFF80000000ull), "PSLLVW");
            same(t, PS2_PSRLVW(sa, v), fromD(0x0000000008000000ull, 0x0000000000000000ull), "PSRLVW");
            same(t, PS2_PSRAVW(sa, v), fromD(0xFFFFFFFFF8000000ull, 0x0000000000000000ull), "PSRAVW");
            const __m128i sa0 = fromW(0u, 0u, 0u, 0u);
            const __m128i neg = fromW(0x80000000u, 0u, 0x7FFFFFFFu, 0u);
            same(t, PS2_PSRLVW(sa0, neg), fromD(0xFFFFFFFF80000000ull, 0x000000007FFFFFFFull), "PSRLVW by 0 sign-extends");
        });

        tc.Run("PABSW/PABSH saturate the most negative value", [&](TestCase &t)
        {
            same(t, PS2_PABSW(fromW(0x80000000u, 0xFFFFFFFBu, 7u, 0u)), fromW(0x7FFFFFFFu, 5u, 7u, 0u), "PABSW");
            const uint16_t in[8] = {0x8000, 0xFFFF, 3, 0, 0x8001, 0x7FFF, 0xFFFE, 1};
            const uint16_t want[8] = {0x7FFF, 1, 3, 0, 0x7FFF, 0x7FFF, 2, 1};
            same(t, PS2_PABSH(fromH(in)), fromH(want), "PABSH");
        });
    });
}
