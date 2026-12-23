#include "emulator/core/iop_memory.h"
#include "emulator/core/iop_spu2.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <random>
#include <span>
#include <string_view>
#include <vector>

namespace
{
    using namespace ps2x::iop::detail;

    constexpr uint32_t kSpu = 0x1F900000u;
    constexpr uint32_t kCore1 = 0x400u;

    bool expect(bool condition, std::string_view message)
    {
        if (condition)
            return true;
        std::cerr << "FAIL: " << message << '\n';
        return false;
    }

    // Builds one ADPCM block; nibbles are given in playback order.
    std::vector<uint16_t> adpcmBlock(uint8_t shift, uint8_t filter, uint8_t flags, const std::vector<uint8_t> &nibbles)
    {
        std::vector<uint16_t> block(8u, 0u);
        block[0] = static_cast<uint16_t>((shift & 0x0Fu) | ((filter & 0x07u) << 4u) | (flags << 8u));
        for (size_t i = 0; i < 28u && i < nibbles.size(); ++i)
            block[1u + i / 4u] |= static_cast<uint16_t>((nibbles[i] & 0x0Fu) << ((i & 3u) * 4u));
        return block;
    }

    void writeSpuRam(IopMemory &memory, uint32_t core, uint32_t address, const std::vector<uint16_t> &words)
    {
        const uint32_t base = kSpu + core * kCore1;
        memory.write16(base + 0x1A8u, static_cast<uint16_t>(address >> 16u));
        memory.write16(base + 0x1AAu, static_cast<uint16_t>(address));
        for (const uint16_t word : words)
            memory.write16(base + 0x1ACu, word);
    }

    void setVolume(IopMemory &memory, uint32_t reg, uint16_t value)
    {
        memory.write16(kSpu + reg, value);
        memory.write16(kSpu + reg + 2u, value);
    }

    bool testAdpcmDecode()
    {
        // Shift 12 leaves the raw signed nibble; filter 1 then adds 60/64 of the previous sample.
        const std::vector<uint16_t> raw = adpcmBlock(12u, 0u, 0u, {1u, 7u, 8u, 0xFu});
        int16_t out[28];
        AdpcmHistory history;
        decodeAdpcmBlock(raw.data(), out, history);
        if (!expect(out[0] == 1 && out[1] == 7 && out[2] == -8 && out[3] == -1 && out[4] == 0,
                    "shift 12 / filter 0 should decode signed nibbles unchanged"))
            return false;

        const std::vector<uint16_t> filtered = adpcmBlock(12u, 1u, 0u, {7u, 0u, 0u});
        history = {};
        decodeAdpcmBlock(filtered.data(), out, history);
        if (!expect(out[0] == 7 && out[1] == 7 && out[2] == 7, "filter 1 should carry (prev * 60 + 32) >> 6"))
            return false;

        // Shift 0 puts the nibble in the top bits; the result saturates instead of wrapping.
        const std::vector<uint16_t> loud = adpcmBlock(0u, 4u, 0u, {7u, 7u, 7u});
        history = {};
        decodeAdpcmBlock(loud.data(), out, history);
        return expect(out[0] == 0x7000 && out[1] == 0x7FFF && out[2] == 0x7FFF,
                      "filter 4 on loud input should clamp to 16 bits");
    }

    // Core 1 voice 0 plays a two-block one-shot sample at 1:1 pitch with a near-instant attack.
    void setupOneShotVoice(IopMemory &memory, uint32_t address)
    {
        std::vector<uint16_t> data = adpcmBlock(0u, 0u, 0u, std::vector<uint8_t>(28u, 7u));
        const std::vector<uint16_t> last = adpcmBlock(0u, 0u, 0x01u, std::vector<uint8_t>(28u, 7u));
        data.insert(data.end(), last.begin(), last.end());
        writeSpuRam(memory, 1u, address, data);

        const uint32_t voice = kSpu + kCore1;
        memory.write16(voice + 0x00u, 0x3FFFu); // VOLL
        memory.write16(voice + 0x02u, 0x3FFFu); // VOLR
        memory.write16(voice + 0x04u, 0x1000u); // PITCH 1.0
        memory.write16(voice + 0x06u, 0x000Fu); // ADSR1: fastest linear attack, full sustain level
        memory.write16(voice + 0x08u, 0x1FC0u); // ADSR2: sustain held
        memory.write16(voice + 0x1C0u, static_cast<uint16_t>(address >> 16u));
        memory.write16(voice + 0x1C2u, static_cast<uint16_t>(address));
        memory.write16(voice + 0x188u, 1u); // VMIXL
        memory.write16(voice + 0x190u, 1u); // VMIXR
        memory.write16(voice + 0x198u, 0x0C00u); // MMIX: voices to dry out
        setVolume(memory, 0x788u, 0x3FFFu); // core 1 MVOL
    }

