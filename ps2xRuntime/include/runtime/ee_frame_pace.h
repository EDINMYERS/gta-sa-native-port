#pragma once

#include <cstdint>

class PS2Runtime;

// Pictures that do not wait for a VBlank (game glue with a frame rate above 59.94). VBlanks themselves stay on real time: the
// timers, the IOP, the sound and the movies hang on them. Called on the EE thread. A header of its own, so that
// ee_scheduler.h does not change.
namespace ps2x_framepace
{
    // Runs the guest function `pc` once, like an interrupt handler with a0 as the cause, at the first checkpoint after the host
    // clock has reached hostNs (steady_clock; 0: at once). One at a time, a new call replaces the last. EeScheduler::reset
    // removes it.
    void armTimer(uint32_t pc, uint32_t a0, uint32_t gp, int64_t hostNs) noexcept;
    bool timerArmed() noexcept;
    int64_t hostNowNs() noexcept;

    // The display registers have just been set to a finished picture: the GS thread captures it at this point of its stream.
    // Until the picture trails too far (PS2X_VU1_ASYNC_LAG_DEPTH) this does not wait. While flips come, VBlanks capture nothing.
    // False: the picture is shown at the next VBlank, as always (no lag mode).
    bool present(PS2Runtime &runtime);

    // PS2X_EE_CYCLE_RATE at run time (100..1000); 0: back to the environment's value.
    void setCycleRate(uint32_t percent) noexcept;

    // Pictures a second the window should show: 0 = the usual 60, -1 = as many as the monitor. Any thread.
    void setWindowRate(int fps) noexcept;
    int windowRate() noexcept;
}
