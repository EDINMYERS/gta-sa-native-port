#ifndef PS2_RUNTIME_FAST_H
#define PS2_RUNTIME_FAST_H

// What generated code uses in addition to ps2_runtime_macros.h when it was made with [general].register_cache = true.
#include "ps2_runtime_macros.h"

// Bits 0-63 of a guest register in the context, as a variable.
#if defined(_MSC_VER) && !defined(__clang__)
#define PS2X_GPR64(ctx_ptr, reg_idx) (reinterpret_cast<uint64_t *>((ctx_ptr)->r)[(reg_idx) * 2])
#else
typedef uint64_t __attribute__((may_alias)) ps2x_gpr64_t;
#define PS2X_GPR64(ctx_ptr, reg_idx) (reinterpret_cast<ps2x_gpr64_t *>((ctx_ptr)->r)[(reg_idx) * 2])
#endif

// ctx->pc is not stored for every instruction. The few things that ask for it get a tag: the address of the instruction,
// plus 1 when it is in a branch delay slot.
struct Ps2PcScope
{
    R5900Context *const ctx;
    const bool delaySlot;
    Ps2PcScope(R5900Context *context, uint32_t tag) : ctx(context), delaySlot((tag & 1u) != 0u)
    {
        ctx->pc = tag & ~1u;
        if (delaySlot)
        {
            ctx->in_delay_slot = true;
            ctx->branch_pc = (tag & ~1u) - 4u;
        }
    }
    ~Ps2PcScope()
    {
        if (delaySlot)
            ctx->in_delay_slot = false;
    }
};

PS2_WRAP_NOINLINE inline void Ps2SignalExceptionAt(PS2Runtime *runtime, R5900Context *ctx, uint32_t tag, PS2Exception exception)
{
    Ps2PcScope scope(ctx, tag);
    runtime->SignalException(ctx, exception);
}

// The slow half of a guest access is one call with four arguments: rdram is found again on the other side.
#define PS2X_GUEST_ACCESS_AT(bits, type)                                                                                         \
    PS2_WRAP_NOINLINE inline type Ps2ReadSlowAt##bits(PS2Runtime *runtime, R5900Context *ctx, uint32_t addr, uint32_t tag)       \
    {                                                                                                                            \
        Ps2PcScope scope(ctx, tag);                                                                                              \
        return Ps2ReadGuestSlow##bits(runtime, runtime->memory().getRDRAM(), ctx, addr);                                         \
    }                                                                                                                            \
    PS2_WRAP_NOINLINE inline void Ps2WriteSlowAt##bits(PS2Runtime *runtime, R5900Context *ctx, uint32_t addr, type value,        \
                                                       uint32_t tag)                                                             \
    {                                                                                                                            \
        Ps2PcScope scope(ctx, tag);                                                                                              \
        Ps2WriteGuestSlow##bits(runtime, runtime->memory().getRDRAM(), ctx, addr, value);                                        \
    }                                                                                                                            \
    static PS2X_FORCEINLINE type Ps2ReadAt##bits(PS2Runtime *runtime, const uint8_t *rdram, R5900Context *ctx, uint32_t addr,     \
                                                 uint32_t tag)                                                                   \
    {                                                                                                                            \
        if (addr <= PS2_RAM_SIZE - sizeof(type)) [[likely]]                                                                      \
        {                                                                                                                        \
            type value;                                                                                                          \
            std::memcpy(&value, rdram + addr, sizeof(value));                                                                    \
            return value;                                                                                                        \
        }                                                                                                                        \
        return Ps2ReadSlowAt##bits(runtime, ctx, addr, tag);                                                                     \
    }                                                                                                                            \
    static PS2X_FORCEINLINE void Ps2WriteAt##bits(PS2Runtime *runtime, uint8_t *rdram, R5900Context *ctx, uint32_t addr,          \
                                                  type value, uint32_t tag)                                                      \
    {                                                                                                                            \
        if (addr <= PS2_RAM_SIZE - sizeof(type)) [[likely]]                                                                      \
        {                                                                                                                        \
            std::memcpy(rdram + addr, &value, sizeof(value));                                                                    \
            return;                                                                                                              \
        }                                                                                                                        \
        Ps2WriteSlowAt##bits(runtime, ctx, addr, value, tag);                                                                    \
    }
PS2X_GUEST_ACCESS_AT(8, uint8_t)
PS2X_GUEST_ACCESS_AT(16, uint16_t)
PS2X_GUEST_ACCESS_AT(32, uint32_t)
PS2X_GUEST_ACCESS_AT(64, uint64_t)
PS2X_GUEST_ACCESS_AT(128, __m128i)
#undef PS2X_GUEST_ACCESS_AT

