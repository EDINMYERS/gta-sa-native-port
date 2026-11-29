#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// Declick and restart policy of a Spu2FrameRing. The default value turns every feature off, which
// keeps the plain ring behaviour (hard edges, fixed restart threshold).
struct Spu2RingShaping
{
    uint32_t fadeInFrames = 0u;     // gain ramp 0 -> 1 when playback (re)starts after running dry
    uint32_t fadeOutFrames = 0u;    // ramp from the last sample to 0 when the ring runs dry
    uint32_t crossfadeFrames = 0u;  // crossfade across skipped audio (latency trim, full-ring drops)
    size_t firstStartFrames = 0u;   // frames queued before the very first start (0: the prebuffer)
    size_t maxRestartFrames = 0u;   // restart threshold ceiling; it doubles per repeated underrun (0: no growth)
    uint64_t decayFrames = 0u;      // clean frames played before the threshold halves back (0: never)
};

// Single-producer/single-consumer ring of stereo 16-bit frames: the IOP mixes into it on the EE
// thread and the host audio callback drains it, so neither side ever blocks the other.
class Spu2FrameRing
{
public:
    // `targetLatencyFrames` (0 disables it) makes the consumer resample toward that fill level: the IOP
    // mixes at 48 kHz of *emulated* time, which runs a few percent fast or slow against the device,
    // so a fixed rate would alternate between skipping audio and running dry.
    Spu2FrameRing(size_t capacityFrames, size_t prebufferFrames, size_t maxLatencyFrames, size_t targetLatencyFrames = 0u,
                  const Spu2RingShaping &shaping = {});

    // Producer side. Frames that do not fit are dropped (and counted): the host is behind and old audio
    // is stale anyway. With a crossfade, the next accepted block blends in from the last stored frame.
    size_t push(const int16_t *samples, size_t frames);

    // Consumer side. Always fills `frames`, padding with silence. After running dry it waits for
    // `prebufferFrames` before resuming, so a slow producer gives gaps instead of a buzz of tiny chunks;
    // beyond `maxLatencyFrames` queued, the oldest frames are skipped to keep audio in sync. With a
    // target latency, playback speeds up or slows down by up to 5% to hold the queue near it.
    // The shaping policy fades the edges of these events and adapts the restart threshold.
    // Returns the frames produced.
    size_t pop(int16_t *out, size_t frames);

    [[nodiscard]] size_t available() const noexcept;
    [[nodiscard]] uint64_t underruns() const noexcept { return m_underruns.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t latencyDroppedFrames() const noexcept { return m_latencyDroppedFrames.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t overflowFrames() const noexcept { return m_overflowFrames.load(std::memory_order_relaxed); }
    // Consumer-thread state, exposed for tests: frames needed to resume after the next underrun.
    [[nodiscard]] size_t restartThreshold() const noexcept { return m_restartPrebuffer; }

private:
    // Applies the fade-in gain and the decaying residual of the previous output to frames
    // [begin, end) of `out`; `silent` treats the input as zeros (underrun padding).
    void shapeFrames(int16_t *out, size_t begin, size_t end, bool silent);
    void startResidual(uint32_t frames);

    Spu2RingShaping m_shaping;
    std::vector<int16_t> m_samples;
    size_t m_capacity;
    size_t m_prebuffer;
    size_t m_maxLatency;
    size_t m_targetLatency;
    double m_phase = 0.0; // fractional read position for resampling
    std::atomic<size_t> m_readIndex{0};
    std::atomic<size_t> m_writeIndex{0};
    bool m_starving = true;
    std::atomic<uint64_t> m_underruns{0};
    std::atomic<uint64_t> m_latencyDroppedFrames{0};
    std::atomic<uint64_t> m_overflowFrames{0};

    // Consumer (device callback) only.
    bool m_hasStarted = false;
    size_t m_restartPrebuffer;      // adaptive restart threshold, between m_prebuffer and the ceiling
    size_t m_maxRestartPrebuffer;
    uint64_t m_cleanFrames = 0u;    // frames played since the last underrun or threshold decay
    bool m_recentUnderrun = false;  // an underrun happened and the threshold has not decayed since
    int16_t m_last[2] = {0, 0};     // last frame written to the device
    float m_residual[2] = {0.0f, 0.0f};
    uint32_t m_residualLeft = 0u;
    uint32_t m_residualLength = 0u;
    uint32_t m_fadeInLeft = 0u;
    uint32_t m_fadeInLength = 0u;

    // Producer only.
    int16_t m_pushLast[2] = {0, 0}; // last frame stored in the ring
    bool m_pushDropped = false;     // frames were dropped since the last stored frame
};

// Counters of the active host audio ring for the perf log: callbacks that found it empty, and frames
// lost because the game ran ahead of the device (skipped past the latency budget, or dropped on a
// full ring). Both are audible.
uint64_t spu2AudioPushedFrames();
uint64_t spu2AudioUnderruns();
uint64_t spu2AudioLatencyDroppedFrames();

// Plays SPU2 output through the host audio device.
class Spu2AudioOutput
{
public:
    Spu2AudioOutput();
    ~Spu2AudioOutput();

    Spu2AudioOutput(const Spu2AudioOutput &) = delete;
    Spu2AudioOutput &operator=(const Spu2AudioOutput &) = delete;

    void submit(const int16_t *samples, size_t frames);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
