#ifndef PS2_VU1_HLE_H
#define PS2_VU1_HLE_H

// Internal to the runtime (never reachable from ps2_runtime.h). VU1 HLE: native C++ implementations of
// hot VU1 microprograms (RenderWare PS2 pipelines), selected by a hash of the microcode they run and the
// entry pc, behind PS2X_VU1_HLE=1 (default off).
//
// A program implementation runs one whole microprogram run (MSCAL or MSCNT up to the E-bit) at loop
// level, with no pipeline bookkeeping, and must leave exactly what the cycle-exact engines leave:
//   - VU data memory, PATH1 (XGKICK) packets in order, the end pc;
//   - every register and flag that the microcode can observe afterwards: the live-in state of its entry
//     points (pc 0 for an MSCAL, the pc the run ended at for an MSCNT), computed by exitLivenessAt() from the
//     microcode.
//     Registers no entry point can read before writing them (loop temporaries) are not reproduced.
// The cycle count is an estimate (nothing in the guest can see VU1 cycles; pipelines are empty after
// an E-bit, so later runs do not depend on it).
//
// Anything an implementation does not handle is declined before the run (or rolled back: the data
// memory and registers are restored and buffered PATH1 packets dropped) and runs on the normal engine.
// ps2x_vu1_replay --engine hle checks every captured record against the reference engine.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct VU1State;
class GS;
class PS2Memory;

namespace ps2vu
{
namespace hle
{
    // PS2X_VU1_HLE=1 enables; the override (tests, replay tool) wins: -1 restores the environment value.
    void setOverride(int value);
    bool enabled();

    // Runs the microprogram natively when one is registered for this code and entry state. On success the
    // state, data memory and cyclesOut are updated and PATH1 packets were submitted (submitPath1Packet).
    // programEnded = false: the native part stopped at state.pc with empty pipelines (every register live there
    // exact) and the engine runs the rest.
    // `generation` identifies the code contents (PS2Memory VU1 code generation), 0 = unknown (hash every time).
    bool tryRun(VU1State &state, const uint8_t *code, uint32_t codeSize, uint8_t *data, uint32_t dataSize, GS *gs,
                PS2Memory *memory, uint64_t generation, uint32_t maxCycles, uint64_t &cyclesOut, bool &programEnded);

    // What the microcode can observe after a run ends (see above). vf: lane bits per register
    // (bit c = component c, x = 0).
    struct Liveness
    {
        uint8_t vf[32]{};
        uint16_t vi = 0;
        uint8_t acc = 0;
        bool q = false, p = false, i = false, r = false, mac = false, status = false, clip = false;
    };
    // Union over every way a run can end (pc 0 and the pc after every E-bit).
    Liveness exitLiveness(const uint8_t *code, uint32_t codeSize);
    // After a run that ended at endPc (the pc after its E-bit delay slot): the next run starts at pc 0 (MSCAL) or
    // there (MSCNT). This is what replay compares.
    Liveness exitLivenessAt(const uint8_t *code, uint32_t codeSize, uint32_t endPc);
    // Registers live on entry to the pair at pc (what a hand-off to the engine there must have exact).
    Liveness livenessAt(const uint8_t *code, uint32_t codeSize, uint32_t pc);
    // Describes the first difference of the live state, or empty when equal (pc included).
    std::string compareLive(const VU1State &a, const VU1State &b, const Liveness &live);

    struct Stats
    {
        uint64_t runs = 0;     // runs executed natively
        uint64_t partial = 0;  // runs started natively and finished on the engine
        uint64_t declined = 0; // registered program, run declined before starting
        uint64_t rolledBack = 0;
        uint64_t retried = 0;    // runs started over without the bulk loops (values they are not exact for)
    };
    Stats stats();
    void resetStats();
    // The lit pipeline of the interiors ("litRW"): runs done natively, and those left to the engine by reason. False: none yet.
    bool litRwCounts(char *text, size_t size);

    // Registered programs (name, entry pcs) for reports.
    std::vector<std::string> programNames();
}
}

#endif