    bool testVoicePlaysAndEnds()
    {
        IopMemory memory;
        setupOneShotVoice(memory, 0x5000u);
        memory.write16(kSpu + kCore1 + 0x1A0u, 1u); // KON voice 0

        std::vector<int16_t> out;
        memory.mixSpu2(40u, out);
        const int16_t peak = *std::max_element(out.begin(), out.end());
        if (!expect(peak > 0x3000, "a keyed-on voice should reach the DAC at close to its sample level") ||
            !expect(memory.read16(kSpu + kCore1 + 0x0Au) == 0x7FFFu, "ENVX should report the finished attack") ||
            !expect(memory.read16(kSpu + kCore1 + 0x340u) == 0u, "ENDX must stay clear mid-sample"))
            return false;

        out.clear();
        memory.mixSpu2(40u, out);
        if (!expect((memory.read16(kSpu + kCore1 + 0x340u) & 1u) != 0u, "ENDX should flag the voice after the loop-end block") ||
            !expect(memory.read16(kSpu + kCore1 + 0x0Au) == 0u, "a loop end without repeat silences the voice"))
            return false;
        out.clear();
        memory.mixSpu2(16u, out);
        if (!expect(std::all_of(out.begin(), out.end(), [](int16_t sample)
                                { return sample == 0; }),
                    "a stopped voice must not keep sounding"))
            return false;

        // Core 0 voices reach the DAC only through core 1's external input.
        memory.write16(kSpu + kCore1 + 0x198u, 0x0000u);
        out.clear();
        memory.write16(kSpu + kCore1 + 0x1A0u, 1u);
        memory.mixSpu2(20u, out);
        return expect(std::all_of(out.begin(), out.end(), [](int16_t sample)
                                  { return sample == 0; }),
                      "MMIX gates the voice sum");
    }

    bool testVoiceIrqAndKeyOff()
    {
        IopMemory memory;
        setupOneShotVoice(memory, 0x6000u);
        memory.write16(kSpu + kCore1 + 0x19Cu, 0u);
        memory.write16(kSpu + kCore1 + 0x19Eu, 0x6008u); // IRQA at the second block
        memory.write16(kSpu + kCore1 + 0x19Au, 0x8040u); // ATTR: core on, IRQ enabled
        memory.write16(kSpu + kCore1 + 0x1A0u, 1u);

        std::vector<int16_t> out;
        memory.mixSpu2(20u, out);
        if (!expect(!memory.takeDmaStart().has_value(), "the IRQ must wait for the voice to reach IRQA"))
            return false;
        memory.mixSpu2(20u, out);
        const auto irq = memory.takeDmaStart();
        if (!expect(irq && irq->irq == IopSpu2::kIrq, "reading the IRQA block should raise the SPU2 interrupt") ||
            !expect(memory.read16(kSpu + 0x7C2u) == 8u, "IRQINFO should name core 1") ||
            !expect(memory.read16(kSpu + 0x7C2u) == 0u, "IRQINFO clears once read"))
            return false;

        // Key off releases instead of cutting.
        memory.write16(kSpu + kCore1 + 0x08u, 0x1FC0u | 0x000Au);
        memory.write16(kSpu + kCore1 + 0x1A0u, 1u);
        memory.mixSpu2(10u, out);
        memory.write16(kSpu + kCore1 + 0x1A4u, 1u);
        memory.mixSpu2(1u, out);
        const uint16_t released = memory.read16(kSpu + kCore1 + 0x0Au);
        return expect(released > 0u && released < 0x7FFFu, "KOFF should start a gradual release");
    }

    bool testDmaWritesSoundRam()
    {
        IopMemory memory;
        std::vector<uint8_t> payload(256u);
        for (size_t i = 0; i < payload.size(); ++i)
            payload[i] = static_cast<uint8_t>(i * 3u);
        if (!expect(memory.writeRam(0x40000u, payload.data(), payload.size()), "test payload should fit in IOP RAM"))
            return false;

        memory.write16(kSpu + 0x1A8u, 0x0001u);
        memory.write16(kSpu + 0x1AAu, 0x2345u); // TSA 0x12345
        memory.write32(0x1F8010C0u, 0x40000u); // ch4 MADR
        memory.write32(0x1F8010C4u, (4u << 16u) | 16u); // 4 blocks of 16 words
        memory.write32(0x1F8010C8u, 0x01000201u); // to SPU, start

        const auto irq = memory.takeDmaStart();
        const std::span<uint16_t> ram = memory.spu2().ram();
        return expect(irq && irq->irq == 0x24, "a finished voice transfer should raise the channel 4 IRQ") &&
               expect(ram[0x12345u] == (payload[0] | (payload[1] << 8u)), "DMA should land at TSA") &&
               expect(ram[0x12345u + 127u] == (payload[254] | (payload[255] << 8u)), "DMA should copy the whole BCR size") &&
               expect(memory.read16(kSpu + 0x1AAu) == 0x23C5u, "TSA should advance past the transfer");
    }

