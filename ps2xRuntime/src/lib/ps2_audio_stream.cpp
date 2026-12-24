#include "ps2_audio_stream.h"

#include "ps2_host_backend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

Spu2FrameRing::Spu2FrameRing(size_t capacityFrames, size_t prebufferFrames, size_t maxLatencyFrames, size_t targetLatencyFrames,
                             const Spu2RingShaping &shaping)
    : m_shaping(shaping),
      m_samples((capacityFrames + 1u) * 2u),
      m_capacity(capacityFrames + 1u),
      m_prebuffer(std::min(prebufferFrames, capacityFrames)),
      m_maxLatency(std::min(maxLatencyFrames, capacityFrames)),
      m_targetLatency(std::min(targetLatencyFrames, capacityFrames)),
      m_restartPrebuffer(m_prebuffer),
      m_maxRestartPrebuffer(std::max(m_prebuffer, std::min(shaping.maxRestartFrames, capacityFrames)))
{
}

size_t Spu2FrameRing::available() const noexcept
{
    const size_t write = m_writeIndex.load(std::memory_order_acquire);
    const size_t read = m_readIndex.load(std::memory_order_acquire);
    return (write + m_capacity - read) % m_capacity;
}

size_t Spu2FrameRing::push(const int16_t *samples, size_t frames)
{
    const size_t write = m_writeIndex.load(std::memory_order_relaxed);
    const size_t read = m_readIndex.load(std::memory_order_acquire);
    const size_t free = m_capacity - 1u - (write + m_capacity - read) % m_capacity;
    const size_t count = std::min(frames, free);
    for (size_t i = 0; i < count;)
    {
        const size_t index = (write + i) % m_capacity;
        const size_t run = std::min(count - i, m_capacity - index);
        std::memcpy(&m_samples[index * 2u], samples + i * 2u, run * 2u * sizeof(int16_t));
        i += run;
    }

    if (count != 0u)
    {
        // Frames were dropped before this block: blend it in from the last stored frame so the gap
        // is a short crossfade, not a step. The frames are not published yet, so this is race-free.
        if (m_pushDropped && m_shaping.crossfadeFrames != 0u)
        {
            const size_t n = std::min<size_t>(count, m_shaping.crossfadeFrames);
            for (size_t i = 0; i < n; ++i)
            {
                const float g = static_cast<float>(i + 1u) / static_cast<float>(n + 1u);
                const size_t index = (write + i) % m_capacity;
                for (size_t channel = 0; channel < 2u; ++channel)
                {
                    int16_t &s = m_samples[index * 2u + channel];
                    s = static_cast<int16_t>(std::lrint(m_pushLast[channel] * (1.0f - g) + s * g));
                }
            }
        }
        m_pushDropped = false;
        const size_t lastIndex = (write + count - 1u) % m_capacity;
        m_pushLast[0] = m_samples[lastIndex * 2u];
        m_pushLast[1] = m_samples[lastIndex * 2u + 1u];
    }
    if (count < frames)
    {
        m_pushDropped = true;
        m_overflowFrames.fetch_add(frames - count, std::memory_order_relaxed);
    }

    m_writeIndex.store((write + count) % m_capacity, std::memory_order_release);
    return count;
}

void Spu2FrameRing::startResidual(uint32_t frames)
{
    m_residualLeft = frames;
    m_residualLength = frames;
    m_residual[0] = m_last[0];
    m_residual[1] = m_last[1];
}

