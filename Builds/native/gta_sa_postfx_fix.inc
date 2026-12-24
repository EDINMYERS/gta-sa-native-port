// Hand-written (not generated): CPostEffects::ColourFilter (0x51A670) probe / override for OI-32 (purple frame).
// Agent eecolor, 2026-12-02. Report: Analysis\agent-reports\eecolor_2026-12-02.md
//
// Finding: the recompiled colour path of CPostEffects::Render (0x514210 -> jal 0x51A670 at 0x515C68) is
// instruction-for-instruction correct; run on the PS2 timecyc inputs it gives colour1 = colour2 = 0x7F404040,
// the same as the real PS2 GS stream (taxi.gs). Its only R5900 mismatch is cvt.w.s rounding (fixed in
// ps2_runtime_macros.h on gta-sa-eecolor; one LSB at most here). So if the port is still purple, the colours
// reaching ColourFilter come from wrong *inputs* (CTimeCycle::m_CurrentColours postfx at 0x7073B8..0x7073D4,
// flags gp+0x1624/0x162C) or the purple comes from elsewhere. This glue tells which, without a rebuild.
//
// Off unless one of these is set:
//   PS2X_GTA_POSTFX_LOG=1                 log colour1/colour2 and the timecyc postfx floats whenever they change
//   PS2X_GTA_POSTFX_FORCE=7F404040[,7F404040]
//                                         replace colour1 (and colour2; default = colour1) passed to ColourFilter
//                                         (hex AABBGGRR, as in $a0/$a1). If the purple goes away with
//                                         7F404040 the inputs are wrong; if it stays, the cause is not the filter colours.
//   PS2X_GTA_POSTFX_OFF=1                 skip ColourFilter entirely (scene without the filter)
//
// Time cycle: CTimeCycle::CalcColoursForPoint (0x278290) mixes the colours of two hours and two weathers and cuts every
// result to a whole number. The PS2's FPU rounds toward zero, always. With a PC's rounding to nearest the mix of two equal
// values lies now a hair above, now a hair below the whole number: sky, fog and light jumped by one step about ten times as
// often as on the PS2, a flickering night sky. The call runs with the PS2's rounding.
//   PS2X_GTA_TIMECYC_ROUND=0              as before (to nearest)

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <iostream>

namespace gta_sa_postfx_fix
{
namespace detail
{
    constexpr uint32_t kColourFilter = 0x51A670u;
    constexpr uint32_t kPostFxFloats = 0x7073B8u; // postfx1 R,G,B,A, postfx2 R,G,B,A (floats)

    inline uint32_t reg32(const R5900Context *ctx, int r)
    {
        uint32_t v;
        std::memcpy(&v, &ctx->r[r], sizeof(v));
        return v;
    }
    inline void setReg32(R5900Context *ctx, int r, uint32_t v)
    {
        const int64_t s = static_cast<int32_t>(v); // lw: sign-extended to 64 bits
        std::memcpy(&ctx->r[r], &s, sizeof(s));
    }

    struct Config
    {
        bool log = false, off = false, force = false;
        uint32_t c1 = 0, c2 = 0;
    };
    inline Config g_cfg;
    inline PS2Runtime::RecompiledFunction s_orig = nullptr;
    inline uint32_t s_last1 = 0xFFFFFFFFu, s_last2 = 0xFFFFFFFFu;

    inline Config readConfig()
    {
        Config c;
        const char *v = std::getenv("PS2X_GTA_POSTFX_LOG");
        c.log = v && *v && *v != '0';
        v = std::getenv("PS2X_GTA_POSTFX_OFF");
        c.off = v && *v && *v != '0';
        v = std::getenv("PS2X_GTA_POSTFX_FORCE");
        if (v && *v)
        {
            char *end = nullptr;
            c.c1 = static_cast<uint32_t>(std::strtoul(v, &end, 16));
            c.c2 = (end && *end == ',') ? static_cast<uint32_t>(std::strtoul(end + 1, nullptr, 16)) : c.c1;
            c.force = true;
        }
        return c;
    }

    inline void colourFilterWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t c1 = reg32(ctx, 4), c2 = reg32(ctx, 5);
        if (g_cfg.log && (c1 != s_last1 || c2 != s_last2))
        {
            float pf[8];
            std::memcpy(pf, rdram + kPostFxFloats, sizeof(pf));
            std::fprintf(stderr,
                         "[gta_sa:postfx] ColourFilter colour1=%08X colour2=%08X timecyc postfx1=(%.2f %.2f %.2f %.2f) "
                         "postfx2=(%.2f %.2f %.2f %.2f) flags=%u/%u\n",
                         c1, c2, pf[0], pf[1], pf[2], pf[3], pf[4], pf[5], pf[6], pf[7], rdram[0x66B870u + 0x1624u],
                         rdram[0x66B870u + 0x162Cu]);
            s_last1 = c1;
            s_last2 = c2;
        }
        if (g_cfg.off)
        {
            ctx->pc = reg32(ctx, 31); // return to the caller (0x515C70) without drawing
            return;
        }
        if (g_cfg.force)
        {
            setReg32(ctx, 4, g_cfg.c1);
            setReg32(ctx, 5, g_cfg.c2);
        }
        s_orig(rdram, ctx, rt);
    }

    constexpr uint32_t kCalcColours = 0x278290u; // CTimeCycle::CalcColoursForPoint(point, colour set)
    inline PS2Runtime::RecompiledFunction s_calcColours = nullptr;
    inline void calcColoursWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const ps2x_checkpoint::Hold hold; // no other guest thread runs with this rounding
        const unsigned int csr = _mm_getcsr();
        _mm_setcsr((csr & ~static_cast<unsigned int>(_MM_ROUND_MASK)) | _MM_ROUND_TOWARD_ZERO);
        s_calcColours(rdram, ctx, rt);
        _mm_setcsr(csr);
    }
} // namespace detail

inline void apply(PS2Runtime &runtime)
{
    using namespace detail;
    if (const char *v = std::getenv("PS2X_GTA_TIMECYC_ROUND"); v == nullptr || *v != '0')
    {
        s_calcColours = runtime.lookupFunction(kCalcColours);
        if (s_calcColours == nullptr || !runtime.replaceFunction(kCalcColours, &calcColoursWrap))
            std::cerr << "[gta_sa:postfx] FAILED to hook CalcColoursForPoint 0x278290" << std::endl;
    }
    g_cfg = readConfig();
    if (!g_cfg.log && !g_cfg.off && !g_cfg.force)
        return;
    s_orig = runtime.lookupFunction(kColourFilter);
    const bool ok = s_orig != nullptr && runtime.replaceFunction(kColourFilter, &colourFilterWrap);
    std::cerr << "[gta_sa:postfx] " << (ok ? "hooked" : "FAILED to hook") << " CPostEffects::ColourFilter 0x51A670"
              << " log=" << g_cfg.log << " off=" << g_cfg.off << " force=" << g_cfg.force << std::endl;
}
} // namespace gta_sa_postfx_fix
