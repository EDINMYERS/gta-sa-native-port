#pragma once
// How long guest time may be saved up in EeScheduler::checkpointDue before the hardware behind it has to get it. Runtime-private.
#include <cstdint>

namespace ps2x_eetime
{
    // After PS2Memory::advanceEeTimers: so many cycles more change nothing there (no timer interrupt or flush due, IPU at
    // rest, no GIF_STAT to clear). 0: it wants every check. ps2_memory.cpp, EE thread.
    uint64_t quietCycles() noexcept;
}