static PS2X_FORCEINLINE float Ps2ReadAtF32(PS2Runtime *runtime, const uint8_t *rdram, R5900Context *ctx, uint32_t addr, uint32_t tag)
{
    if (addr <= PS2_RAM_SIZE - sizeof(float)) [[likely]]
        return _mm_cvtss_f32(_mm_load_ss(reinterpret_cast<const float *>(rdram + addr)));
    return ps2_bits_float(Ps2ReadSlowAt32(runtime, ctx, addr, tag));
}
static PS2X_FORCEINLINE void Ps2WriteAtF32(PS2Runtime *runtime, uint8_t *rdram, R5900Context *ctx, uint32_t addr, float value, uint32_t tag)
{
    if (addr <= PS2_RAM_SIZE - sizeof(float)) [[likely]]
        _mm_store_ss(reinterpret_cast<float *>(rdram + addr), _mm_set_ss(value));
    else
        Ps2WriteSlowAt32(runtime, ctx, addr, ps2_float_bits(value), tag);
}

#define READ8_AT(tag, addr) Ps2ReadAt8(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READ16_AT(tag, addr) Ps2ReadAt16(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READ32_AT(tag, addr) Ps2ReadAt32(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READ64_AT(tag, addr) Ps2ReadAt64(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READ128_AT(tag, addr) Ps2ReadAt128(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READF32_AT(tag, addr) Ps2ReadAtF32(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define WRITE8_AT(tag, addr, val) Ps2WriteAt8(runtime, rdram, ctx, (uint32_t)(addr), (uint8_t)(val), tag)
#define WRITE16_AT(tag, addr, val) Ps2WriteAt16(runtime, rdram, ctx, (uint32_t)(addr), (uint16_t)(val), tag)
#define WRITE32_AT(tag, addr, val) Ps2WriteAt32(runtime, rdram, ctx, (uint32_t)(addr), (uint32_t)(val), tag)
#define WRITE64_AT(tag, addr, val) Ps2WriteAt64(runtime, rdram, ctx, (uint32_t)(addr), (uint64_t)(val), tag)
#define WRITE128_AT(tag, addr, val) Ps2WriteAt128(runtime, rdram, ctx, (uint32_t)(addr), (val), tag)
#define WRITEF32_AT(tag, addr, val) Ps2WriteAtF32(runtime, rdram, ctx, (uint32_t)(addr), (val), tag)
#define FAST_READF32(addr) ps2_bits_float(FAST_READ32(addr))
#define FAST_WRITEF32(addr, val) FAST_WRITE32(addr, ps2_float_bits(val))

// The compares of ps2_runtime_macros.h with one test for both operands: an unordered pair is one where either is a host NaN.
PS2X_FORCEINLINE bool ps2x_unordered(float a, float b)
{
    return _mm_cvtsi128_si32(_mm_castps_si128(_mm_cmpunord_ss(_mm_set_ss(a), _mm_set_ss(b)))) != 0;
}
PS2X_FORCEINLINE bool ps2x_fpu_eq(float a, float b) { return ps2x_unordered(a, b) ? ps2_fpu_compare_slow(a, b) == 0 : a == b; }
PS2X_FORCEINLINE bool ps2x_fpu_lt(float a, float b) { return ps2x_unordered(a, b) ? ps2_fpu_compare_slow(a, b) < 0 : a < b; }
PS2X_FORCEINLINE bool ps2x_fpu_le(float a, float b) { return ps2x_unordered(a, b) ? ps2_fpu_compare_slow(a, b) <= 0 : a <= b; }
#undef FPU_C_EQ_S
#undef FPU_C_SEQ_S
#undef FPU_C_OLT_S
#undef FPU_C_LT_S
#undef FPU_C_OLE_S
#undef FPU_C_LE_S
#define FPU_C_EQ_S(a, b) ps2x_fpu_eq((a), (b))
#define FPU_C_SEQ_S(a, b) ps2x_fpu_eq((a), (b))
#define FPU_C_OLT_S(a, b) ps2x_fpu_lt((a), (b))
#define FPU_C_LT_S(a, b) ps2x_fpu_lt((a), (b))
#define FPU_C_OLE_S(a, b) ps2x_fpu_le((a), (b))
#define FPU_C_LE_S(a, b) ps2x_fpu_le((a), (b))

#endif // PS2_RUNTIME_FAST_H