    bool testAutoDmaStreamsPcm()
    {
        IopMemory memory;
        // Two 256-frame blocks: left at +1000, right at -1000.
        std::vector<int16_t> pcm(1024u);
        for (size_t block = 0; block < 2u; ++block)
            for (size_t i = 0; i < 256u; ++i)
            {
                pcm[block * 512u + i] = 1000;
                pcm[block * 512u + 256u + i] = -1000;
            }
        if (!expect(memory.writeRam(0x50000u, pcm.data(), pcm.size() * 2u), "PCM should fit in IOP RAM"))
            return false;

        memory.write16(kSpu + 0x1B0u, 1u); // core 0 ADMAS
        memory.write16(kSpu + 0x198u, 0x00C0u); // core 0 MMIX: sound data input to dry out
        memory.write16(kSpu + kCore1 + 0x198u, 0x000Cu); // core 1 MMIX: core 0 to dry out
        setVolume(memory, 0x760u, 0x3FFFu); // core 0 MVOL
        setVolume(memory, 0x76Cu, 0x7FFFu); // core 0 BVOL, plain signed 16-bit unlike MVOL
        setVolume(memory, 0x788u, 0x3FFFu); // core 1 MVOL
        setVolume(memory, 0x790u, 0x7FFFu); // core 1 AVOL

        memory.write32(0x1F8010C0u, 0x50000u);
        memory.write32(0x1F8010C4u, (32u << 16u) | 16u); // 2048 bytes
        memory.write32(0x1F8010C8u, 0x01000201u);
        if (!expect(!memory.takeDmaStart().has_value(), "AutoDMA must not complete before playback drains it") ||
            !expect((memory.read32(0x1F8010C8u) & 0x01000000u) != 0u, "CHCR should stay busy while streaming"))
            return false;

        std::vector<int16_t> out;
        memory.mixSpu2(256u, out);
        if (!expect(out[0] > 900 && out[1] < -900 && out[510] > 900 && out[511] < -900,
                    "streamed PCM should reach both channels through core 1") ||
            !expect(memory.read32(0x1F8010C0u) == 0x50400u, "MADR should advance one block per 256 frames") ||
            !expect(!memory.takeDmaStart().has_value(), "the transfer still has a block left"))
            return false;

        out.clear();
        memory.mixSpu2(256u, out);
        const auto irq = memory.takeDmaStart();
        if (!expect(irq && irq->irq == 0x24, "draining the last block should complete channel 4") ||
            !expect((memory.read32(0x1F8010C8u) & 0x01000000u) == 0u, "CHCR should go idle after the last block"))
            return false;

        out.clear();
        memory.mixSpu2(256u, out);
        if (!expect(std::all_of(out.begin(), out.end(), [](int16_t sample)
                                { return sample == 0; }),
                    "an idle AutoDMA input plays silence"))
            return false;

        // Clearing STR mid-stream aborts it: no more blocks are pulled and no completion is raised.
        memory.write32(0x1F8010C0u, 0x50000u);
        memory.write32(0x1F8010C4u, (32u << 16u) | 16u);
        memory.write32(0x1F8010C8u, 0x01000201u);
        memory.mixSpu2(256u, out);
        memory.write32(0x1F8010C8u, 0x00000201u);
        out.clear();
        memory.mixSpu2(512u, out);
        return expect(!memory.takeDmaStart().has_value(), "an aborted AutoDMA must not complete") &&
               expect(std::all_of(out.begin(), out.end(), [](int16_t sample)
                                  { return sample == 0; }),
                      "an aborted AutoDMA must stop feeding the mix");
    }

    bool testReverbAddressing()
    {
        // ESA 0x10000, EEA 0x1: the area is 0x10000..0x1FFFF.
        return expect(reverbAreaSize(0x10000u, 0x1u) == 0x10000u, "EEA names the high bits of the inclusive end") &&
               expect(reverbAreaSize(0x12345u, 0x1u) == 0x20000u - 0x12345u, "ESA need not be aligned") &&
               expect(reverbAreaSize(0x30000u, 0x1u) == 0u, "an end below ESA leaves no work area") &&
               expect(reverbAreaSize(0xF0000u, 0xFu) == 0x10000u, "the area may end at the top of sound RAM") &&
               expect(reverbAddress(0x10000u, 0x1u, 0u, 0) == 0x10000u, "offset 0 at cursor 0 is ESA") &&
               expect(reverbAddress(0x10000u, 0x1u, 0x1234u, 0x100) == 0x11334u, "offsets are relative to the cursor") &&
               expect(reverbAddress(0x10000u, 0x1u, 0xFFFFu, 1) == 0x10000u, "cursor + offset wraps to ESA") &&
               expect(reverbAddress(0x10000u, 0x1u, 0u, -1) == 0x1FFFFu, "[m - 1] at cursor 0 wraps to the area end") &&
               expect(reverbAddress(0x10000u, 0x1u, 5u, 0x30000) == 0x10005u, "offsets past the area size wrap modulo the size") &&
               expect(reverbAddress(0x12345u, 0x1u, 0xDCBAu, 1) == 0x12345u, "an unaligned area wraps at its own size") &&
               expect(reverbAddress(0x30000u, 0x1u, 7u, 9) == 0x30000u, "an empty area pins every access to ESA");
    }