void Spu2FrameRing::shapeFrames(int16_t *out, size_t begin, size_t end, bool silent)
{
    if (begin >= end)
        return;
    if (m_fadeInLeft == 0u && m_residualLeft == 0u)
    {
        if (silent)
            std::memset(out + begin * 2u, 0, (end - begin) * 2u * sizeof(int16_t));
        m_last[0] = out[(end - 1u) * 2u];
        m_last[1] = out[(end - 1u) * 2u + 1u];
        return;
    }
    for (size_t i = begin; i < end; ++i)
    {
        const float gain = m_fadeInLeft != 0u
                               ? 1.0f - static_cast<float>(m_fadeInLeft) / static_cast<float>(m_fadeInLength)
                               : 1.0f;
        const float residualWeight = m_residualLeft != 0u
                                         ? static_cast<float>(m_residualLeft) / static_cast<float>(m_residualLength)
                                         : 0.0f;
        for (size_t channel = 0; channel < 2u; ++channel)
        {
            const float input = silent ? 0.0f : static_cast<float>(out[i * 2u + channel]);
            const float value = input * gain + m_residual[channel] * residualWeight;
            const long rounded = std::clamp(std::lrint(value), -32768L, 32767L);
            out[i * 2u + channel] = static_cast<int16_t>(rounded);
        }
        if (m_fadeInLeft != 0u)
            --m_fadeInLeft;
        if (m_residualLeft != 0u)
            --m_residualLeft;
    }
    m_last[0] = out[(end - 1u) * 2u];
    m_last[1] = out[(end - 1u) * 2u + 1u];
}

Spu2FrameRing::QueueStats Spu2FrameRing::takeQueueStats() noexcept
{
    const uint64_t count = m_statCount.exchange(0u, std::memory_order_relaxed);
    const uint64_t sum = m_statSum.exchange(0u, std::memory_order_relaxed);
    const uint64_t lowest = m_statLowest.exchange(UINT64_MAX, std::memory_order_relaxed);
    return {lowest == UINT64_MAX ? 0u : lowest, count != 0u ? sum / count : 0u};
}

double Spu2FrameRing::nextRatio(size_t queued, size_t frames)
{
    if (m_targetLatency == 0u)
        return 1.0;

    constexpr double kAverageFrames = 24000.0; // 0.5 s: spans the bursts of a game down to a few fps
    constexpr double kBand = 0.25;             // start correcting this far from the target ...
    constexpr double kSettled = 0.05;          // ... and stop when back this close
    constexpr double kGentle = 0.005;          // 0.5% (9 cents) for small deviations
    constexpr double kMaxFast = 0.05;          // from 75% above the target
    constexpr double kMaxSlow = 0.02;          // from 75% below it; a slower game is time-stretched instead
    constexpr double kHoming = 0.0005;         // walks the read position back onto a whole frame

    const double target = static_cast<double>(m_targetLatency);
    const bool first = !m_servoStarted;
    if (first)
        m_queueAverage = static_cast<double>(queued);
    else
        m_queueAverage += (static_cast<double>(queued) - m_queueAverage) *
                          std::min(1.0, static_cast<double>(frames) / kAverageFrames);
    m_servoStarted = true;

    const double deviation = (m_queueAverage - target) / target;
    const double distance = std::abs(deviation);
    const int side = deviation > 0.0 ? 1 : -1;
    if (distance > kBand)
        m_correction = side;
    else if (distance < kSettled || side != m_correction)
        m_correction = 0;

    double goal = 1.0;
    if (m_correction != 0)
    {
        const double strength = std::clamp((distance - kBand) / 0.5, 0.0, 1.0);
        const double most = m_correction > 0 ? kMaxFast : kMaxSlow;
        goal += m_correction * (kGentle + (most - kGentle) * strength);
    }
    if (first)
    {
        m_ratio = goal; // playback starts from silence: no glide needed
    }
    else
    {
        // Glide: 2% per second, 10% per second when the queue is far off.
        const double slew = (distance > 0.5 ? 0.1 : 0.02) * static_cast<double>(frames) / 48000.0;
        m_ratio += std::clamp(goal - m_ratio, -slew, slew);
    }
    // At rate 1 between two frames every sample would stay interpolated; creep to the next whole frame.
    if (m_correction == 0 && std::abs(m_ratio - 1.0) < kHoming)
        m_ratio = m_phase == 0.0 ? 1.0 : 1.0 + (m_phase >= 0.5 ? kHoming : -kHoming);
    return m_ratio;
}

