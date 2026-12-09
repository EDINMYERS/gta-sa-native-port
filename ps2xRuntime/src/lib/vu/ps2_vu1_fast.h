#ifndef PS2_VU1_FAST_H
#define PS2_VU1_FAST_H

// Internal to the runtime (not reachable from ps2_runtime.h, so generated code never includes it).
//
// FastVu is a second implementation of VU1Interpreter's micro mode. It keeps the reference
// interpreter's architectural model (same pipelines, latencies, stalls, MAC/status/clip flag
// timeline, Q/P pipelines, branch delay rules, XGKICK PATH1 timing) but:
//   - decodes each instruction pair once into a compact record and re-decodes a pair only when its
//     64-bit code word changes (checked on every fetch, so MPG uploads and direct code writes need
//     no explicit invalidation);
//   - dispatches through dense switch jump tables instead of re-deriving usage per pair;
//   - keeps pending writes in small FIFOs/slots with a "next event" cycle, so cycles with nothing
//     to commit cost one compare;
//   - computes FMAC results, the exact-result flags and the product sticky flags with SSE.
// Tests (ps2xTest, PS2VU1Fast) and the replay tool check it bit-for-bit against the reference.

#include <cstdint>
#include <memory>

struct VU1State;
class GS;
class PS2Memory;

namespace ps2vu
{
    enum class Engine : int
    {
        Default = -1,
        Reference = 0,
        Fast = 1,
        Trace = 2,
        Aot = 3
    };

    // PS2X_VU1_ENGINE=ref: reference interpreter; =fast: per-pair fast interpreter; =trace (default):
    // the fast engine plus cached per-block schedules (see "trace engine" in ps2_vu1_fast_impl.h);
    // =aot: the trace engine with ahead-of-time compiled blocks (ps2_vu1_aot.h), blocks without generated
    // code run on the trace engine. The override (tests, replay tool) wins over the environment.
    // Process-wide.
    void setEngineOverride(Engine engine);
    // True for Fast, Trace and Aot (all run in FastVu).
    bool fastEngineSelected();
    // True for Trace and Aot (Aot is the trace engine plus generated code, see ps2_vu1_aot.h).
    bool traceEngineSelected();
    bool aotEngineSelected();

    // PS2X_VU1_FAST=1: cheaper XGKICK timing in the fast engine (the whole PATH1 packet is copied and
    // sent when XGKICK issues instead of one qword per two cycles). -1 restores the environment value.
    void setInstantXgkickOverride(int value);
    bool instantXgkickSelected();

    // PATH1 (XGKICK) output, shared by both engines: capture hook, optional override, statistics, and
    // then PS2Memory::submitGifPacket (or GS::processGIFPacket without memory).
    using GifSinkFn = void (*)(void *context, const uint8_t *data, uint32_t sizeBytes);
    // Thread-local. While set, PATH1 packets go to the sink only (replay tool, tests).
    void setGifSinkOverride(GifSinkFn fn, void *context);
    void submitPath1Packet(GS *gs, PS2Memory *memory, const uint8_t *data, uint32_t sizeBytes);

    struct RunCounters
    {
        uint64_t pairs = 0;
        uint64_t stallCycles = 0;
        uint64_t flushCycles = 0;
        uint64_t cycles = 0;
        bool budgetHit = false;
        bool programEnded = false;
    };

    class FastVu
    {
    public:
        explicit FastVu(bool vu1);
        ~FastVu();
        FastVu(const FastVu &) = delete;
        FastVu &operator=(const FastVu &) = delete;

        // VU1Interpreter::reset(): cycle counter back to 0 and every pipeline empty.
        void resetAll(const VU1State &state);
        // VU1Interpreter::resetScheduler() (MSCAL): pipelines empty, cycle counter kept.
        void resetPipelines(const VU1State &state);
        // VU1Interpreter::resume() clears a stop left by a reserved instruction.
        void clearStop();

        void run(VU1State &state, uint8_t *code, uint32_t codeSize, uint8_t *data, uint32_t dataSize,
                 GS &gs, PS2Memory *memory, uint32_t maxCycles, bool collectStats, RunCounters &out);

        uint64_t cycle() const;

        struct Impl;

    private:
        std::unique_ptr<Impl> m_impl;
    };
}

#endif
