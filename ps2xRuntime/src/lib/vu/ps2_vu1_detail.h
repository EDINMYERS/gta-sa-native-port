#ifndef PS2_VU1_DETAIL_H
#define PS2_VU1_DETAIL_H

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <emmintrin.h>

// Instruction field extraction helpers
static inline uint8_t DEST(uint32_t i) { return (uint8_t)((i >> 21) & 0xF); }
static inline uint8_t FT(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
static inline uint8_t FS(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
static inline uint8_t FD(uint32_t i) { return (uint8_t)((i >> 6) & 0x1F); }
static inline uint8_t BC(uint32_t i) { return (uint8_t)(i & 0x3); }

// Lower instruction field helpers
static inline uint8_t LIT(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
static inline uint8_t LIS(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
static inline uint8_t LID(uint32_t i) { return (uint8_t)((i >> 6) & 0x1F); }
static inline uint8_t VIT(uint32_t i) { return (uint8_t)((i >> 16) & 0xF); }
static inline uint8_t VIS(uint32_t i) { return (uint8_t)((i >> 11) & 0xF); }
static inline uint8_t VID(uint32_t i) { return (uint8_t)((i >> 6) & 0xF); }
static inline int16_t IMM11(uint32_t i) { return (int16_t)(int32_t)((int32_t)(i << 21) >> 21); }
static inline int16_t IMM15(uint32_t i)
{
    uint32_t lo11 = i & 0x7FF;
    uint32_t hi4 = (i >> 21) & 0xF;
    uint32_t raw = (hi4 << 11) | lo11;
    return (int16_t)(int32_t)((int32_t)(raw << 17) >> 17);
}


// VU MAX / MINI compare the registers' raw bits (sign-magnitude), as the hardware and PCSX2's
// fp_max / fp_min do. GTA SA uses `MAX vfA, vfB, vfB` as a plain copy of registers that hold
// integers (colours, fixed-point UVs); as floats those are denormals, and cleaning them to 0 before
// comparing made the copy write 0 (cut or faint shadows). PS2X_VU_MAXMIN_RAW=0 restores the old
// cleaned-float compare for A/B tests.
inline const bool g_vuMaxMinRaw = [] {
    const char *v = std::getenv("PS2X_VU_MAXMIN_RAW");
    return !(v && v[0] == '0');
}();

// Both negative: the larger bit pattern is the smaller value, so the int compare flips.
static inline __m128 vuMaxRawPs(__m128 a, __m128 b)
{
    const __m128i ai = _mm_castps_si128(a), bi = _mm_castps_si128(b);
    const __m128i bothNeg = _mm_srai_epi32(_mm_and_si128(ai, bi), 31);
    const __m128i pickA = _mm_xor_si128(_mm_cmpgt_epi32(ai, bi), bothNeg);
    return _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(pickA, ai), _mm_andnot_si128(pickA, bi)));
}

static inline __m128 vuMinRawPs(__m128 a, __m128 b)
{
    const __m128i ai = _mm_castps_si128(a), bi = _mm_castps_si128(b);
    const __m128i bothNeg = _mm_srai_epi32(_mm_and_si128(ai, bi), 31);
    const __m128i pickA = _mm_xor_si128(_mm_cmpgt_epi32(bi, ai), bothNeg);
    return _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(pickA, ai), _mm_andnot_si128(pickA, bi)));
}

static inline float vuMaxRaw(float a, float b)
{
    int32_t ai, bi;
    std::memcpy(&ai, &a, 4);
    std::memcpy(&bi, &b, 4);
    return ((ai < 0 && bi < 0) ? (ai < bi) : (ai > bi)) ? a : b;
}

static inline float vuMinRaw(float a, float b)
{
    int32_t ai, bi;
    std::memcpy(&ai, &a, 4);
    std::memcpy(&bi, &b, 4);
    return ((ai < 0 && bi < 0) ? (ai > bi) : (ai < bi)) ? a : b;
}

#endif
