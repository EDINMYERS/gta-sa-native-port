#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace ps2x::iop::detail
{
    struct AdpcmHistory
    {
        int32_t prev1 = 0;
        int32_t prev2 = 0;
    };

    // PS-ADPCM block: 8 little-endian halfwords; the first holds shift/filter (low byte) and loop flags
    // (high byte), the other seven pack 28 4-bit samples.
    void decodeAdpcmBlock(const uint16_t *block, int16_t *out, AdpcmHistory &history);

    // One sample of the SPU envelope engine shared by ADSR and volume sweeps. `rate` is the 7-bit
    // shift/step code (shift = rate >> 2, step = rate & 3); `counter` counts samples between steps.
    // Returns the new level, clamped to 0..0x7FFF.
    [[nodiscard]] int32_t stepEnvelope(int32_t level, uint32_t &counter, uint32_t rate, bool decrease, bool exponential);

    // Voice VOLL/VOLR and core MVOL. Bit 15 clear: fixed volume (bits 0-14 = volume / 2). Bit 15 set:
    // sweep from the current level; bit 14 exponential, bit 13 decrease, bit 12 negative phase,
    // bits 0-6 rate. The level steps once per 48 kHz sample.
    struct VolumeSweep
    {
        uint16_t reg = 0u;
        int32_t level = 0; // -0x8000..0x7FFF
        uint32_t counter = 0u;
        bool sweeping = false;

        void write(uint16_t value);
        void tick();
        // Ticks after the last one that only count, i.e. leave the level as it is (all of them when idle).
        [[nodiscard]] uint32_t quietTicks() const;
        // The same as `ticks` calls of tick().
        void advance(uint32_t ticks);
    };

    // Reverb work area [ESA, (EEA << 16) | 0xFFFF] (word addresses). The reverb address registers are
    // word offsets from the moving buffer position `cursor` and wrap inside the work area.
    [[nodiscard]] uint32_t reverbAreaSize(uint32_t esa, uint32_t eeaHi); // 0 when EEA's end lies below ESA
    [[nodiscard]] uint32_t reverbAddress(uint32_t esa, uint32_t eeaHi, uint32_t cursor, int32_t offset);

    // 4-tap Gaussian interpolation table (512 entries), indexed the way the hardware indexes it: with
    // i = pitch counter bits 4-11, the taps weigh oldest/older/old/new by [0xFF - i], [0x1FF - i],
    // [0x100 + i] and [i]. The values are the hardware ROM constants.
    [[nodiscard]] const std::array<int16_t, 512> &gaussTable();
    // One interpolated sample; `counter` is the voice pitch counter (12-bit fraction, bits 4-11 used).
    // Each tap is (weight * sample) >> 15 before summing, as on hardware; the sum is clamped to 16 bits.
    [[nodiscard]] int32_t gaussInterpolate(uint32_t counter, int32_t oldest, int32_t older, int32_t old, int32_t newest);

    // SPU2 (0x1F900000-0x1F9007FF): two cores of 24 ADPCM voices, 2 MB sound RAM, AutoDMA PCM input
    // and DMA channels 4/7. The disc's own libsd drives it, so voices, streams and IRQs behave as the
    // drivers expect. Each core has the hardware reverb (work area in sound RAM, processed at half rate,
    // wet sends VMIXEL/VMIXER and MMIX wet bits, return through EVOL), a noise generator (NON, ATTR
    // noise clock), pitch modulation (PMON) and volume sweeps. PS2X_SPU2_NO_REVERB=1 turns reverb off.
    // Voices use the hardware 4-tap Gaussian interpolation; PS2X_SPU2_LINEAR_INTERP=1 selects the old
    // linear interpolation. Reverb work-area reads and writes match IRQA like voice and DMA accesses.
    class IopSpu2
    {
    public:
        static constexpr uint32_t kBase = 0x1F900000u;
        static constexpr uint32_t kEnd = 0x1F900800u;
        static constexpr uint32_t kRamWords = 0x100000u; // 2 MB of 16-bit words
        static constexpr uint32_t kCyclesPerSample = 768u; // 36.864 MHz IOP clock / 48 kHz
        static constexpr uint32_t kSampleRate = 48000u;
        static constexpr uint32_t kVoicesPerCore = 24u;
        static constexpr uint32_t kAdmaBlockFrames = 256u;
        static constexpr uint32_t kBatchFrames = 64u; // 1.3 ms
        static constexpr int kIrq = 9;

        enum Event : uint32_t
        {
            EventIrq = 1u,
            EventDmaDone0 = 2u,
            EventDmaDone1 = 4u,
        };

        explicit IopSpu2(std::span<uint8_t> iopRam);

        void reset();
        [[nodiscard]] static bool contains(uint32_t phys) noexcept { return phys >= kBase && phys < kEnd; }
        [[nodiscard]] uint16_t read16(uint32_t phys);
        void write16(uint32_t phys, uint16_t value);

        // Starts DMA channel 4 (core 0) or 7 (core 1). Returns false for AutoDMA, which drains at the
        // playback rate and reports completion through takeEvents().
        bool startDma(uint32_t core, uint32_t madr, uint32_t bytes, bool toSpu);
        void stopAutoDma(uint32_t core)
        {
            catchUp();
            m_cores[core & 1u].adma.active = false;
        }
        [[nodiscard]] bool autoDmaActive(uint32_t core) const noexcept { return m_cores[core & 1u].adma.active; }
        [[nodiscard]] uint32_t autoDmaAddress(uint32_t core) const noexcept { return m_cores[core & 1u].adma.address; }

        // Frames until an AutoDMA core pulls its next 256-frame block; DMA completions only happen there.
        [[nodiscard]] uint32_t framesUntilBlock() const noexcept
        {
            return kAdmaBlockFrames - (m_admaFrame + m_deferred) % kAdmaBlockFrames;
        }
        // Appends `frames` interleaved stereo samples.
        void generate(uint32_t frames, std::vector<int16_t> &out);
        // The same samples, but in batches: while game code runs, time passes a sample or less at a call, and
        // mixing 48 voices for a single frame costs far more than its share of a block. Frames wait until
        // enough of them are due, and are mixed before anything can tell the difference: a register access,
        // a DMA transfer, or a frame that could raise an interrupt or finish an AutoDMA transfer.
        void advance(uint32_t frames, std::vector<int16_t> &out);
        [[nodiscard]] uint32_t takeEvents() noexcept;

        // Direct access to the sound RAM. Writes through it are not seen, so the reverb no longer skips
        // work on the assumption that its work area is still empty.
        [[nodiscard]] std::span<uint16_t> ram()
        {
            catchUp();
            m_ramExposed = true;
            return m_ram;
        }

    private:
        enum class Phase : uint8_t
        {
            Off,
            Attack,
            Decay,
            Sustain,
            Release,
        };

        struct Voice
        {
            VolumeSweep volumeLeft;
            VolumeSweep volumeRight;
            uint16_t pitch = 0u; // raw register; clamped to 0x3FFF after pitch modulation
            uint16_t adsr1 = 0u;
            uint16_t adsr2 = 0u;
            int32_t envelope = 0;
            uint32_t envelopeCounter = 0u;
            Phase phase = Phase::Off;

            uint32_t startAddress = 0u;
            uint32_t loopAddress = 0u;
            uint32_t nextAddress = 0u;
            uint32_t blockAddress = 0u;
            bool customLoop = false;
            bool fresh = true;
            uint8_t blockFlags = 0u;

            uint32_t pitchCounter = 0u;
            uint32_t sampleIndex = 28u;
            std::array<int16_t, 28> samples{};
            AdpcmHistory history;
            // Last four decoded samples, oldest first (Gaussian taps); linear uses previous/current.
            int32_t oldest = 0;
            int32_t older = 0;
            int32_t previous = 0;
            int32_t current = 0;
        };

        struct AutoDma
        {
            bool active = false;
            uint32_t address = 0u;
            uint32_t remaining = 0u;
        };

        struct Reverb
        {
            // 48 kHz rings: wet input history, and the zero-stuffed half-rate reverb output.
            std::array<int16_t, 64> inLeft{};
            std::array<int16_t, 64> inRight{};
            std::array<int16_t, 64> outLeft{};
            std::array<int16_t, 64> outRight{};
            uint32_t ring = 0u;
            uint32_t cursor = 0u; // position in the work area, one word per half-rate step
            bool odd = false;
            bool idle = true; // rings hold only zeros
            // An empty reverb stays empty: with silent input, silent rings and a work area of zeros a step
            // writes zeros over zeros, so only the positions have to move.
            uint32_t silentFrames = 0u; // frames in a row that stored zeros in all rings
            bool areaEmpty = false;     // the work area was scanned and nothing was written to it since
            uint32_t nextScan = 0u;     // frames until it is worth scanning again
        };

        struct Core
        {
            std::array<Voice, kVoicesPerCore> voices{};
            std::array<uint16_t, 0x200> regs{};
            uint32_t irqAddress = 0u;
            uint32_t transferAddress = 0u;
            uint32_t endFlags = 0u;
            uint16_t attr = 0u;
            uint16_t admas = 0u;
            uint16_t statx = 0u;
            AutoDma adma;
            std::array<int16_t, kAdmaBlockFrames> inputLeft{};
            std::array<int16_t, kAdmaBlockFrames> inputRight{};
            uint32_t admaHalf = 0u;
            std::array<VolumeSweep, 2> master{};
            int32_t noiseTimer = 0;
            uint16_t noiseLevel = 0u;
            Reverb reverb;
        };

        [[nodiscard]] uint16_t readCore(uint32_t core, uint32_t reg);
        void writeCore(uint32_t core, uint32_t reg, uint16_t value);
        void keyOn(Core &core, uint32_t mask);
        void keyOff(Core &core, uint32_t mask);
        void checkIrq(uint32_t core, uint32_t start, uint32_t count);
        void checkIrqAll(uint32_t start, uint32_t count);
        void loadBlock(uint32_t coreIndex, Voice &voice, uint32_t voiceIndex);
        int32_t nextSample(uint32_t coreIndex, Voice &voice, uint32_t voiceIndex);
        static void tickEnvelope(Voice &voice);
        static uint32_t quietEnvelopeTicks(const Voice &voice);
        static void tickNoise(Core &core);
        static void advanceNoise(Core &core, uint32_t frames);
        // The two mixers give the same samples and state. By voice is the fast one; by frame also handles
        // what ties voices together inside a frame (pitch modulation, noise, reads of the reverb area).
        void mix(uint32_t frames, std::vector<int16_t> &out);
        void catchUp();
        // Frames from now on that certainly raise no event.
        [[nodiscard]] uint32_t framesWithoutEvents() const;
        void mixByFrame(uint32_t frames, int16_t *out);
        void mixByVoice(uint32_t frames, int16_t *out);
        [[nodiscard]] bool canMixByVoice() const;
        void mixVoice(uint32_t coreIndex, uint32_t voiceIndex, uint32_t frames, int32_t *left, int32_t *right,
                      int32_t *wetLeft, int32_t *wetRight);
        // Reverb work area of a core as (start, size); size 0 when it is not usable.
        [[nodiscard]] std::pair<uint32_t, uint32_t> reverbArea(const Core &core) const;
        [[nodiscard]] bool reverbIsEmpty(uint32_t coreIndex, uint32_t frames);
        static void skipEmptyReverb(Reverb &reverb, uint32_t size, uint32_t frames);
        void noteRamWrite(uint32_t start, uint32_t count);
        void pullAdmaBlock(uint32_t coreIndex);
        // One 48 kHz frame of wet input in, wet output (before EVOL) out.
        void processReverb(uint32_t coreIndex, int32_t wetLeft, int32_t wetRight, int32_t &outLeft, int32_t &outRight);
        void reverbStep(uint32_t coreIndex, int32_t inLeft, int32_t inRight, int32_t &outLeft, int32_t &outRight);
        // AVOL/BVOL/EVOL and the reverb coefficients are plain signed 16-bit; MVOL sweeps (Core::master).
        [[nodiscard]] int32_t plainVolume(uint32_t reg) const;

        std::span<uint8_t> m_iopRam;
        std::vector<uint16_t> m_ram;
        std::array<Core, 2> m_cores{};
        std::array<uint16_t, 0x50> m_globals{}; // 0x760-0x7FF
        uint16_t m_irqInfo = 0u;
        uint32_t m_admaFrame = 0u;
        uint32_t m_events = 0u;
        bool m_reverbEnabled = true;
        bool m_linearInterp = false;
        bool m_ramExposed = false;
        uint32_t m_deferred = 0u;                // frames due but not mixed yet, see advance()
        uint32_t m_deferLimit = 0u;              // how many may wait
        std::vector<int16_t> m_deferredOutput;   // mixed by catchUp(), handed out by the next call
    };
}