    bool testSweepCurves()
    {
        VolumeSweep fixed;
        fixed.write(0x3FFFu);
        if (!expect(fixed.level == 0x7FFE && !fixed.sweeping, "a fixed volume is the register doubled") ||
            !expect((fixed.write(0x4000u), fixed.level == -0x8000), "fixed volumes are signed"))
            return false;

        // Linear increase, rate 0x28 (shift 10, step +7): +14 every sample until 0x7FFF.
        VolumeSweep up;
        up.write(0x8000u | 0x28u);
        up.level = 0;
        for (int32_t n = 1; n <= 3000; ++n)
        {
            up.tick();
            if (up.level != std::min(14 * n, 0x7FFF))
                return expect(false, "linear sweep (shift 10) should add 14 per sample");
        }
        if (!expect(!up.sweeping, "a sweep stops at full scale"))
            return false;

        // Linear increase, rate 0x31 (shift 12, step +6): +6 every second sample.
        VolumeSweep slow;
        slow.write(0x8000u | 0x31u);
        for (int32_t n = 1; n <= 200; ++n)
        {
            slow.tick();
            if (slow.level != 6 * (n / 2))
                return expect(false, "shift 12 should step every 2 samples");
        }

        // Exponential increase slows to a quarter above 0x6000: rate 0x20 (shift 8) steps 7 << 3 = 56.
        VolumeSweep expUp;
        expUp.write(0x8000u | 0x4000u | 0x20u);
        expUp.level = 0x6000 - 56;
        expUp.tick();
        expUp.tick();
        const int32_t afterFast = expUp.level;
        for (int i = 0; i < 3; ++i)
            expUp.tick();
        if (!expect(afterFast == 0x6000 + 56, "exponential increase is linear up to 0x6000") ||
            !expect(expUp.level == afterFast, "above 0x6000 it waits 4 samples per step") ||
            !expect((expUp.tick(), expUp.level == afterFast + 56), "and then steps"))
            return false;

        // Exponential decrease, rate 0x24 (shift 9, step -8 << 2 = -32): level += (-32 * level) >> 15.
        VolumeSweep down;
        down.write(0x3FFFu);
        down.write(0x8000u | 0x4000u | 0x2000u | 0x24u);
        int32_t expected = 0x7FFE;
        int32_t samples = 0;
        while (down.sweeping && samples < 1000000)
        {
            down.tick();
            expected = std::max(0, expected + ((-32 * expected) >> 15));
            ++samples;
            if (down.level != expected)
                return expect(false, "exponential decrease should follow level * (1 - 32/32768)");
        }
        if (!expect(down.level == 0 && samples > 1000, "an exponential decrease decays all the way to silence"))
            return false;

        // Negative phase sweeps the inverted level: an increase heads to -0x7FFF.
        VolumeSweep negative;
        negative.write(0x8000u | 0x1000u | 0x28u);
        for (int i = 0; i < 100; ++i)
            negative.tick();
        if (!expect(negative.level == -1400, "negative phase increases towards -0x7FFF"))
            return false;

        // ADSR uses the same table: attack rate 0 (shift 0) adds 7 << 11 per sample.
        uint32_t counter = 0u;
        int32_t level = stepEnvelope(0, counter, 0u, false, false);
        return expect(level == 0x3800, "the fastest attack adds 0x3800 per sample") &&
               expect(stepEnvelope(0x7000, counter, 0x7Cu, true, false) == 0x7000 && counter == 1u,
                      "shift 31 waits 2^20 samples per step");
    }

    bool testMasterVolumeSweep()
    {
        IopMemory memory;
        setupOneShotVoice(memory, 0x5000u);
        memory.write16(kSpu + 0x788u, 0x8000u | 0x2000u | 0x28u); // core 1 MVOLL: linear decrease
        std::vector<int16_t> out;
        memory.mixSpu2(100u, out);
        return expect(memory.read16(kSpu + 0x798u) == 0x7FFEu - 16u * 100u,
                      "MVOLX should ramp down 16 per sample from the previous level (shift 10, step -8 << 1)") &&
               expect(memory.read16(kSpu + 0x79Au) == 0x7FFEu, "the fixed right master volume stays put");
    }

    void writeReverbAddress(IopMemory &memory, uint32_t index, uint32_t value)
    {
        const uint32_t reg = kSpu + kCore1 + 0x2E4u + index * 4u;
        memory.write16(reg, static_cast<uint16_t>(value >> 16u));
        memory.write16(reg + 2u, static_cast<uint16_t>(value));
    }

