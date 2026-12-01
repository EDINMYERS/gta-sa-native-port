#pragma once

// Guest RAM layout of the structures the HLE kernel owns (runtime-internal; not included by generated code).
//
// Default ("low") layout:
//   0x00010000-0x00041000  RPC packet / RPC server / TLS / boot-mode pools
//   0x00041000-0x00100000  async-callback / invocation stacks (carved top-down, 47 x 16 KB)
//   0x01FFC000-0x02000000  main thread stack when SetupThread gets stack = -1 (as on the real kernel)
//   guest heap up to 0x01FFC000
// The real EE kernel owns 0x0-0x7FFFF and games load at 0x100000, so the low area is free once the
// game runs. That leaves the game the whole of RAM up to its stack, as on a PS2.
//
// PS2X_LEGACY_HIGH_STACKS=1 restores the old layout (pools at 0x01F00000, callback stacks below the
// main stack, heap capped at 0x01F00000), with the callback-stack floor raised above the pools.
// The runtime also falls back to it when an ELF segment overlaps the low area.

#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace ps2_guest_layout
{
    constexpr uint32_t kRamSize = 0x02000000u;

    // Low layout
    constexpr uint32_t kLowAreaBase = 0x00010000u;
    constexpr uint32_t kLowAreaEnd = 0x00100000u;
    constexpr uint32_t kLowPoolsBase = 0x00010000u;
    constexpr uint32_t kLowStackFloor = 0x00041000u;
    constexpr uint32_t kLowStackTop = 0x00100000u;
    constexpr uint32_t kLowHeapLimit = 0x01FFC000u;

    // Legacy (high) layout
    constexpr uint32_t kHighPoolsBase = 0x01F00000u;
    constexpr uint32_t kHighStackFloor = 0x01F31000u; // above the pools (was 0x01F00000: stacks overwrote them)
    constexpr uint32_t kHighStackTop = kRamSize;
    constexpr uint32_t kHighHeapLimit = 0x01F00000u;

    // Pool offsets from the pools base (identical in both layouts)
    constexpr uint32_t kRpcPacketPoolOffset = 0x00000u;
    constexpr uint32_t kRpcServerPoolOffset = 0x10000u;
    constexpr uint32_t kTlsPoolOffset = 0x20000u;
    constexpr uint32_t kBootModePoolOffset = 0x30000u;
    constexpr uint32_t kPoolsBytes = 0x31000u;

    inline bool legacyFromEnv()
    {
        const char *value = std::getenv("PS2X_LEGACY_HIGH_STACKS");
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    }

    inline std::atomic<bool> &legacyFlag()
    {
        static std::atomic<bool> flag{legacyFromEnv()};
        return flag;
    }

    inline bool legacyHigh() { return legacyFlag().load(std::memory_order_relaxed); }
    inline void forceLegacyHigh() { legacyFlag().store(true, std::memory_order_relaxed); }

    inline uint32_t poolsBase() { return legacyHigh() ? kHighPoolsBase : kLowPoolsBase; }
    inline uint32_t rpcPacketPoolBase() { return poolsBase() + kRpcPacketPoolOffset; }
    inline uint32_t rpcServerPoolBase() { return poolsBase() + kRpcServerPoolOffset; }
    inline uint32_t tlsPoolBase() { return poolsBase() + kTlsPoolOffset; }
    inline uint32_t bootModePoolBase() { return poolsBase() + kBootModePoolOffset; }

    inline uint32_t asyncStackFloor() { return legacyHigh() ? kHighStackFloor : kLowStackFloor; }
    inline uint32_t asyncStackTop() { return legacyHigh() ? kHighStackTop : kLowStackTop; }
    inline uint32_t guestHeapHardLimit() { return legacyHigh() ? kHighHeapLimit : kLowHeapLimit; }
}
