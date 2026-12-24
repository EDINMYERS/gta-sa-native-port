#ifndef PS2_VU0_NATIVE_H
#define PS2_VU0_NATIVE_H

// VU0 micro programs (VCALLMS) in C++. GTA SA's collision code starts tens of thousands of them a second, each 50 to 70
// cycles long: setting up the engine costs more than the program. The native ones leave every register and flag exactly as the
// engine does (the EE can read them all through COP2); ps2x_vu1_replay --engine ref,vu0 proves it on captured runs.
//
// PS2X_VU0_NATIVE: 1 (default) on, 0 off, 2 runs the engine too, compares and uses the engine's result.

#include <cstdint>

struct VU1State;

namespace ps2vu
{
    uint32_t vu0NativeMode() noexcept;

    // Runs the program at startPC with an engine that was just reset. False: not one of ours, nothing was changed.
    // One thread at a time.
    bool runVu0Native(VU1State &state, const uint8_t *code, uint32_t codeSize, uint32_t startPC, uint64_t *cycles = nullptr);

    // Mode 2: counts and reports a run whose results differ. Returns whether they are the same.
    bool compareVu0Runs(const VU1State &engine, const VU1State &native, uint32_t startPC);
}

#endif
