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
        if (m_shaping.crossfadeFrames != 0u)
        {
            // Crossfade from the last frame played into the new read position.
            startResidual(m_shaping.crossfadeFrames);
            m_fadeInLeft = m_shaping.crossfadeFrames;
            m_fadeInLength = m_shaping.crossfadeFrames;
        }
    }

    // Playback rate: 1.0 within 10% of the target, otherwise up to 5% faster (queue long) or slower
    // (queue short). The rate only moves with the fill level, so steady producers converge quietly.
    double ratio = 1.0;
    if (m_targetLatency != 0u)
    {
        constexpr double kDeadBand = 0.1;
        constexpr double kMaxDeviation = 0.05;
        const double deviation = (static_cast<double>(queued) - static_cast<double>(m_targetLatency)) /
                                 static_cast<double>(m_targetLatency);
        if (deviation > kDeadBand || deviation < -kDeadBand)
            ratio = 1.0 + std::clamp(deviation, -1.0, 1.0) * kMaxDeviation;
    }

    size_t produced = 0u;
    double phase = (ratio == 1.0) ? 0.0 : m_phase;
    while (produced < frames)
    {
        const size_t base = static_cast<size_t>(phase);
        const double frac = phase - static_cast<double>(base);
        if (base >= queued || (frac > 0.0 && base + 1u >= queued))
            break;
        const size_t index0 = (read + base) % m_capacity;
        const size_t index1 = (read + base + 1u) % m_capacity;
        for (size_t channel = 0; channel < 2u; ++channel)
        {
            const int16_t s0 = m_samples[index0 * 2u + channel];
            const int16_t s1 = (frac > 0.0) ? m_samples[index1 * 2u + channel] : s0;
            out[produced * 2u + channel] = static_cast<int16_t>(std::lrint(s0 + (s1 - s0) * frac));
        }
        ++produced;
        phase += ratio;
    }
    size_t consumed = static_cast<size_t>(phase);
    if (consumed > queued)
        consumed = queued;
    m_phase = (ratio == 1.0) ? 0.0 : phase - static_cast<double>(consumed);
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
    // 250 ms of headroom, 40 ms to restart, playback rate held around 100 ms of queue, and never more
    // than 200 ms behind the game. A 5% rate swing covers the few percent the IOP's emulated 48 kHz
    // drifts from the device (fast at the title, slow when the EE misses vblanks) without cutting audio.
    constexpr size_t kRingFrames = kSpu2SampleRate / 2u; // 500 ms
    constexpr size_t kPrebufferFrames = kSpu2SampleRate / 25u;
    constexpr size_t kTargetLatencyFrames = kSpu2SampleRate * 3u / 20u; // 150 ms: cutscenes stall up to ~150 ms between audio blocks
    constexpr size_t kMaxLatencyFrames = kSpu2SampleRate * 2u / 5u; // 400 ms

    // Declick: 5 ms fade-in on every (re)start, 2 ms ramp to silence on an underrun, 3 ms crossfade
    // across skipped audio. The first start pre-rolls the 100 ms target. Repeated underruns (a guest
    // slower than real time) grow the 40 ms restart threshold to 80 and 160 ms; each 5 s of clean
    // playback halves it back.
    Spu2RingShaping hostRingShaping()
    {
        Spu2RingShaping shaping;
        shaping.fadeInFrames = kSpu2SampleRate / 200u;
        shaping.fadeOutFrames = kSpu2SampleRate / 500u;
        shaping.crossfadeFrames = kSpu2SampleRate / 1000u * 3u;
        shaping.firstStartFrames = kTargetLatencyFrames;
        shaping.maxRestartFrames = kPrebufferFrames * 4u;
        shaping.decayFrames = kSpu2SampleRate * 5u;
        return shaping;
    }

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
    Spu2FrameRing ring{kRingFrames, kPrebufferFrames, kMaxLatencyFrames, kTargetLatencyFrames, hostRingShaping()};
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
    // Time-stretch for a guest slower than real time (PCSX2's approach, SoundTouch-style WSOLA): when the
    // game produces audio at, say, 30/60 of real time, the ring would run dry every few hundred ms and
    // the sound is cut. Instead the measured tempo stretches the audio (same pitch) to fill real time, so
    // it plays continuously at the game's speed. Above ~97% of real time it is a pass-through and the
    // ring's +-5% servo handles drift as before. PS2X_AUDIO_STRETCH=0 turns it off.
    class Spu2TimeStretch
    {
    public:
        Spu2TimeStretch()
        {
            const char *v = std::getenv("PS2X_AUDIO_STRETCH");
            m_enabled = !(v && v[0] == '0');
            m_mid.assign(kOverlap * 2u, 0.0f);
            m_lastMeasure = std::chrono::steady_clock::now();
        }

        bool enabled() const { return m_enabled; }

        // Feeds `frames` input frames; calls emit(samples, frames) with the (possibly stretched) output.
        // `fill` = host ring queue / its target latency: a full queue speeds the tempo up (less output),
        // an empty one slows it down, so stretched output tracks the device instead of overflowing.
        template <typename Emit>
        void process(const int16_t *samples, size_t frames, double fill, Emit &&emit)
        {
            measure(frames);
            m_tempo = std::clamp(m_rate * std::clamp(1.0 + 0.6 * (fill - 1.0), 0.7, 1.8), 0.25, 1.0);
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

        template <typename Emit>
        void run(Emit &&emit)
        {
            const size_t step = kSeg - kOverlap; // output frames per segment
            for (int guard = 0; guard < 256; ++guard) // a block never needs more; never loop unbounded on the EE thread
            {
                const double nominal = m_pos;
                const size_t lo = nominal > kSeek ? static_cast<size_t>(nominal) - kSeek : 0u;
                const size_t hi = static_cast<size_t>(nominal) + kSeek;
                if ((hi + kSeg) * 2u > m_in.size())
                    break;
                // Best alignment of the candidate's head with the previous segment's tail (mono, every 2nd frame).
                size_t best = static_cast<size_t>(nominal);
                if (m_primed)
                {
                    double bestScore = -1e300;
                    for (size_t k = lo; k <= hi; k += 2u)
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
                    }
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
                // Drop input that no later search can reach.
                const size_t drop = m_pos > kSeek ? static_cast<size_t>(m_pos) - kSeek : 0u;
                if (drop != 0u)
                {
                    m_in.erase(m_in.begin(), m_in.begin() + static_cast<std::ptrdiff_t>(std::min(drop * 2u, m_in.size())));
                    m_pos -= static_cast<double>(drop);
                }
            }
        }

        static int16_t toS16(float v)
        {
            return static_cast<int16_t>(std::clamp(std::lrint(v), -32768L, 32767L));
        }

        // Input rate against the wall clock, smoothed; hysteresis between pass-through and stretching.
        void measure(size_t frames)
        {
            m_window += frames;
            const auto now = std::chrono::steady_clock::now();
            const double dt = std::chrono::duration<double>(now - m_lastMeasure).count();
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
            if (!m_stretching && m_rate < 0.94)
            {
                m_stretching = true;
                m_primed = false;
                m_in.clear();
                m_pos = 0.0;
            }
            else if (m_stretching && m_rate > 0.97)
            {
                m_stretching = false; // the next blocks pass through; the ring's crossfade covers the seam
                m_in.clear();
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
        std::chrono::steady_clock::time_point m_lastMeasure;
        std::vector<float> m_in;  // interleaved stereo input not yet consumed
        std::vector<float> m_mid; // tail of the previous segment (kOverlap frames)
        std::vector<int16_t> m_out;
    };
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
        const double fill = static_cast<double>(m_impl->ring.available()) / static_cast<double>(kTargetLatencyFrames);
        stretch.process(samples, frames, fill, [this](const int16_t *s, size_t n) { m_impl->ring.push(s, n); });
    }
}
