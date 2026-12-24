#pragma once

#include <cstdint>

// VSync catch-up (PS2X_VSYNC_CATCHUP, EeScheduler::setVsyncCatchup) moves the EE clock, and with it the timers, the IOP and
// the sound, to a VBlank that is overdue in host time, although the guest has not done the work of that time yet. Game glue
// can set a gate where the guest would be harmed by that: while the gate returns false the clock follows the guest's own
// work, so it never stops, and the VBlank comes when its cycle is reached. nullptr: catch up always.
//
// The gate runs on the EE thread, at loop back-edges of guest code while a VBlank is overdue: it should only read guest
// memory. EeScheduler::reset removes it. A header of its own, so that ee_scheduler.h does not change.
namespace ps2x_catchup
{
    using Gate = bool (*)(const uint8_t *rdram) noexcept;

    void setGate(Gate gate) noexcept; // EeScheduler.cpp
}