size_t Spu2FrameRing::pop(int16_t *out, size_t frames)
{
    size_t read = m_readIndex.load(std::memory_order_relaxed);
    const size_t write = m_writeIndex.load(std::memory_order_acquire);
    size_t queued = (write + m_capacity - read) % m_capacity;

    if (m_starving)
    {
        // The first start pre-rolls up to the target; restarts use the adaptive threshold.
        size_t threshold = m_restartPrebuffer;
        if (!m_hasStarted && m_shaping.firstStartFrames != 0u)
            threshold = std::min(std::max(m_shaping.firstStartFrames, m_prebuffer), m_maxLatency);
        if (queued < threshold)
        {
            shapeFrames(out, 0u, frames, true); // finishes any fade-out still in progress
            return 0u;
        }
        m_starving = false;
        m_hasStarted = true;
        m_fadeInLeft = m_shaping.fadeInFrames;
        m_fadeInLength = m_shaping.fadeInFrames;
    }

    if (queued > m_maxLatency)
    {
        // Skip to the target (when set) so the rate servo does not then have to race a full queue down.
        const size_t keep = (m_targetLatency != 0u) ? std::min(m_targetLatency, m_maxLatency) : m_maxLatency;
        m_latencyDroppedFrames.fetch_add(queued - keep, std::memory_order_relaxed);
        read = (read + queued - keep) % m_capacity;
        queued = keep;
        m_phase = 0.0;
        m_servoStarted = false;
        if (m_shaping.crossfadeFrames != 0u)
        {
            // Crossfade from the last frame played into the new read position.
            startResidual(m_shaping.crossfadeFrames);
            m_fadeInLeft = m_shaping.crossfadeFrames;
            m_fadeInLength = m_shaping.crossfadeFrames;
        }
    }

    m_statCount.fetch_add(1u, std::memory_order_relaxed);
    m_statSum.fetch_add(queued, std::memory_order_relaxed);
    if (queued < m_statLowest.load(std::memory_order_relaxed))
        m_statLowest.store(queued, std::memory_order_relaxed);

    double ratio = nextRatio(queued, frames);
    const bool homing = m_correction == 0 && std::abs(ratio - 1.0) < 0.001;

    size_t produced = 0u;
    uint64_t resampled = 0u;
    double phase = m_phase;
    while (produced < frames)
    {
        const size_t base = static_cast<size_t>(phase);
        const double frac = phase - static_cast<double>(base);
        if (base >= queued || (frac > 0.0 && base + 1u >= queued))
            break;
        const size_t index0 = (read + base) % m_capacity;
        if (frac == 0.0)
        {
            out[produced * 2u] = m_samples[index0 * 2u];
            out[produced * 2u + 1u] = m_samples[index0 * 2u + 1u];
        }
        else
        {
            // Four-point Hermite: keeps the treble that a straight line between two samples loses. The
            // slot before the read position still holds the last consumed frame (the producer always
            // leaves one slot free); past the queue's end the newest frame repeats.
            const size_t indexBefore = (index0 + m_capacity - 1u) % m_capacity;
            const size_t index1 = (index0 + 1u) % m_capacity;
            const size_t index2 = base + 2u < queued ? (index0 + 2u) % m_capacity : index1;
            const double x = frac;
            for (size_t channel = 0; channel < 2u; ++channel)
            {
                const double before = m_samples[indexBefore * 2u + channel];
                const double s0 = m_samples[index0 * 2u + channel];
                const double s1 = m_samples[index1 * 2u + channel];
                const double s2 = m_samples[index2 * 2u + channel];
                const double c1 = 0.5 * (s1 - before);
                const double c2 = before - 2.5 * s0 + 2.0 * s1 - 0.5 * s2;
                const double c3 = 0.5 * (s2 - before) + 1.5 * (s0 - s1);
                const long value = std::lrint(((c3 * x + c2) * x + c1) * x + s0);
                out[produced * 2u + channel] = static_cast<int16_t>(std::clamp(value, -32768L, 32767L));
            }
            ++resampled;
        }
        ++produced;
        phase += ratio;
        if (homing && ratio != 1.0)
        {
            const size_t advanced = static_cast<size_t>(phase) - base;
            if (advanced != 1u)
            {
                phase = static_cast<double>(base + (advanced == 0u ? 1u : 2u)); // a whole frame again:
                ratio = 1.0;                                                    // untouched samples from here on
                m_ratio = 1.0;
            }
        }
    }
    if (resampled != 0u)
        m_resampledFrames.fetch_add(resampled, std::memory_order_relaxed);
    size_t consumed = static_cast<size_t>(phase);
    if (consumed > queued)
        consumed = queued;
    m_phase = phase - static_cast<double>(consumed);
    m_readIndex.store((read + consumed) % m_capacity, std::memory_order_release);

    shapeFrames(out, 0u, produced, false);

    if (produced < frames)
    {
        // Ramp from the last sample played down to silence instead of stepping to 0.
        m_fadeInLeft = 0u;
        startResidual(m_shaping.fadeOutFrames);
        shapeFrames(out, produced, frames, true);
        m_starving = true;
        m_phase = 0.0;
        m_servoStarted = false;
        m_underruns.fetch_add(1u, std::memory_order_relaxed);

        // Repeated underruns (a guest running slower than real time) double the restart threshold up
        // to its ceiling: fewer, longer clean segments instead of a buzz of short ones.
        if (m_recentUnderrun)
            m_restartPrebuffer = std::min(m_restartPrebuffer * 2u, m_maxRestartPrebuffer);
        m_recentUnderrun = true;
        m_cleanFrames = 0u;
    }
    else if (m_shaping.decayFrames != 0u)
    {
        // Stable playback slowly gives the extra latency back, one halving per decay period.
        m_cleanFrames += frames;
        if (m_cleanFrames >= m_shaping.decayFrames)
        {
            m_cleanFrames = 0u;
            if (m_restartPrebuffer > m_prebuffer)
                m_restartPrebuffer = std::max(m_prebuffer, m_restartPrebuffer / 2u);
            else
                m_recentUnderrun = false;
        }
    }
    return produced;
}

