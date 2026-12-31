#pragma once
// For the few bundles of generated code that work in the scratchpad all the time (collision, matrices for VU1; the list is in
// CMakeLists.txt, GTA_SCRATCHPAD_CODE). They include this first; it replaces the access macros of ps2_runtime_fast.h.
//
// There, every address outside main RAM goes two calls deep before the scratchpad is even looked at. Here the scratchpad comes
// second, on the spot. All else goes the old way, and the results are the same:
// - same test as Ps2ScratchpadAt (16 KB at 0x70000000, aligned), same bytes;
// - a 32-bit store also tells the game of finished DMA channels (PS2Runtime::Store32). It goes the old way when one is waiting;
//   when none is, the old way does nothing but store;
// - the old way leaves the address of the instruction in ctx->pc. Nobody can count on that: an access to main RAM never did it.
#include "ps2_runtime_fast.h"

#include <atomic>
#include <cstdio>

namespace ps2dma
{
    extern std::atomic<uint64_t> g_completedWaiting; // ps2_dma_chain.h of the runtime
}

namespace ps2x_direct
{
    // An address formed with the stack pointer: main RAM, so the second test would only be dead code there.
    constexpr bool throughStack(const char *text)
    {
        for (; *text != '\0'; ++text)
            if (text[0] == 'g' && text[1] == '2' && text[2] == '9' && text[3] == '_')
                return true;
        return false;
    }

    PS2X_FORCEINLINE uint8_t *scratchpad(PS2Runtime *runtime, uint32_t addr, uint32_t bytes)
    {
        return (addr & (~(PS2_SCRATCHPAD_SIZE - 1u) | (bytes - 1u))) == PS2_SCRATCHPAD_BASE
                   ? runtime->memory().getScratchpad() + (addr & (PS2_SCRATCHPAD_SIZE - 1u))
                   : nullptr;
    }

#ifdef PS2X_DIRECT_PROOF // each access both ways; what the old way gives is used
    inline uint64_t g_reads = 0u, g_writes = 0u, g_waiting = 0u, g_differ = 0u;
    inline void count(uint64_t &which, bool same)
    {
        ++which;
        if (!same)
            ++g_differ;
        if (((g_reads + g_writes) & 0xFFFFFFu) == 0u || (!same && g_differ < 20u))
            std::fprintf(stderr, "[scratchpad] %llu reads and %llu writes both ways, %llu differ (%llu writes with a channel waiting)\n",
                         static_cast<unsigned long long>(g_reads), static_cast<unsigned long long>(g_writes),
                         static_cast<unsigned long long>(g_differ), static_cast<unsigned long long>(g_waiting));
    }
#endif
}

#define PS2X_DIRECT_ACCESS(bits, type)                                                                                           \
    template <bool Stack>                                                                                                        \
    PS2X_FORCEINLINE type Ps2ReadDirect##bits(PS2Runtime *runtime, const uint8_t *rdram, R5900Context *ctx, uint32_t addr,       \
                                              uint32_t tag)                                                                      \
    {                                                                                                                            \
        type value;                                                                                                              \
        if (addr <= PS2_RAM_SIZE - sizeof(type)) [[likely]]                                                                      \
        {                                                                                                                        \
            std::memcpy(&value, rdram + addr, sizeof(value));                                                                    \
            return value;                                                                                                        \
        }                                                                                                                        \
        if constexpr (!Stack)                                                                                                    \
            if (const uint8_t *at = ps2x_direct::scratchpad(runtime, addr, sizeof(type)))                                        \
            {                                                                                                                    \
                std::memcpy(&value, at, sizeof(value));                                                                          \
                PS2X_DIRECT_CHECK_READ(bits, type)                                                                               \
                return value;                                                                                                    \
            }                                                                                                                    \
        return Ps2ReadSlowAt##bits(runtime, ctx, addr, tag);                                                                     \
    }                                                                                                                            \
    template <bool Stack>                                                                                                        \
    PS2X_FORCEINLINE void Ps2WriteDirect##bits(PS2Runtime *runtime, uint8_t *rdram, R5900Context *ctx, uint32_t addr, type value, \
                                               uint32_t tag)                                                                     \
    {                                                                                                                            \
        if (addr <= PS2_RAM_SIZE - sizeof(type)) [[likely]]                                                                      \
        {                                                                                                                        \
            std::memcpy(rdram + addr, &value, sizeof(value));                                                                    \
            return;                                                                                                              \
        }                                                                                                                        \
        if constexpr (!Stack)                                                                                                    \
            if (uint8_t *at = ps2x_direct::scratchpad(runtime, addr, sizeof(type));                                              \
                at != nullptr && (bits != 32 || ps2dma::g_completedWaiting.load(std::memory_order_acquire) == 0u))               \
            {                                                                                                                    \
                PS2X_DIRECT_CHECK_WRITE(bits, type)                                                                              \
                std::memcpy(at, &value, sizeof(value));                                                                          \
                return;                                                                                                          \
            }                                                                                                                    \
        Ps2WriteSlowAt##bits(runtime, ctx, addr, value, tag);                                                                    \
    }

