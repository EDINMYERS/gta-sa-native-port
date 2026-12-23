#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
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
    // target latency, playback speeds up (at most 5%) or slows down (2%) to hold the queue near it. The rate
    // follows the queue averaged over half a second: the game delivers audio in bursts (one per vblank or
    // frame), and following every burst would bend the pitch up to a hundred times a second.
    // The shaping policy fades the edges of these events and adapts the restart threshold.
    // Returns the frames produced.
    size_t pop(int16_t *out, size_t frames);

    [[nodiscard]] size_t available() const noexcept;
    // Frames played through the resampler, i.e. while the playback rate was not exactly 1.
    [[nodiscard]] uint64_t resampledFrames() const noexcept { return m_resampledFrames.load(std::memory_order_relaxed); }
    // Queue at the callbacks since the last call: lowest and average, in frames. Resets the window.
    struct QueueStats
    {
        uint64_t lowest = 0u;
        uint64_t average = 0u;
    };
    [[nodiscard]] QueueStats takeQueueStats() noexcept;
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
    // Playback rate for the next `frames` frames, from the queue length before they are taken.
    double nextRatio(size_t queued, size_t frames);

    Spu2RingShaping m_shaping;
    std::vector<int16_t> m_samples;
    size_t m_capacity;
    size_t m_prebuffer;
    size_t m_maxLatency;
    size_t m_targetLatency;
    double m_phase = 0.0; // fractional read position for resampling
    // Rate servo (consumer only).
    double m_queueAverage = 0.0;
    double m_ratio = 1.0;
    bool m_servoStarted = false; // the average holds a value; cleared when playback stops or skips
    int m_correction = 0;        // +1 / -1: playing fast / slow until the queue is back at its target
    std::atomic<size_t> m_readIndex{0};
    std::atomic<size_t> m_writeIndex{0};
    bool m_starving = true;
    std::atomic<uint64_t> m_underruns{0};
    std::atomic<uint64_t> m_latencyDroppedFrames{0};
    std::atomic<uint64_t> m_overflowFrames{0};
    std::atomic<uint64_t> m_resampledFrames{0};
    std::atomic<uint64_t> m_statLowest{UINT64_MAX};
    std::atomic<uint64_t> m_statSum{0};
    std::atomic<uint64_t> m_statCount{0};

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

// Time-stretch for a guest slower than real time (PCSX2's approach, SoundTouch-style WSOLA): when the
// game produces audio at, say, 30/60 of real time, the ring would run dry every few hundred ms and
// the sound is cut. Instead the measured tempo stretches the audio (same pitch) to fill real time, so
// it plays continuously at the game's speed. Above ~98% of real time it is a pass-through and the
// ring's rate servo handles drift. A game at full speed that delivers its audio in bursts, or
// stalls once, also looks slow for a few tenths of a second; the queue tells them apart, because only a
// slow game drains it without a long gap, or leaves it short at one delivery after the other. PS2X_AUDIO_STRETCH=0 turns it off.
class Spu2TimeStretch
{
public:
    Spu2TimeStretch()
    {
        const char *v = std::getenv("PS2X_AUDIO_STRETCH");
        m_enabled = !(v && v[0] == '0');
        m_mid.assign(kOverlap * 2u, 0.0f);
    }

    bool enabled() const { return m_enabled; }
    bool stretching() const { return m_stretching; }
    uint64_t timesStarted() const { return m_timesStarted; }

