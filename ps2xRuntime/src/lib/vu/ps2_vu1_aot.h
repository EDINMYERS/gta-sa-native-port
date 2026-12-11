#ifndef PS2_VU1_AOT_H
#define PS2_VU1_AOT_H

// Internal to the runtime. VU1 ahead-of-time compilation (PS2X_VU1_ENGINE=aot).
//
// The trace engine (ps2_vu1_fast_impl.h) compiles each straight-line block, per entry timing state,
// into an op list (pairs with their exact issue cycles, commits, KICKCHECK/KICKFAIL exits, end exit).
// The AOT generator (tools/ps2x_vu1_aot.cpp) replays VU1 captures through the trace engine and emits
// each hot op list as straight-line C++ that calls the same execUpper/execLower specialisations with
// the decoded pair as a compile-time constant and the slots, flags and commit groups unrolled.
// At run time a newly compiled variant is fingerprinted (aotFingerprint: the decoded pairs, the
// schedule, the op list and the commit groups, i.e. everything the emitted code depends on) and bound
// to the generated function with the same fingerprint; anything else runs on the trace engine.
//
// The generated sources are game-derived and live outside the repository: configure the runtime with
// -DPS2X_VU1_AOT_DIR=<dir> (the generator's output directory) to compile them in.

#include "ps2_vu1_fast.h"

#include <cstddef>
#include <cstdint>
#include <string>

struct VU1State;

namespace ps2vu
{
    // Bumped whenever the emitted code or the fingerprint changes meaning.
    constexpr uint64_t kAotAbi = 1u;

    // A generated block: runs one compiled variant (`variant` is its FastVu::Impl::TVariant) from
    // cycle `base` and returns the index of the exit it left through, | 0x80000000 for the end exit.
    using AotFn = uint32_t (*)(FastVu::Impl &impl, const void *variant, VU1State &state, uint64_t base);
    struct AotEntry
    {
        uint64_t fingerprint;
        AotFn fn;
    };

    // The generated function for a fingerprint, or null.
    AotFn aotLookup(uint64_t fingerprint);
    size_t aotTableSize();

    // Process-wide counters, added by FastVu::run (trace/aot engines).
    void aotAddStats(uint64_t pairs, uint64_t aotPairs, uint64_t tracePairs, uint32_t bound, uint32_t missed);
    struct AotStats
    {
        uint64_t pairs = 0;      // all VU pairs run (AOT + trace + interpreter)
        uint64_t aotPairs = 0;   // run by generated code
        uint64_t tracePairs = 0; // run by trace op lists
        uint64_t bound = 0;      // variants compiled with generated code
        uint64_t missed = 0;     // variants compiled without
    };
    AotStats aotStats();
    void aotResetStats();

    // Generator: emits the variants of every live FastVu (most executed pairs first) until `coverage`
    // of their executed pairs is reached. Writes vu1aot_NN.cpp, vu1aot_table.cpp, vu1aot_manifest.txt.
    struct AotEmitOptions
    {
        double coverage = 1.0;
        uint32_t files = 16;
        uint64_t minPairs = 1; // variants that ran fewer pairs are skipped
        uint32_t maxBlockPairs = 100; // longer blocks are skipped: their generated functions get stack frames big enough to overflow a 1 MiB thread stack
    };
    bool aotEmit(const std::string &dir, const AotEmitOptions &options, std::string &summary);
}

#endif