namespace
{
    constexpr unsigned int kSpu2SampleRate = 48000u;
    // 40 ms to restart, playback rate held around the target queue (150 ms: cutscenes stall up to ~150 ms
    // between audio blocks), and never more than 400 ms behind the game. PS2X_AUDIO_LATENCY_MS sets the
    // target: lower brings the sound closer to the picture, too low makes stalls audible.
    constexpr size_t kRingFrames = kSpu2SampleRate / 2u; // 500 ms
    constexpr size_t kPrebufferFrames = kSpu2SampleRate / 25u;
    constexpr size_t kMaxLatencyFrames = kSpu2SampleRate * 2u / 5u; // 400 ms

    size_t targetLatencyFrames()
    {
        static const size_t frames = []
        {
            const char *text = std::getenv("PS2X_AUDIO_LATENCY_MS");
            const long ms = text != nullptr && *text != '\0' ? std::strtol(text, nullptr, 10) : 150L;
            return static_cast<size_t>(std::clamp(ms, 40L, 300L)) * kSpu2SampleRate / 1000u;
        }();
        return frames;
    }

    // Declick: 5 ms fade-in on every (re)start, 2 ms ramp to silence on an underrun, 3 ms crossfade
    // across skipped audio. The first start pre-rolls the target. Repeated underruns (a guest
    // slower than real time) grow the 40 ms restart threshold to 80 and 160 ms; each 5 s of clean
    // playback halves it back.
    Spu2RingShaping hostRingShaping()
    {
        Spu2RingShaping shaping;
        shaping.fadeInFrames = kSpu2SampleRate / 200u;
        shaping.fadeOutFrames = kSpu2SampleRate / 500u;
        shaping.crossfadeFrames = kSpu2SampleRate / 1000u * 3u;
        shaping.firstStartFrames = targetLatencyFrames();
        shaping.maxRestartFrames = kPrebufferFrames * 4u;
        shaping.decayFrames = kSpu2SampleRate * 5u;
        return shaping;
    }

