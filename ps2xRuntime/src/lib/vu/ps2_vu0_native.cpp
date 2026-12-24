#include "ps2_vu0_native.h"

#include "ps2_vu1_capture.h"
#include "ps2_vu1_hle_impl.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2vu
{
namespace
{
    using namespace hle;
    using V = __m128;

    // The host mode of RunMode without fesetround: it costs as much as a third of a program.
    class FloatMode
    {
    public:
#if !defined(USE_SSE2NEON)
        FloatMode() : m_csr(_mm_getcsr()) { _mm_setcsr(m_csr | kCsrFtzDaz | 0x6000u); }
        ~FloatMode() { _mm_setcsr(m_csr); }

    private:
        uint32_t m_csr;
#else
    private:
        RunMode m_mode;
#endif
    };

    template <uint32_t M>
    VU_INLINE V pick(V a, V b)
    {
        const V m = _mm_castsi128_ps(_mm_setr_epi32(M & 1u ? -1 : 0, M & 2u ? -1 : 0, M & 4u ? -1 : 0, M & 8u ? -1 : 0));
        return _mm_or_ps(_mm_and_ps(m, b), _mm_andnot_ps(m, a));
    }

    VU_INLINE V vabs(V v) { return _mm_and_ps(normPs(v), _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))); }

    VU_INLINE float floatBits(uint32_t bits)
    {
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }

    // CLIPw.xyz: the six bits of one instruction (+x -x +y -y +z -z).
    VU_INLINE uint32_t clipBits(V v, V t)
    {
        static constexpr uint8_t kSpread[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
        const uint32_t w = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(_mm_shuffle_ps(t, t, 0xFF))));
        const __m128i limit = _mm_set1_epi32((w & 0x7F800000u) != 0u ? static_cast<int32_t>(w & 0x7FFFFFFFu) : 0x007FFFFF);
        const __m128i bits = _mm_castps_si128(v);
        const __m128i negated = _mm_xor_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        const int above = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(bits, limit))) & 7;
        const int below = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(negated, limit))) & 7;
        return kSpread[above] | (static_cast<uint32_t>(kSpread[below]) << 1);
    }

    VU_INLINE float vuSqrt(float raw, uint32_t &di)
    {
        const float v = normalizeOperand(raw);
        di = v < 0.0f ? 0x10u : 0u;
        return std::sqrt(std::fabs(v));
    }

    VU_INLINE float vuRsqrt(float numRaw, float radRaw, uint32_t &di)
    {
        const float num = normalizeOperand(numRaw);
        const float rad = normalizeOperand(radRaw);
        const float den = std::sqrt(std::fabs(rad));
        di = rad < 0.0f ? 0x10u : 0u;
        if (den != 0.0f)
            return normalizeResult(num / den);
        di = num == 0.0f ? 0x10u : 0x20u;
        return normalizeResult(std::signbit(num) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max());
    }

#if defined(PS2X_VU0_PROGRAMS)
#include "ps2_vu0_native_programs.inc"

    // The image the programs were taken from (GTA SA, SLUS_209.46), by the hash of all 4 KB.
    constexpr uint64_t kCollisionImage = 0x9073e08442b0e318ull;
    constexpr uint32_t kImageBytes = 4096u;

    // Whether `code` is that image. The code can be loaded anew at any time, so it is compared with a copy before each run.
    bool isCollisionImage(const uint8_t *code)
    {
        static uint8_t s_seen[kImageBytes];
        static bool s_known = false, s_ours = false;
        if (s_known && std::memcmp(s_seen, code, s_ours ? kProgramBytes : kImageBytes) == 0)
            return s_ours;
        std::memcpy(s_seen, code, kImageBytes);
        s_ours = hash64(code, kImageBytes) == kCollisionImage;
        s_known = true;
        return s_ours;
    }
#endif
}

uint32_t vu0NativeMode() noexcept
{
    static const uint32_t s_mode = []() -> uint32_t
    {
        const char *e = std::getenv("PS2X_VU0_NATIVE");
        return e && e[0] >= '0' && e[0] <= '2' ? static_cast<uint32_t>(e[0] - '0') : 1u;
    }();
    return s_mode;
}

bool runVu0Native(VU1State &state, const uint8_t *code, uint32_t codeSize, uint32_t startPC, uint64_t *cycles)
{
#if defined(PS2X_VU0_PROGRAMS)
    if (codeSize != kImageBytes || (startPC != 0x20u && startPC != 0x68u && startPC != 0x3A0u) || !isCollisionImage(code))
        return false;
    const FloatMode mode;
    const uint32_t ran = startPC == 0x3A0u ? run03a0(state) : startPC == 0x20u ? run0020(state) : run0068(state);
    if (cycles)
        *cycles = ran;
    return true;
#else
    (void)state, (void)code, (void)codeSize, (void)startPC, (void)cycles;
    return false;
#endif
}

bool compareVu0Runs(const VU1State &engine, const VU1State &native, uint32_t startPC)
{
    static uint64_t s_runs = 0u, s_differ = 0u;
    ++s_runs;
    const bool same = std::memcmp(engine.vf, native.vf, sizeof(engine.vf)) == 0 && std::memcmp(engine.vi, native.vi, sizeof(engine.vi)) == 0 &&
                      std::memcmp(engine.acc, native.acc, sizeof(engine.acc)) == 0 && std::memcmp(&engine.q, &native.q, 4) == 0 &&
                      std::memcmp(&engine.p, &native.p, 4) == 0 && std::memcmp(&engine.i, &native.i, 4) == 0 && engine.r == native.r &&
                      engine.mac == native.mac && engine.clip == native.clip && (engine.status & 0xFFFFu) == (native.status & 0xFFFFu) &&
                      engine.pc == native.pc && !engine.stoppedByD && !engine.stoppedByT;
    if (!same && ++s_differ <= 20u)
        std::fprintf(stderr, "[vu0:native] differs: program 0x%x, run %llu\n", startPC, static_cast<unsigned long long>(s_runs));
    if ((s_runs % 1'000'000u) == 0u)
        std::fprintf(stderr, "[vu0:native] %llu runs compared, %llu differ\n", static_cast<unsigned long long>(s_runs),
                     static_cast<unsigned long long>(s_differ));
    return same;
}
}
