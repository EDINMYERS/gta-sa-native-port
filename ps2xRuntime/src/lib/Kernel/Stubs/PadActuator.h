#pragma once

// libpad actuator (vibration) decoding for the DualShock 2, kept free of runtime/raylib dependencies so it can
// be unit tested (ps2xTest/padvib). Private to Kernel/Stubs/Pad.cpp; never include it from generated code.
//
// scePadSetActAlign(port, slot, align[6]): align[i] names the actuator that byte i of the direct data drives
//   (0 = small motor, 1 = large motor, 0xFF = none).
// scePadSetActDirect(port, slot, data[6]): data[i] is the value for actuator align[i].
// DualShock 2 hardware: the small (high-frequency) motor is on/off only; the large (low-frequency) motor takes
// 0..255 but does not spin below about 0x40, so values under that are treated as off.

#include <cstddef>
#include <cstdint>

namespace ps2x::padact
{
    constexpr size_t kActBytes = 6;
    constexpr uint8_t kActSmall = 0;
    constexpr uint8_t kActLarge = 1;
    constexpr uint8_t kActNone = 0xFF;
    constexpr uint8_t kLargeMotorMin = 0x40;

    struct Align
    {
        // Default (as if scePadSetActAlign was never called): byte 0 = small, byte 1 = large.
        uint8_t map[kActBytes] = {kActSmall, kActLarge, kActNone, kActNone, kActNone, kActNone};
    };

    struct Motors
    {
        uint8_t small = 0; // 0 = off, 1 = on
        uint8_t large = 0; // 0 = off, 0x40..0xFF = strength
        bool operator==(const Motors &o) const { return small == o.small && large == o.large; }
    };

    inline uint8_t smallMotorValue(uint8_t raw) { return raw != 0 ? 1u : 0u; }
    inline uint8_t largeMotorValue(uint8_t raw) { return raw >= kLargeMotorMin ? raw : 0u; }

    // Later bytes win if the game maps two bytes to the same actuator.
    inline Motors decode(const Align &align, const uint8_t data[kActBytes])
    {
        Motors m;
        for (size_t i = 0; i < kActBytes; ++i)
        {
            if (align.map[i] == kActSmall)
                m.small = smallMotorValue(data[i]);
            else if (align.map[i] == kActLarge)
                m.large = largeMotorValue(data[i]);
        }
        return m;
    }
}