    // raylib pans every stream; at the centre its pan law (0.5 * pan * (3 - pan * pan), pan = 0.5) plays both
    // sides at 0.6875, 3.25 dB below the samples it is given. This undoes it: full scale in, full scale out.
    constexpr float kStreamGain = 1.0f / 0.6875f;

    // raylib audio callbacks carry no user pointer.
    std::atomic<Spu2FrameRing *> g_activeRing{nullptr};

#if !defined(PLATFORM_VITA)
    void fillHostAudio(void *buffer, unsigned int frames)
    {
        Spu2FrameRing *ring = g_activeRing.load(std::memory_order_acquire);
        if (!ring)
        {
            std::memset(buffer, 0, static_cast<size_t>(frames) * 2u * sizeof(int16_t));
            return;
        }
        ring->pop(static_cast<int16_t *>(buffer), frames);
    }
#endif
}

namespace
{
    std::atomic<uint64_t> g_pushedFrames{0};
}

uint64_t spu2AudioPushedFrames()
{
    return g_pushedFrames.load(std::memory_order_relaxed);
}

uint64_t spu2AudioUnderruns()
{
    const Spu2FrameRing *ring = g_activeRing.load(std::memory_order_acquire);
    return ring ? ring->underruns() : 0u;
}

uint64_t spu2AudioLatencyDroppedFrames()
{
    const Spu2FrameRing *ring = g_activeRing.load(std::memory_order_acquire);
    return ring ? ring->latencyDroppedFrames() + ring->overflowFrames() : 0u;
}

struct Spu2AudioOutput::Impl
{
    Spu2FrameRing ring{kRingFrames, kPrebufferFrames, kMaxLatencyFrames, targetLatencyFrames(), hostRingShaping()};
    bool started = false;
    bool unavailable = false;
#if !defined(PLATFORM_VITA)
    AudioStream stream{};
#endif

    void start()
    {
#if defined(PLATFORM_VITA)
        unavailable = true;
#else
        // The device is opened with the window; until then audio is dropped, like on a muted TV.
        if (!IsAudioDeviceReady())
            return;
        stream = LoadAudioStream(kSpu2SampleRate, 16u, 2u);
        if (!IsAudioStreamValid(stream))
        {
            unavailable = true;
            return;
        }
        g_activeRing.store(&ring, std::memory_order_release);
        SetAudioStreamCallback(stream, &fillHostAudio);
        SetAudioStreamVolume(stream, kStreamGain);
        PlayAudioStream(stream);
        started = true;
#endif
    }

    ~Impl()
    {
#if !defined(PLATFORM_VITA)
        if (started)
        {
            StopAudioStream(stream);
            g_activeRing.store(nullptr, std::memory_order_release);
            UnloadAudioStream(stream);
        }
#endif
    }
};

Spu2AudioOutput::Spu2AudioOutput() : m_impl(std::make_unique<Impl>())
{
}

Spu2AudioOutput::~Spu2AudioOutput() = default;

namespace
{
    // PS2X_AUDIO_CAPTURE=<file.wav> records the SPU2 mix as the runtime produces it, independent
    // of the host device, so audio regressions can be compared offline.
    class Spu2WavCapture
    {
    public:
        Spu2WavCapture()
        {
            const char *path = std::getenv("PS2X_AUDIO_CAPTURE");
            if (!path || !*path)
                return;
            m_file = std::fopen(path, "wb");
            if (!m_file)
            {
                std::fprintf(stderr, "[audio] PS2X_AUDIO_CAPTURE: cannot open '%s' for writing\n", path);
                return;
            }
            writeHeader();
        }