    // Feeds `frames` input frames; calls emit(samples, frames) with the (possibly stretched) output.
    // `fill` = host ring queue / its target latency: a full queue speeds the tempo up (less output),
    // an empty one slows it down, so stretched output tracks the device instead of overflowing.
    // Before it switches off, it brings the queue back to the target without a change of pitch.
    // `now` is a steady clock in seconds. No input is ever dropped: what the stretcher still holds when
    // it switches off is played before the new block.
    template <typename Emit>
    void process(const int16_t *samples, size_t frames, double fill, double now, Emit &&emit)
    {
        const bool wasStretching = m_stretching;
        const double gap = now - m_lastBlock;
        if (gap > kDeliveryGap)
        {
            // A new delivery: until now the queue only drained, so this is its lowest point. After a long
            // gap it may be a single stall; the next delivery tells.
            m_shortDeliveries = fill < kDrainedFill ? m_shortDeliveries + (gap < kStallGap ? 2u : 1u) : 0u;
        }
        m_lastBlock = now;
        measure(frames, fill, now);
        if (wasStretching && !m_stretching)
            flush(emit);
        m_tempo = std::clamp(m_rate * std::clamp(1.0 + 0.6 * (fill - 1.0), 0.7, 1.8), 0.25, 1.3);
        if (!m_stretching)
        {
            emit(samples, frames);
            return;
        }
        const size_t old = m_in.size();
        m_in.resize(old + frames * 2u);
        for (size_t i = 0; i < frames * 2u; ++i)
            m_in[old + i] = static_cast<float>(samples[i]);
        run(emit);
    }

private:
    static constexpr size_t kSeg = 1536u;    // 32 ms segment
    static constexpr size_t kOverlap = 384u; // 8 ms crossfade
    static constexpr size_t kSeek = 384u;    // +-8 ms alignment search
    static constexpr double kSlowRate = 0.97;    // input rate that turns stretching on, with ...
    static constexpr double kDrainedFill = 0.5;  // ... less than this share of the target queued
    static constexpr double kFullRate = 0.985;   // input rate that turns it off, with ...
    static constexpr double kFullFill = 1.15;    // ... the queue not above this share of the target
    static constexpr double kDeliveryGap = 0.005; // seconds without input that separate two deliveries
    static constexpr double kStallGap = 0.08;     // ... and that look like a stall, not a slow game

    // Plays the input that follows the last emitted segment, so pass-through continues at that sample.
    template <typename Emit>
    void flush(Emit &&emit)
    {
        const size_t held = m_in.size() / 2u;
        if (held > m_next)
        {
            const size_t count = held - m_next;
            m_out.resize(count * 2u);
            for (size_t i = 0; i < count * 2u; ++i)
                m_out[i] = toS16(m_in[m_next * 2u + i]);
            emit(m_out.data(), count);
        }
        m_in.clear();
    }

