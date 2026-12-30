#ifndef PS2_VU0_NATIVE_H
#define PS2_VU0_NATIVE_H

// VU0 micro programs (VCALLMS) in C++. GTA SA's collision code starts tens of thousands of them a second, each 50 to 70
// cycles long: setting up the engine costs more than the program. The native ones leave every register and flag exactly as the
// engine does (the EE can read them all through COP2); ps2x_vu1_replay --engine ref,vu0 proves it on captured runs.
//
// One exception: they leave the MAC and status flags as they were. The game never reads them (no CFC2 of vi16 or vi17 anywhere in its code),
// and working them out took more than half of the time of the programs.
//
// PS2X_VU0_NATIVE: 1 (default) on, 0 off, 2 runs the engine too, compares and uses the engine's result.

#include <cstdint>

struct VU1State;
struct R5900Context;
class PS2Runtime;

namespace ps2vu
{
    uint32_t vu0NativeMode() noexcept;

    // Runs the program at startPC with an engine that was just reset. False: not one of ours, nothing was changed.
    // One thread at a time. generation: PS2Memory::getVU0CodeGeneration, so that the code is only compared after it was written; 0: each time.
    bool runVu0Native(VU1State &state, const uint8_t *code, uint32_t codeSize, uint32_t startPC, uint64_t *cycles = nullptr, uint64_t generation = 0);

    // The same on the registers where they are, which saves copying all of them there and back: with cars wedged together GTA SA runs these
    // programs more than 100,000 times a second. False: not one of ours, nothing was changed. PS2X_VU0_IN_PLACE=0: never.
    bool runVu0InPlace(R5900Context &ctx, const uint8_t *code, uint32_t codeSize, uint32_t startPC, uint64_t generation);
    // After a run without a hit in one of the loops that take a sphere through a list of triangles: does the next turns of the loop,
    // up to a hit or the last but one. Returns how many. charge: count their time as the game would. PS2X_VU0_AHEAD: 1 (default) on,
    // 0 off, 2 only compares with what the game comes to itself.
    uint32_t runVu0Ahead(R5900Context &ctx, uint8_t *rdram, PS2Runtime &runtime, bool charge);
    void compareVu0Ahead(const R5900Context &ctx, uint8_t *rdram, PS2Runtime &runtime);
    // Mode 2: the same for runVu0InPlace, all registers and flags.
    void compareVu0InPlace(const R5900Context &engine, const R5900Context &inPlace, bool taken);

    // Mode 2: counts and reports a run whose results differ. Returns whether they are the same.
    bool compareVu0Runs(const VU1State &engine, const VU1State &native, uint32_t startPC);
}

#endif