    // Core 1 voice 0 plays a looping DC level into the reverb only (no dry path). The reverb is set up
    // as a pure delay: SAME (vIIR full) stores the input at +0x200, COMB1 reads it back at +0x100
    // (256 steps later), and both all-pass stages (gain 0, dAPF 1) add one step each.
    void setupReverbDelay(IopMemory &memory, uint16_t attr)
    {
        const uint32_t core = kSpu + kCore1;
        writeSpuRam(memory, 1u, 0x5000u, adpcmBlock(0u, 0u, 0x07u, std::vector<uint8_t>(28u, 7u)));
        memory.write16(core + 0x00u, 0x3FFFu);
        memory.write16(core + 0x02u, 0x3FFFu);
        memory.write16(core + 0x04u, 0x1000u);
        memory.write16(core + 0x06u, 0x000Fu);
        memory.write16(core + 0x08u, 0x1FC0u);
        memory.write16(core + 0x1C0u, 0u);
        memory.write16(core + 0x1C2u, 0x5000u);
        memory.write16(core + 0x18Cu, 1u); // VMIXEL
        memory.write16(core + 0x194u, 1u); // VMIXER
        memory.write16(core + 0x198u, 0x0300u); // MMIX: voices to the reverb only
        memory.write16(core + 0x2E0u, 0x000Fu); // ESA 0xF0000
        memory.write16(core + 0x2E2u, 0x0000u);
        memory.write16(core + 0x33Cu, 0x000Fu); // EEA: the area ends at 0xFFFFF

        // dAPF1, dAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2, dLSAME, dRSAME, mLDIFF, mRDIFF,
        // mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2
        const uint32_t layout[22] = {1u, 1u, 0x200u, 0x2200u, 0x100u, 0x2100u, 0x4000u, 0x4000u, 0x4000u, 0x4000u, 0x6000u, 0x6100u,
                                     0x4000u, 0x4000u, 0x4000u, 0x4000u, 0x4000u, 0x4000u, 0x400u, 0x2400u, 0x500u, 0x2500u};
        for (uint32_t i = 0; i < 22u; ++i)
            writeReverbAddress(memory, i, layout[i]);
        memory.write16(kSpu + 0x79Cu, 0x7FFFu); // vIIR
        memory.write16(kSpu + 0x79Eu, 0x7FFFu); // vCOMB1
        memory.write16(kSpu + 0x7ACu, 0x7FFFu); // vLIN
        memory.write16(kSpu + 0x7AEu, 0x7FFFu); // vRIN
        setVolume(memory, 0x78Cu, 0x7FFFu); // core 1 EVOL
        setVolume(memory, 0x788u, 0x3FFFu); // core 1 MVOL
        memory.write16(core + 0x19Au, attr);
        memory.write16(core + 0x1A0u, 1u);
    }

    void setReverbSwitch(const char *value)
    {
#ifdef _WIN32
        _putenv_s("PS2X_SPU2_NO_REVERB", value);
#else
        if (*value != '\0')
            setenv("PS2X_SPU2_NO_REVERB", value, 1);
        else
            unsetenv("PS2X_SPU2_NO_REVERB");
#endif
    }

    bool testReverbDelay()
    {
        setReverbSwitch("");
        IopMemory memory;
        setupReverbDelay(memory, 0x8080u); // core on, effects on
        std::vector<int16_t> out;
        memory.mixSpu2(1200u, out);
        const bool silentBeforeDelay = std::all_of(out.begin(), out.begin() + 2 * 500, [](int16_t s)
                                                   { return s == 0; });
        const int16_t endLeft = out[out.size() - 2u];
        const int16_t endRight = out.back();
        const std::span<uint16_t> ram = memory.spu2().ram();
        if (!expect(silentBeforeDelay, "the reverb return should arrive only after the work-area delay") ||
            !expect(endLeft > 0x5000 && endRight > 0x5000, "the delayed wet signal should come back through EVOL and MVOL") ||
            !expect(static_cast<int16_t>(ram[0xF0000u + 0x200u + 1000u]) > 0x5000, "SAME should store the input in the work area"))
            return false;

        // Effects disabled in ATTR: no wet return and the work area is left alone.
        IopMemory dry;
        setupReverbDelay(dry, 0x8000u);
        out.clear();
        dry.mixSpu2(1200u, out);
        const std::span<uint16_t> dryRam = dry.spu2().ram();
        if (!expect(std::all_of(out.begin(), out.end(), [](int16_t s)
                                { return s == 0; }),
                    "ATTR bit 7 off mutes the reverb") ||
            !expect(std::all_of(dryRam.begin() + 0xF0000, dryRam.end(), [](uint16_t w)
                                { return w == 0u; }),
                    "ATTR bit 7 off leaves the work area untouched"))
            return false;

        // PS2X_SPU2_NO_REVERB=1 turns the whole unit off.
        setReverbSwitch("1");
        IopMemory disabled;
        setReverbSwitch("");
        setupReverbDelay(disabled, 0x8080u);
        out.clear();
        disabled.mixSpu2(1200u, out);
        return expect(std::all_of(out.begin(), out.end(), [](int16_t s)
                                  { return s == 0; }),
                      "PS2X_SPU2_NO_REVERB=1 should disable the reverb");
    }

    bool testNoiseVoice()
    {
        IopMemory memory;
        setupOneShotVoice(memory, 0x5000u);
        writeSpuRam(memory, 1u, 0x5000u, adpcmBlock(0u, 0u, 0x07u, {})); // silent looping block
        memory.write16(kSpu + kCore1 + 0x184u, 1u); // NON voice 0
        memory.write16(kSpu + kCore1 + 0x19Au, 0x8000u | 0x3F00u); // fastest noise clock
        memory.write16(kSpu + kCore1 + 0x1A0u, 1u);
        std::vector<int16_t> out;
        memory.mixSpu2(400u, out);
        const auto [low, high] = std::minmax_element(out.begin() + 40, out.end());
        size_t changes = 0;
        for (size_t i = 42; i < out.size(); i += 2)
            changes += out[i] != out[i - 2] ? 1u : 0u;
        return expect(*low < -0x2000 && *high > 0x2000, "a NON voice should play full-range noise over silent ADPCM") &&
               expect(changes > 100u, "the fastest noise clock should change level most samples");
    }

