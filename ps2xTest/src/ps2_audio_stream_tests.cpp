#include "MiniTest.h"
#include "ps2_audio_stream.h"
#include "ps2x/iop/iop_subsystem.h"
#include "../../ps2xIOP/tests/iop_compat_test_support.h"

#include <vector>

namespace
{
    std::vector<int16_t> rampFrames(size_t frames, int16_t first)
    {
        std::vector<int16_t> samples(frames * 2u);
        for (size_t i = 0; i < frames; ++i)
        {
            samples[i * 2u] = static_cast<int16_t>(first + static_cast<int16_t>(i));
            samples[i * 2u + 1u] = static_cast<int16_t>(-(first + static_cast<int16_t>(i)));
        }
        return samples;
    }

    std::vector<int16_t> constantFrames(size_t frames, int16_t value)
    {
        return std::vector<int16_t>(frames * 2u, value);
    }
}

void register_ps2_audio_stream_tests()
{
    MiniTest::Case("Spu2FrameRing", [](TestCase &tc)
    {
        tc.Run("playback waits for the prebuffer, then keeps frame order", [](TestCase &t)
        {
            Spu2FrameRing ring(64u, 8u, 64u);
            std::vector<int16_t> out(8u, 7);
            const std::vector<int16_t> first = rampFrames(4u, 100);
            ring.push(first.data(), 4u);
            t.Equals(ring.pop(out.data(), 4u), size_t{0}, "a short queue must not start playback");
            t.Equals(out[0], int16_t{0}, "waiting for the prebuffer plays silence");

            const std::vector<int16_t> second = rampFrames(4u, 104);
            ring.push(second.data(), 4u);
            t.Equals(ring.pop(out.data(), 4u), size_t{4}, "a full prebuffer starts playback");
            t.Equals(out[0], int16_t{100}, "the oldest frame plays first");
            t.Equals(out[1], int16_t{-100}, "channels stay interleaved");
            t.Equals(out[6], int16_t{103}, "frames come out in order");
        });

        tc.Run("an underrun pads silence and rebuffers before resuming", [](TestCase &t)
        {
            Spu2FrameRing ring(64u, 8u, 64u);
            const std::vector<int16_t> frames = rampFrames(10u, 1);
            ring.push(frames.data(), 10u);
            std::vector<int16_t> out(32u, 7);
            t.Equals(ring.pop(out.data(), 16u), size_t{10}, "every queued frame should play");
            t.Equals(out[19], int16_t{-10}, "the last queued frame is intact");
            t.Equals(out[20], int16_t{0}, "the missing tail is silence");
            t.Equals(ring.underruns(), uint64_t{1}, "running dry is counted");

            const std::vector<int16_t> trickle = rampFrames(2u, 50);
            ring.push(trickle.data(), 2u);
            t.Equals(ring.pop(out.data(), 2u), size_t{0}, "a trickle after an underrun must wait for the prebuffer");
        });

        tc.Run("a queue far above its target plays faster, far below it slower, and near it unchanged", [](TestCase &t)
        {
            Spu2FrameRing ring(4096u, 8u, 4096u, 64u);
            const std::vector<int16_t> frames = rampFrames(256u, 0);
            ring.push(frames.data(), 256u);
            std::vector<int16_t> out(200u);
            t.Equals(ring.pop(out.data(), 100u), size_t{100}, "the callback is always filled");
            const size_t afterFast = ring.available();
            t.IsTrue(afterFast >= 150u && afterFast <= 152u, "a queue four times the target is consumed 5% faster than it plays");
            t.IsTrue(out[0] == 0 && out[2] > out[0] && out[198] > out[2], "faster playback keeps the ramp monotonic");

            Spu2FrameRing low(4096u, 8u, 4096u, 64u);
            low.push(frames.data(), 40u);
            t.Equals(low.pop(out.data(), 32u), size_t{32}, "the callback is filled from a short queue");
            t.Equals(low.available(), size_t{9}, "a queue below the target is stretched: 32 frames out, 31 consumed");

            Spu2FrameRing near(4096u, 8u, 4096u, 64u);
            near.push(frames.data(), 66u);
            t.Equals(near.pop(out.data(), 16u), size_t{16}, "playback starts");
            t.Equals(out[30], int16_t{15}, "within the dead band samples pass through untouched");
            t.Equals(near.available(), size_t{50}, "within the dead band one frame is consumed per frame played");
        });

        tc.Run("a full ring drops new frames and a long queue is trimmed to the latency cap", [](TestCase &t)
        {
            Spu2FrameRing ring(16u, 1u, 8u);
            const std::vector<int16_t> frames = rampFrames(20u, 0);
            t.Equals(ring.push(frames.data(), 20u), size_t{16}, "frames beyond capacity are dropped");
            std::vector<int16_t> out(8u);
            t.Equals(ring.pop(out.data(), 4u), size_t{4}, "playback starts");
            t.Equals(out[0], int16_t{8}, "audio more than the latency cap behind is skipped");
            t.Equals(ring.overflowFrames(), uint64_t{4}, "frames dropped on a full ring are counted");
        });
    });

    MiniTest::Case("Spu2FrameRingShaping", [](TestCase &tc)
    {
        tc.Run("the first start pre-rolls to its own threshold and fades in", [](TestCase &t)
        {
            Spu2RingShaping shaping;
            shaping.fadeInFrames = 4u;
            shaping.firstStartFrames = 32u;
            Spu2FrameRing ring(128u, 8u, 64u, 32u, shaping);
            std::vector<int16_t> out(16u, 7);
            const std::vector<int16_t> frames = constantFrames(16u, 1000);
            ring.push(frames.data(), 16u);
            t.Equals(ring.pop(out.data(), 8u), size_t{0}, "the restart prebuffer is not enough for the first start");
            t.Equals(out[0], int16_t{0}, "pre-roll plays silence");
            ring.push(frames.data(), 16u);
            t.Equals(ring.pop(out.data(), 8u), size_t{8}, "a full pre-roll starts playback");
            t.Equals(out[0], int16_t{0}, "the fade-in starts at silence");
            t.Equals(out[2], int16_t{250}, "the fade-in ramps up");
            t.Equals(out[7], int16_t{750}, "the fade-in ramps up on both channels");
            t.Equals(out[8], int16_t{1000}, "after the fade-in the signal is untouched");
        });

        tc.Run("an underrun ramps down to silence and the restart fades in", [](TestCase &t)
        {
            Spu2RingShaping shaping;
            shaping.fadeInFrames = 4u;
            shaping.fadeOutFrames = 4u;
            Spu2FrameRing ring(128u, 8u, 128u, 0u, shaping);
            const std::vector<int16_t> frames = constantFrames(8u, 1000);
            ring.push(frames.data(), 8u);
            std::vector<int16_t> out(32u, 7);
            t.Equals(ring.pop(out.data(), 14u), size_t{8}, "every queued frame plays");
            t.Equals(out[14], int16_t{1000}, "the last queued frame is intact");
            t.Equals(out[16], int16_t{1000}, "the tail starts at the last sample");
            t.Equals(out[18], int16_t{750}, "the tail ramps down");
            t.Equals(out[22], int16_t{250}, "the tail keeps ramping");
            t.Equals(out[24], int16_t{0}, "the tail ends in silence");
            t.Equals(ring.underruns(), uint64_t{1}, "running dry is counted");

            ring.push(frames.data(), 8u);
            t.Equals(ring.pop(out.data(), 8u), size_t{8}, "a full restart prebuffer resumes playback");
            t.Equals(out[0], int16_t{0}, "the restart fades in from silence");
            t.Equals(out[4], int16_t{500}, "the restart ramps up");
            t.Equals(out[14], int16_t{1000}, "after the fade-in the signal is untouched");
        });

        tc.Run("a tail cut short by the callback continues into the next callback", [](TestCase &t)
        {
            Spu2RingShaping shaping;
            shaping.fadeOutFrames = 4u;
            Spu2FrameRing ring(128u, 2u, 128u, 0u, shaping);
            const std::vector<int16_t> frames = constantFrames(2u, 800);
            ring.push(frames.data(), 2u);
            std::vector<int16_t> out(16u, 7);
            t.Equals(ring.pop(out.data(), 4u), size_t{2}, "both frames play");
            t.Equals(out[4], int16_t{800}, "the tail starts at the last sample");
            t.Equals(out[6], int16_t{600}, "the tail ramps down");
            t.Equals(ring.pop(out.data(), 4u), size_t{0}, "the ring is still starving");
            t.Equals(out[0], int16_t{400}, "the ramp continues where it stopped");
            t.Equals(out[2], int16_t{200}, "the ramp keeps going");
            t.Equals(out[4], int16_t{0}, "then silence");
        });

        tc.Run("repeated underruns grow the restart threshold to its ceiling and stable playback shrinks it", [](TestCase &t)
        {
            Spu2RingShaping shaping;
            shaping.maxRestartFrames = 32u;
            shaping.decayFrames = 16u;
            Spu2FrameRing ring(4096u, 8u, 4096u, 0u, shaping);
            std::vector<int16_t> out(256u);
            const std::vector<int16_t> frames = constantFrames(100u, 100);

            ring.push(frames.data(), 8u);
            ring.pop(out.data(), 16u);
            t.Equals(ring.restartThreshold(), size_t{8}, "a single underrun keeps the base threshold");
            ring.push(frames.data(), 7u);
            t.Equals(ring.pop(out.data(), 16u), size_t{0}, "below the threshold playback waits");
            ring.push(frames.data(), 1u);
            ring.pop(out.data(), 16u);
            t.Equals(ring.restartThreshold(), size_t{16}, "a repeated underrun doubles the threshold");
            ring.push(frames.data(), 16u);
            ring.pop(out.data(), 32u);
            t.Equals(ring.restartThreshold(), size_t{32}, "and doubles again");
            ring.push(frames.data(), 31u);
            t.Equals(ring.pop(out.data(), 8u), size_t{0}, "the grown threshold is enforced");
            ring.push(frames.data(), 1u);
            ring.pop(out.data(), 64u);
            t.Equals(ring.restartThreshold(), size_t{32}, "the threshold stops at its ceiling");
            t.Equals(ring.underruns(), uint64_t{4}, "every underrun is counted");

            ring.push(frames.data(), 100u);
            ring.pop(out.data(), 8u);
            ring.pop(out.data(), 8u);
            t.Equals(ring.restartThreshold(), size_t{16}, "a decay period of clean playback halves the threshold");
            ring.pop(out.data(), 8u);
            ring.pop(out.data(), 8u);
            t.Equals(ring.restartThreshold(), size_t{8}, "and it never drops below the base prebuffer");
            ring.pop(out.data(), 8u);
            ring.pop(out.data(), 8u);
            t.Equals(ring.restartThreshold(), size_t{8}, "the base prebuffer is the floor");
        });

        tc.Run("frames dropped on a full ring are counted and the next block crossfades in", [](TestCase &t)
        {
            Spu2RingShaping shaping;
            shaping.crossfadeFrames = 4u;
            Spu2FrameRing ring(8u, 1u, 8u, 0u, shaping);
            const std::vector<int16_t> high = constantFrames(10u, 1000);
            t.Equals(ring.push(high.data(), 10u), size_t{8}, "only the free space is stored");
            t.Equals(ring.overflowFrames(), uint64_t{2}, "the dropped frames are counted");
            std::vector<int16_t> out(16u);
            t.Equals(ring.pop(out.data(), 8u), size_t{8}, "the stored frames play");

            const std::vector<int16_t> low = constantFrames(6u, -1000);
            ring.push(low.data(), 6u);
            t.Equals(ring.pop(out.data(), 6u), size_t{6}, "the next block plays");
            t.Equals(out[0], int16_t{600}, "it starts close to the last stored frame");
            t.Equals(out[2], int16_t{200}, "and crossfades");
            t.Equals(out[6], int16_t{-600}, "towards the new signal");
            t.Equals(out[8], int16_t{-1000}, "after the crossfade the signal is untouched");
        });

        tc.Run("a latency trim skips to the target and crossfades from the last frame played", [](TestCase &t)
        {
            Spu2RingShaping shaping;
            shaping.crossfadeFrames = 4u;
            Spu2FrameRing ring(64u, 1u, 16u, 8u, shaping);
            std::vector<int16_t> out(16u);
            const std::vector<int16_t> high = constantFrames(8u, 1000);
            ring.push(high.data(), 8u);
            t.Equals(ring.pop(out.data(), 4u), size_t{4}, "playback starts");

            const std::vector<int16_t> low = constantFrames(20u, -1000);
            ring.push(low.data(), 20u);
            t.Equals(ring.pop(out.data(), 6u), size_t{6}, "playback continues after the trim");
            t.Equals(ring.latencyDroppedFrames(), uint64_t{16}, "the queue is trimmed to the target, not the cap");
            t.Equals(out[0], int16_t{1000}, "the crossfade starts at the last frame played");
            t.Equals(out[2], int16_t{500}, "and blends");
            t.Equals(out[6], int16_t{-500}, "into the new read position");
            t.Equals(out[8], int16_t{-1000}, "after the crossfade the signal is untouched");
        });
    });

    MiniTest::Case("IopSpu2Output", [](TestCase &tc)
    {
        tc.Run("the IOP delivers SPU2 frames at 48 kHz of emulated time", [](TestCase &t)
        {
            iop_test::Host host;
            ps2x::iop::IopSubsystem subsystem(host);
            // 0.1 s of EE time at 294.912 MHz.
            for (int i = 0; i < 100; ++i)
                subsystem.runEeCycles(294912u);
            t.IsTrue(host.audioFrames >= 4800u - 512u && host.audioFrames <= 4800u,
                     "0.1 s should yield 4800 frames, flushed in blocks of at most 512");
        });
    });
}