        ~Spu2WavCapture()
        {
            if (m_file)
                std::fclose(m_file);
        }

        void append(const int16_t *samples, size_t frames)
        {
            if (!m_file || frames == 0u)
                return;
            std::fwrite(samples, sizeof(int16_t) * 2u, frames, m_file);
            m_dataBytes += static_cast<uint32_t>(frames * sizeof(int16_t) * 2u);
            // Keep the header valid so a killed process still leaves a playable file.
            writeHeader();
            std::fseek(m_file, 0, SEEK_END);
        }

    private:
        static void put32(uint8_t *p, uint32_t v)
        {
            p[0] = static_cast<uint8_t>(v);
            p[1] = static_cast<uint8_t>(v >> 8u);
            p[2] = static_cast<uint8_t>(v >> 16u);
            p[3] = static_cast<uint8_t>(v >> 24u);
        }

        void writeHeader()
        {
            uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                             16, 0, 0, 0, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 16, 0,
                             'd', 'a', 't', 'a', 0, 0, 0, 0};
            put32(h + 4, 36u + m_dataBytes);
            put32(h + 24, kSpu2SampleRate);
            put32(h + 28, kSpu2SampleRate * 4u);
            put32(h + 40, m_dataBytes);
            std::fseek(m_file, 0, SEEK_SET);
            std::fwrite(h, 1, sizeof(h), m_file);
        }

        std::FILE *m_file = nullptr;
        uint32_t m_dataBytes = 0u;
    };
}

namespace
{
    // With PS2X_PERF_LOG, every 5 s: what the listener gets that the other counters do not show. The
    // queue is the delay between the game and the device; its lowest value is the margin left before a
    // gap, i.e. how far PS2X_AUDIO_LATENCY_MS could go down.
    void logQueue(Spu2FrameRing &ring, const Spu2TimeStretch &stretch, double now)
    {
        static const bool enabled = std::getenv("PS2X_PERF_LOG") != nullptr;
        static double last = now;
        static uint64_t resampled = 0u;
        static uint64_t stretched = 0u;
        if (!enabled || now - last < 5.0)
            return;
        const Spu2FrameRing::QueueStats queue = ring.takeQueueStats();
        const uint64_t resampledNow = ring.resampledFrames();
        std::fprintf(stderr, "[audio] queue_avg_ms=%llu queue_min_ms=%llu resampled_pct=%.1f stretch_starts=%llu stretching=%d\n",
                     static_cast<unsigned long long>(queue.average / 48u), static_cast<unsigned long long>(queue.lowest / 48u),
                     100.0 * static_cast<double>(resampledNow - resampled) / ((now - last) * kSpu2SampleRate),
                     static_cast<unsigned long long>(stretch.timesStarted() - stretched), stretch.stretching() ? 1 : 0);
        last = now;
        resampled = resampledNow;
        stretched = stretch.timesStarted();
    }
}

void Spu2AudioOutput::submit(const int16_t *samples, size_t frames)
{
    static Spu2WavCapture capture;
    static Spu2TimeStretch stretch;
    capture.append(samples, frames);
    if (!m_impl->started && !m_impl->unavailable)
        m_impl->start();
    if (m_impl->started)
    {
        g_pushedFrames.fetch_add(frames, std::memory_order_relaxed); // guest rate, as the perf log reports
        const double fill = static_cast<double>(m_impl->ring.available()) / static_cast<double>(targetLatencyFrames());
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        stretch.process(samples, frames, fill, now, [this](const int16_t *s, size_t n) { m_impl->ring.push(s, n); });
        logQueue(m_impl->ring, stretch, now);
    }
}