    bool testPitchModulation()
    {
        const auto run = [](bool modulate)
        {
            IopMemory memory;
            setupOneShotVoice(memory, 0x5000u);
            // Voice 0: a loud looping DC level, kept out of the mix; voice 1: the one-shot at half pitch.
            writeSpuRam(memory, 1u, 0x6000u, adpcmBlock(0u, 0u, 0x07u, std::vector<uint8_t>(28u, 7u)));
            const uint32_t core = kSpu + kCore1;
            memory.write16(core + 0x1C2u, 0x6000u);
            memory.write16(core + 0x10u, 0x3FFFu);
            memory.write16(core + 0x12u, 0x3FFFu);
            memory.write16(core + 0x14u, 0x0800u);
            memory.write16(core + 0x16u, 0x000Fu);
            memory.write16(core + 0x18u, 0x1FC0u);
            memory.write16(core + 0x1CCu, 0u);
            memory.write16(core + 0x1CEu, 0x5000u);
            memory.write16(core + 0x180u, modulate ? 2u : 0u); // PMON voice 1
            memory.write16(core + 0x1A0u, 3u);
            std::vector<int16_t> out;
            memory.mixSpu2(80u, out);
            return (memory.read16(core + 0x340u) & 2u) != 0u;
        };
        // 56 samples at pitch 0x800 take 112 frames; a ~+0.87 factor from voice 0 makes it about 60.
        return expect(!run(false), "an unmodulated half-pitch voice is still playing at frame 80") &&
               expect(run(true), "PMON should speed the voice up by the previous voice's output");
    }

    bool testGaussTable()
    {
        const std::array<int16_t, 512> &g = gaussTable();
        // Published hardware values (psx-spx "SPU Interpolation", PCSX2 SPU2/interpolate_table.h). The
        // first entries are slightly negative, and the peak is 0x59B3.
        const struct
        {
            uint32_t index;
            int32_t value;
        } published[] = {{0u, -0x0001}, {16u, 0x0000}, {64u, 0x0027}, {100u, 0x00B3}, {128u, 0x01A8}, {200u, 0x0813},
                         {255u, 0x12C7}, {256u, 0x1307}, {300u, 0x1FD6}, {384u, 0x3E4C}, {448u, 0x520C}, {511u, 0x59B3}};
        for (const auto &entry : published)
        {
            if (!expect(g[entry.index] == entry.value, "the Gaussian table holds the hardware's published values"))
                return false;
        }
        for (uint32_t i = 0; i < 256u; ++i)
        {
            const int32_t sum = g[0xFFu - i] + g[0x1FFu - i] + g[0x100u + i] + g[i];
            if (!expect(sum >= 0x7F7F && sum <= 0x7F81, "the four weights of every fraction sum to 0x7F80 give or take rounding"))
                return false;
            // Symmetry: fraction i on (a, b, c, d) equals fraction 0xFF - i on the reversed taps.
            const uint32_t counter = i << 4u;
            const uint32_t mirror = (0xFFu - i) << 4u;
            if (!expect(gaussInterpolate(counter, 100, -2000, 7000, 30000) == gaussInterpolate(mirror, 30000, 7000, -2000, 100),
                        "the kernel should be symmetric about the interpolation midpoint"))
                return false;
        }
        return true;
    }

    bool testGaussInterpolation()
    {
        const std::array<int16_t, 512> &g = gaussTable();
        // Fraction 0 sits on `older`: an impulse there comes out scaled by the peak weight, and only the
        // pitch counter's bits 4-11 select the weights (bits 0-3 are ignored, as on hardware).
        if (!expect(gaussInterpolate(0u, 0, 0x7FFF, 0, 0) == (g[0x1FF] * 0x7FFF) >> 15, "fraction 0 weighs `older` by entry 0x1FF") ||
            !expect(gaussInterpolate(0x00Fu, 0, 0x7FFF, 0, 0) == gaussInterpolate(0u, 0, 0x7FFF, 0, 0), "pitch counter bits 0-3 are not used") ||
            !expect(gaussInterpolate(0x800u, 0, 0, 0, 0x4000) == (g[0x80] * 0x4000) >> 15, "the newest tap uses entry i"))
            return false;

        // Known sequence: a ramp 0, 0x1000, 0x2000, 0x3000 read halfway between older and old is the
        // midpoint 0x1800 (up to the table's slightly-below-unity gain), each tap rounded down by >> 15.
        const int32_t mid = gaussInterpolate(0x800u, 0, 0x1000, 0x2000, 0x3000);
        const int32_t expected = ((g[0x7F] * 0) >> 15) + ((g[0x17F] * 0x1000) >> 15) + ((g[0x180] * 0x2000) >> 15) + ((g[0x80] * 0x3000) >> 15);
        if (!expect(mid == expected, "interpolation should follow the hardware tap formula") ||
            !expect(mid > 0x1780 && mid < 0x1820, "a linear ramp should interpolate to its midpoint"))
            return false;
        // A DC level stays (nearly) flat across all fractions; full scale stays in 16 bits.
        for (uint32_t c = 0; c < 0x1000u; c += 0x10u)
        {
            const int32_t dc = gaussInterpolate(c, 0x4000, 0x4000, 0x4000, 0x4000);
            if (!expect(dc > 0x3F00 && dc <= 0x4040, "a DC level should pass through at unity gain") ||
                !expect(gaussInterpolate(c, -0x8000, -0x8000, -0x8000, -0x8000) >= -0x8000, "the result is clamped to 16 bits"))
                return false;
        }
        return true;
    }

