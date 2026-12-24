#pragma once

#include <cstdint>

// Holds checkpoints back while a host wrapper runs a short guest function. At a checkpoint inside it the function unwinds
// through its wrapper, and the scheduler later finishes it without the wrapper, so what the wrapper does after the call is
// lost. While a Hold lives, what is due (VBlank, interrupt, stop, end of the time slice) stays due and is taken at the first
// check after it.
//
// Bounded: after some 500 checks the checkpoint is taken anyway, as the function may be waiting for an interrupt. A call that
// blocks (WaitSema and the like) still leaves by a C++ exception. So a wrapper has to keep looking whether the function has
// really returned (pc == ra). EE thread only; EeScheduler::reset ends every hold. A header of its own, so that
// ee_scheduler.h does not change.
namespace ps2x_checkpoint
{
    class Hold
    {
    public:
        Hold() noexcept; // EeScheduler.cpp
        ~Hold();
        Hold(const Hold &) = delete;
        Hold &operator=(const Hold &) = delete;

    private:
        uint32_t m_before; // of the hold around this one
    };
}