    template <typename Emit>
    void run(Emit &&emit)
    {
        const size_t step = kSeg - kOverlap; // output frames per segment
        for (int guard = 0; guard < 256; ++guard) // a block never needs more; never loop unbounded on the EE thread
        {
            const double nominal = m_pos;
            const size_t lo = nominal > kSeek ? static_cast<size_t>(nominal) - kSeek : 0u;
            // The first segment continues what was played before: nothing to search, so no need to wait.
            const size_t hi = static_cast<size_t>(nominal) + (m_primed ? kSeek : 0u);
            if ((hi + kSeg) * 2u > m_in.size())
                break;
            // Best alignment of the candidate's head with the previous segment's tail (mono, every 2nd frame).
            size_t best = static_cast<size_t>(nominal);
            if (m_primed)
            {
                double bestScore = -1e300;
                const auto consider = [&](size_t k)
                {
                    double corr = 0.0, energy = 1e-9;
                    const float *c = &m_in[k * 2u];
                    for (size_t i = 0; i < kOverlap; i += 2u)
                    {
                        const float a = m_mid[i * 2u] + m_mid[i * 2u + 1u];
                        const float b = c[i * 2u] + c[i * 2u + 1u];
                        corr += static_cast<double>(a) * b;
                        energy += static_cast<double>(b) * b;
                    }
                    const double score = corr / std::sqrt(energy);
                    if (score > bestScore)
                    {
                        bestScore = score;
                        best = k;
                    }
                };
                for (size_t k = lo; k <= hi; k += 2u)
                    consider(k);
                const size_t coarse = best;
                if (coarse > lo)
                    consider(coarse - 1u);
                if (coarse < hi)
                    consider(coarse + 1u);
            }
            m_out.resize(step * 2u);
            const float *c = &m_in[best * 2u];
            for (size_t i = 0; i < kOverlap; ++i)
            {
                const float g = m_primed ? static_cast<float>(i) / static_cast<float>(kOverlap) : 1.0f;
                for (size_t ch = 0; ch < 2u; ++ch)
                    m_out[i * 2u + ch] = toS16(m_mid[i * 2u + ch] * (1.0f - g) + c[i * 2u + ch] * g);
            }
            for (size_t i = kOverlap; i < step; ++i)
                for (size_t ch = 0; ch < 2u; ++ch)
                    m_out[i * 2u + ch] = toS16(c[i * 2u + ch]);
            std::memcpy(m_mid.data(), c + step * 2u, kOverlap * 2u * sizeof(float));
            m_primed = true;
            emit(m_out.data(), step);

            // The nominal position advances on its own (as in SoundTouch): advancing from `best` could
            // pick the same spot again and never consume input.
            m_pos = nominal + static_cast<double>(step) * m_tempo;
            // Drop input that no later search can reach, but keep what follows this segment for flush().
            const size_t drop = std::min(m_pos > kSeek ? static_cast<size_t>(m_pos) - kSeek : 0u, best + step);
            if (drop != 0u)
            {
                m_in.erase(m_in.begin(), m_in.begin() + static_cast<std::ptrdiff_t>(drop * 2u));
                m_pos -= static_cast<double>(drop);
            }
            m_next = best + step - drop;
        }
    }

    static int16_t toS16(float v)
    {
        return static_cast<int16_t>(std::clamp(std::lrint(v), -32768L, 32767L));
    }

    // Input rate against the wall clock, smoothed; hysteresis between pass-through and stretching.
    void measure(size_t frames, double fill, double now)
    {
        if (!m_clockStarted)
        {
            m_clockStarted = true;
            m_lastMeasure = now;
        }
        m_window += frames;
        const double dt = now - m_lastMeasure;
        if (dt < 0.1) // short windows: cutscenes swing between 20 and 45 vps within a second
            return;
        const double rate = static_cast<double>(m_window) / dt / 48000.0;
        m_window = 0u;
        m_lastMeasure = now;
        if (dt > 2.0)
            return; // a stall (loading, debugger): ignore the sample
        // Fast to slow down (a drop cuts audio at once), slower to speed back up.
        const double alpha = 0.4;
        m_rate = m_rateValid ? m_rate * (1.0 - alpha) + rate * alpha : rate;
        m_rateValid = true;
        if (!m_enabled)
            return;
        if (!m_stretching && m_rate < kSlowRate && m_shortDeliveries >= 2u)
        {
            m_stretching = true;
            ++m_timesStarted;
            m_primed = false;
            m_in.clear();
            m_pos = 0.0;
            m_next = 0u;
        }
        else if (m_stretching && m_rate > kFullRate && fill < kFullFill)
        {
            m_stretching = false; // process() plays what is left, then the next blocks pass through
        }
    }

    bool m_enabled = true;
    bool m_stretching = false;
    bool m_primed = false;
    bool m_rateValid = false;
    double m_rate = 1.0;
    double m_tempo = 1.0;
    double m_pos = 0.0;
    size_t m_window = 0u;
    size_t m_next = 0u;       // input frame that continues the last emitted segment
    uint64_t m_timesStarted = 0u;
    uint32_t m_shortDeliveries = 0u; // deliveries in a row that found the queue short
    double m_lastBlock = 0.0;        // seconds
    bool m_clockStarted = false;
    double m_lastMeasure = 0.0; // seconds
    std::vector<float> m_in;  // interleaved stereo input not yet consumed
    std::vector<float> m_mid; // tail of the previous segment (kOverlap frames)
    std::vector<int16_t> m_out;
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