    void setLinearSwitch(const char *value)
    {
#ifdef _WIN32
        _putenv_s("PS2X_SPU2_LINEAR_INTERP", value);
#else
        if (*value != '\0')
            setenv("PS2X_SPU2_LINEAR_INTERP", value, 1);
        else
            unsetenv("PS2X_SPU2_LINEAR_INTERP");
#endif
    }

    // Core 1 voice 0 plays an alternating full-scale square at half pitch; returns the DAC output.
    std::vector<int16_t> renderSquare()
    {
        IopMemory memory;
        setupOneShotVoice(memory, 0x5000u);
        std::vector<uint8_t> nibbles;
        for (uint32_t i = 0; i < 28u; ++i)
            nibbles.push_back((i & 1u) != 0u ? 8u : 7u);
        writeSpuRam(memory, 1u, 0x5000u, adpcmBlock(0u, 0u, 0x03u, nibbles)); // loop end + repeat
        memory.write16(kSpu + kCore1 + 0x04u, 0x0800u);
        memory.write16(kSpu + kCore1 + 0x1A0u, 1u);
        std::vector<int16_t> out;
        memory.mixSpu2(64u, out);
        return out;
    }

    bool testInterpolationSwitch()
    {
        setLinearSwitch("");
        const std::vector<int16_t> gauss = renderSquare();
        setLinearSwitch("1");
        const std::vector<int16_t> linear = renderSquare();
        setLinearSwitch("");
        // Linear reaches the square's full swing; the Gaussian kernel low-passes it.
        const auto swing = [](const std::vector<int16_t> &out)
        {
            const auto [lo, hi] = std::minmax_element(out.begin() + 40, out.end());
            return static_cast<int32_t>(*hi) - static_cast<int32_t>(*lo);
        };
        return expect(gauss != linear, "PS2X_SPU2_LINEAR_INTERP=1 should change the interpolation") &&
               expect(swing(gauss) < swing(linear), "Gaussian interpolation should soften a full-scale square");
    }