#ifndef PS2X_DIRECT_PROOF
#define PS2X_DIRECT_CHECK_READ(bits, type)
#define PS2X_DIRECT_CHECK_WRITE(bits, type)
#else
#define PS2X_DIRECT_CHECK_READ(bits, type)                                                                                       \
    const type old = Ps2ReadSlowAt##bits(runtime, ctx, addr, tag);                                                               \
    ps2x_direct::count(ps2x_direct::g_reads, std::memcmp(&old, &value, sizeof(value)) == 0);
// Compared: the 64 bytes around it, every 16th time the whole scratchpad.
#define PS2X_DIRECT_CHECK_WRITE(bits, type)                                                                                      \
    uint8_t *const all = runtime->memory().getScratchpad();                                                                      \
    const bool whole = (ps2x_direct::g_writes & 15u) == 0u;                                                                      \
    const size_t first = whole ? 0u : static_cast<size_t>(at - all) & ~size_t{63u}, length = whole ? PS2_SCRATCHPAD_SIZE : 64u;  \
    static uint8_t direct[PS2_SCRATCHPAD_SIZE];                                                                                  \
    std::memcpy(direct + first, all + first, length);                                                                            \
    std::memcpy(direct + (at - all), &value, sizeof(value));                                                                     \
    Ps2WriteSlowAt##bits(runtime, ctx, addr, value, tag);                                                                        \
    ps2x_direct::count(ps2x_direct::g_writes, std::memcmp(direct + first, all + first, length) == 0);                            \
    if (addr != 0u)                                                                                                              \
        return;
#endif

PS2X_DIRECT_ACCESS(8, uint8_t)
PS2X_DIRECT_ACCESS(16, uint16_t)
PS2X_DIRECT_ACCESS(32, uint32_t)
PS2X_DIRECT_ACCESS(64, uint64_t)
PS2X_DIRECT_ACCESS(128, __m128i)
#undef PS2X_DIRECT_ACCESS

template <bool Stack>
PS2X_FORCEINLINE float Ps2ReadDirectF32(PS2Runtime *runtime, const uint8_t *rdram, R5900Context *ctx, uint32_t addr, uint32_t tag)
{
    if (addr <= PS2_RAM_SIZE - sizeof(float)) [[likely]]
        return _mm_cvtss_f32(_mm_load_ss(reinterpret_cast<const float *>(rdram + addr)));
    return ps2_bits_float(Ps2ReadDirect32<Stack>(runtime, rdram, ctx, addr, tag));
}
template <bool Stack>
PS2X_FORCEINLINE void Ps2WriteDirectF32(PS2Runtime *runtime, uint8_t *rdram, R5900Context *ctx, uint32_t addr, float value, uint32_t tag)
{
    if (addr <= PS2_RAM_SIZE - sizeof(float)) [[likely]]
        _mm_store_ss(reinterpret_cast<float *>(rdram + addr), _mm_set_ss(value));
    else
        Ps2WriteDirect32<Stack>(runtime, rdram, ctx, addr, ps2_float_bits(value), tag);
}

#undef READ8_AT
#undef READ16_AT
#undef READ32_AT
#undef READ64_AT
#undef READ128_AT
#undef READF32_AT
#undef WRITE8_AT
#undef WRITE16_AT
#undef WRITE32_AT
#undef WRITE64_AT
#undef WRITE128_AT
#undef WRITEF32_AT
#define READ8_AT(tag, addr) Ps2ReadDirect8<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READ16_AT(tag, addr) Ps2ReadDirect16<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READ32_AT(tag, addr) Ps2ReadDirect32<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READ64_AT(tag, addr) Ps2ReadDirect64<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READ128_AT(tag, addr) Ps2ReadDirect128<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define READF32_AT(tag, addr) Ps2ReadDirectF32<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), tag)
#define WRITE8_AT(tag, addr, val) Ps2WriteDirect8<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), (uint8_t)(val), tag)
#define WRITE16_AT(tag, addr, val) Ps2WriteDirect16<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), (uint16_t)(val), tag)
#define WRITE32_AT(tag, addr, val) Ps2WriteDirect32<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), (uint32_t)(val), tag)
#define WRITE64_AT(tag, addr, val) Ps2WriteDirect64<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), (uint64_t)(val), tag)
#define WRITE128_AT(tag, addr, val) Ps2WriteDirect128<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), (val), tag)
#define WRITEF32_AT(tag, addr, val) Ps2WriteDirectF32<ps2x_direct::throughStack(#addr)>(runtime, rdram, ctx, (uint32_t)(addr), (val), tag)