    // IRQA inside the reverb work area fires when the reverb touches it, like voice and DMA accesses.
    bool testReverbIrq()
    {
        setReverbSwitch("");
        const auto run = [](uint16_t attr)
        {
            IopMemory memory;
            setupReverbDelay(memory, attr);
            memory.write16(kSpu + kCore1 + 0x19Cu, 0x000Fu);
            memory.write16(kSpu + kCore1 + 0x19Eu, 0x0200u + 300u); // SAME write at cursor 300
            std::vector<int16_t> out;
            memory.mixSpu2(400u, out); // ~200 reverb steps: not there yet
            const bool early = memory.takeDmaStart().has_value();
            memory.mixSpu2(400u, out);
            const auto irq = memory.takeDmaStart();
            return std::pair<bool, bool>{early, irq && irq->irq == IopSpu2::kIrq};
        };
        const auto [earlyOn, firedOn] = run(0x80C0u); // core on, IRQ enabled, effects on
        const auto [earlyOff, firedOff] = run(0x8040u); // effects off: the work area is not touched
        if (!expect(!earlyOn, "the reverb IRQ must wait for the cursor to reach IRQA") ||
            !expect(firedOn, "a reverb work-area write at IRQA should raise the SPU2 interrupt") ||
            !expect(!earlyOff && !firedOff, "with effects off the reverb does not touch IRQA"))
            return false;
        return true;
    }
    // advance() lets frames wait and mixes them in batches, voice by voice. Nothing outside may notice: the same random
    // traffic, mixed one frame at a time, has to give the same samples, register reads and interrupts at the same frame.
    bool testBatchedMixingMatchesSingleFrames()
    {
        setReverbSwitch("");
        for (uint32_t seed = 1u; seed <= 24u; ++seed)
        {
            std::mt19937 rng(seed);
            const auto pick = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
            std::vector<uint8_t> iop(0x200000u);
            IopSpu2 single{std::span<uint8_t>(iop)}, batched{std::span<uint8_t>(iop)};
            const auto write = [&](uint32_t offset, uint32_t value)
            {
                single.write16(kSpu + offset, static_cast<uint16_t>(value));
                batched.write16(kSpu + offset, static_cast<uint16_t>(value));
            };
            const auto address = [&](uint32_t offset, uint32_t value)
            {
                write(offset, value >> 16u);
                write(offset + 2u, value & 0xFFFFu);
            };
            for (uint32_t block = 0; block < 0x800u; ++block) // looping, ending and loop start blocks
            {
                const uint32_t kind = pick(16u), flags = kind < 11u ? 0u : (kind < 13u ? 4u : (kind < 15u ? 3u : 1u));
                const uint16_t head = static_cast<uint16_t>(flags << 8u | pick(5u) << 4u | (2u + pick(9u)));
                std::memcpy(&iop[0x10000u + block * 16u], &head, 2u);
                for (uint32_t i = 2u; i < 16u; ++i)
                    iop[0x10000u + block * 16u + i] = static_cast<uint8_t>(rng());
            }
            address(0x1A8u, 0u);
            (void)single.startDma(0u, 0x10000u, 0x8000u, true);
            (void)batched.startDma(0u, 0x10000u, 0x8000u, true);
            const bool reverb = (seed & 1u) != 0u, special = seed % 5u == 0u;
            for (uint32_t core = 0; core < 2u; ++core)
            {
                const uint32_t base = core * kCore1, globals = 0x760u + core * 0x28u;
                write(base + 0x198u, core != 0u ? 0xF0Cu : 0xF00u);
                for (const uint32_t reg : {0x188u, 0x18Au, 0x190u, 0x192u})
                    write(base + reg, 0xFFFFu);
                for (uint32_t i = 0; i < 8u; ++i)
                    write(globals + i * 2u, i < 2u ? 0x3FFFu : 0x7FFFu);
                if (reverb)
                {
                    address(base + 0x2E0u, 0xE8000u + core * 0x10000u);
                    write(base + 0x33Cu, 0xEu + core);
                    for (uint32_t i = 0; i < 22u; ++i)
                        address(base + 0x2E4u + i * 4u, pick(0x2000u));
                    for (uint32_t i = 0; i < 10u; ++i)
                        write(globals + 0x14u + i * 2u, rng());
                    if (seed % 3u == 0u)
                        write(base + 0x18Cu, 0xFFFFu);
                }
                write(base + 0x19Au, reverb ? 0xC080u : 0xC000u);
            }

            std::vector<int16_t> expected, actual;
            for (uint32_t step = 0; step < 24000u; ++step)
            {
                const uint32_t frames = std::min(pick(8u) != 0u ? 1u : 1u + pick(40u), batched.framesUntilBlock());
                uint32_t events = 0u;
                for (uint32_t i = 0; i < frames; ++i)
                {
                    single.generate(1u, expected);
                    events |= single.takeEvents();
                }
                batched.advance(frames, actual);
                if (!expect(batched.takeEvents() == events, "a batch must raise interrupts in the same step as single frames"))
                    return false;
                if (pick(24u) != 0u)
                    continue;
                const uint32_t core = pick(2u) * kCore1, voice = pick(24u), base = core + voice * 16u;
                switch (pick(8u))
                {
                case 0u:
                    write(base + pick(2u) * 2u, 0x8000u | pick(4u) << 13u | (0x30u + pick(0x20u)));
                    break;
                case 1u:
                    write(core + (voice < 16u ? 0x1A4u : 0x1A6u), 1u << (voice & 15u));
                    break;
                case 2u: // interrupt when a voice reads this block
                    write(core + 0x19Au, reverb ? 0xC080u : 0xC000u);
                    address(core + 0x19Cu, pick(0x4000u));
                    write(core + 0x19Au, reverb ? 0xC0C0u : 0xC040u);
                    break;
                case 3u:
                    if (special)
                        write(core + 0x180u + pick(4u) * 2u, pick(2u) << pick(16u)); // pitch modulation, noise
                    break;
                case 4u:
                {
                    const uint32_t reg = pick(2u) != 0u ? base + 0xAu + pick(3u) * 2u : core + 0x1C0u + voice * 12u + pick(6u) * 2u;
                    if (!expect(single.read16(kSpu + reg) == batched.read16(kSpu + reg), "a register read must see every frame that is due"))
                        return false;
                    break;
                }
                default:
                    write(base, pick(0x4000u));
                    write(base + 2u, pick(0x4000u));
                    write(base + 4u, 0x100u + pick(0x2000u));
                    write(base + 6u, 0xFFu);
                    write(base + 8u, 0x1FC0u | pick(0x40u));
                    address(core + 0x1C0u + voice * 12u, pick(0x800u) * 8u);
                    write(core + (voice < 16u ? 0x1A0u : 0x1A2u), 1u << (voice & 15u));
                    break;
                }
            }
            single.generate(1u, expected);
            batched.generate(1u, actual);
            if (!expect(actual == expected, "batches must give the same samples as single frames") ||
                !expect(std::any_of(expected.begin(), expected.end(), [](int16_t sample) { return sample > 1000; }), "the test must make sound"))
                return false;
        }
        return true;
    }
}

int main()
{
    if (!testAdpcmDecode() || !testVoicePlaysAndEnds() || !testVoiceIrqAndKeyOff() || !testDmaWritesSoundRam() ||
        !testAutoDmaStreamsPcm() || !testReverbAddressing() || !testSweepCurves() ||
        !testMasterVolumeSweep() || !testReverbDelay() || !testNoiseVoice() || !testPitchModulation() ||
        !testGaussTable() || !testGaussInterpolation() || !testInterpolationSwitch() || !testReverbIrq() ||
        !testBatchedMixingMatchesSingleFrames())
        return EXIT_FAILURE;
    std::cout << "ps2xIOP SPU2 tests passed\n";
    return EXIT_SUCCESS;
}
