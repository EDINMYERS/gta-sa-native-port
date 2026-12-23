#include "iop_spu2.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kRamMask = IopSpu2::kRamWords - 1u;

        // Core-relative register offsets (bytes).
        constexpr uint32_t kRegPmon = 0x180u;
        constexpr uint32_t kRegNon = 0x184u;
        constexpr uint32_t kRegVmixL = 0x188u;
        constexpr uint32_t kRegVmixEL = 0x18Cu;
        constexpr uint32_t kRegVmixR = 0x190u;
        constexpr uint32_t kRegVmixER = 0x194u;
        constexpr uint32_t kRegMmix = 0x198u;
        constexpr uint32_t kRegAttr = 0x19Au;
        constexpr uint32_t kRegIrqaHi = 0x19Cu;
        constexpr uint32_t kRegIrqaLo = 0x19Eu;
        constexpr uint32_t kRegKonLo = 0x1A0u;
        constexpr uint32_t kRegKonHi = 0x1A2u;
        constexpr uint32_t kRegKoffLo = 0x1A4u;
        constexpr uint32_t kRegKoffHi = 0x1A6u;
        constexpr uint32_t kRegTsaHi = 0x1A8u;
        constexpr uint32_t kRegTsaLo = 0x1AAu;
        constexpr uint32_t kRegStd = 0x1ACu;
        constexpr uint32_t kRegAdmas = 0x1B0u;
        constexpr uint32_t kRegVoiceAddr = 0x1C0u;
        constexpr uint32_t kRegVoiceAddrEnd = kRegVoiceAddr + IopSpu2::kVoicesPerCore * 12u;
        constexpr uint32_t kRegEndxLo = 0x340u;
        constexpr uint32_t kRegEndxHi = 0x342u;
        constexpr uint32_t kRegStatx = 0x344u;

        // Reverb work area and address registers (hi/lo word pairs, offsets relative to the buffer
        // position, in PS1 order: dAPF1, dAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2,
        // dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF,
        // mLAPF1, mRAPF1, mLAPF2, mRAPF2). EEA holds only the high bits of the area's end.
        constexpr uint32_t kRegEsaHi = 0x2E0u;
        constexpr uint32_t kRegReverbAddr = 0x2E4u;
        constexpr uint32_t kRegEea = 0x33Cu;
        enum ReverbAddr : uint32_t
        {
            dAPF1, dAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2, dLSAME, dRSAME, mLDIFF, mRDIFF,
            mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2, kReverbAddrCount
        };

        // Global block at 0x760: per-core volumes and reverb coefficients 0x28 bytes apart, then
        // SPDIF/IRQ info.
        constexpr uint32_t kGlobalBase = 0x760u;
        constexpr uint32_t kCoreVolumeStride = 0x28u;
        constexpr uint32_t kRegMvolL = 0x00u;
        constexpr uint32_t kRegMvolR = 0x02u;
        constexpr uint32_t kRegEvolL = 0x04u;
        constexpr uint32_t kRegEvolR = 0x06u;
        constexpr uint32_t kRegAvolL = 0x08u;
        constexpr uint32_t kRegAvolR = 0x0Au;
        constexpr uint32_t kRegBvolL = 0x0Cu;
        constexpr uint32_t kRegBvolR = 0x0Eu;
        constexpr uint32_t kRegMvolxL = 0x10u;
        constexpr uint32_t kRegMvolxR = 0x12u;
        constexpr uint32_t kRegVIir = 0x14u;
        constexpr uint32_t kRegVComb1 = 0x16u;
        constexpr uint32_t kRegVComb2 = 0x18u;
        constexpr uint32_t kRegVComb3 = 0x1Au;
        constexpr uint32_t kRegVComb4 = 0x1Cu;
        constexpr uint32_t kRegVWall = 0x1Eu;
        constexpr uint32_t kRegVApf1 = 0x20u;
        constexpr uint32_t kRegVApf2 = 0x22u;
        constexpr uint32_t kRegVLin = 0x24u;
        constexpr uint32_t kRegVRin = 0x26u;
        constexpr uint32_t kRegIrqInfo = 0x7C2u;

        constexpr uint16_t kAttrEffectEnable = 0x0080u;
        constexpr uint16_t kAttrIrqEnable = 0x0040u;
        constexpr uint16_t kAttrCoreEnable = 0x8000u;
        constexpr uint16_t kStatxDmaReady = 0x0080u;

        constexpr uint8_t kFlagLoopEnd = 0x01u;
        constexpr uint8_t kFlagLoopRepeat = 0x02u;
        constexpr uint8_t kFlagLoopStart = 0x04u;

        constexpr int32_t kFilterPositive[5] = {0, 60, 115, 98, 122};
        constexpr int32_t kFilterNegative[5] = {0, 0, -52, -55, -60};

        int32_t clamp16(int32_t value)
        {
            return std::clamp(value, -0x8000, 0x7FFF);
        }

        uint32_t combineAddress(uint16_t hi, uint16_t lo)
        {
            return ((static_cast<uint32_t>(hi) << 16u) | lo) & kRamMask;
        }

        // Half-band resampling filter of the reverb unit (documented SPU coefficients, sum ~0x8000).
        constexpr int32_t kReverbFirTaps = 39;
        constexpr int32_t kReverbFir[kReverbFirTaps] = {
            -0x0001, 0x0000, 0x0002, 0x0000, -0x000A, 0x0000, 0x0023, 0x0000,
            -0x0067, 0x0000, 0x010A, 0x0000, -0x0268, 0x0000, 0x0534, 0x0000,
            -0x0B90, 0x0000, 0x2806, 0x4000, 0x2806, 0x0000, -0x0B90, 0x0000,
            0x0534, 0x0000, -0x0268, 0x0000, 0x010A, 0x0000, -0x0067, 0x0000,
            0x0023, 0x0000, -0x000A, 0x0000, 0x0002, 0x0000, -0x0001};

        int32_t fir(const std::array<int16_t, 64> &ring, uint32_t newest)
        {
            int32_t sum = 0;
            for (int32_t tap = 0; tap < kReverbFirTaps; ++tap)
                sum += kReverbFir[tap] * ring[(newest - static_cast<uint32_t>(tap)) & 63u];
            return sum;
        }

        int32_t mul15(int32_t a, int32_t b)
        {
            return (a * b) >> 15;
        }

        bool envFlag(const char *name)
        {
            const char *value = std::getenv(name);
            return value != nullptr && *value != '\0' && *value != '0';
        }
    }

    const std::array<int16_t, 512> &gaussTable()
    {
        // The hardware table is a fixed 512-entry ROM constant. It is generated here from the closed form
        // that public emulator documentation gives for it (a sinc under a three-term cosine window, then
        // every group of four weights corrected so that it sums to 0x7F80); all 512 results equal the
        // published listing (psx-spx, "SPU Interpolation") and PCSX2's table (SPU2/interpolate_table.h).
        static const std::array<int16_t, 512> table = []
        {
            constexpr double kPi = 3.14159265358979323846;
            std::array<double, 512> raw{};
            double total = 0.0;
            for (uint32_t n = 0; n < 512u; ++n)
            {
                const double k = 0.5 + n;
                const double sinc = std::sin(kPi * k * 2.048 / 1024.0);
                const double window = (std::cos(kPi * k * 2.0 / 1023.0) - 1.0) * 0.5 +
                                      (std::cos(kPi * k * 4.0 / 1023.0) - 1.0) * 0.08 + 1.0;
                raw[511u - n] = sinc * window / k;
                total += raw[511u - n];
            }
            const double scale = 0x7F80 * 128.0 / total;
            for (double &weight : raw)
                weight *= scale;

            std::array<int16_t, 512> out{};
            for (uint32_t phase = 0; phase < 128u; ++phase)
            {
                const uint32_t taps[4] = {phase, phase + 256u, 511u - phase, 255u - phase};
                double excess = -static_cast<double>(0x7F80);
                for (const uint32_t tap : taps)
                    excess += raw[tap];
                for (const uint32_t tap : taps)
                    out[tap] = static_cast<int16_t>(std::lrint(raw[tap] - excess / 4.0));
            }
            return out;
        }();
        return table;
    }

    int32_t gaussInterpolate(uint32_t counter, int32_t oldest, int32_t older, int32_t old, int32_t newest)
    {
        const std::array<int16_t, 512> &g = gaussTable();
        const uint32_t i = (counter >> 4u) & 0xFFu;
        int32_t out = (g[0xFFu - i] * oldest) >> 15;
        out += (g[0x1FFu - i] * older) >> 15;
        out += (g[0x100u + i] * old) >> 15;
        out += (g[i] * newest) >> 15;
        return std::clamp(out, -0x8000, 0x7FFF);
    }

    int32_t stepEnvelope(int32_t level, uint32_t &counter, uint32_t rate, bool decrease, bool exponential)
    {
        // Envelope timing as documented for the PS1 SPU, which the SPU2 keeps for ADSR and sweeps.
        const int32_t shift = static_cast<int32_t>((rate >> 2u) & 0x1Fu);
        const int32_t stepBits = static_cast<int32_t>(rate & 3u);
        int32_t step = decrease ? (-8 + stepBits) : (7 - stepBits);
        uint32_t cycles = 1u << std::clamp(shift - 11, 0, 30);
        step *= 1 << std::max(0, 11 - shift);
        if (exponential && !decrease && level > 0x6000)
            cycles *= 4u;
        if (exponential && decrease)
            step = (step * level) >> 15;

        if (++counter < cycles)
            return level;
        counter = 0u;
        return std::clamp(level + step, 0, 0x7FFF);
    }

    void VolumeSweep::write(uint16_t value)
    {
        reg = value;
        counter = 0u;
        if ((value & 0x8000u) == 0u)
        {
            level = static_cast<int16_t>(static_cast<uint16_t>(value << 1u));
            sweeping = false;
            return;
        }
        // A sweep starts from the current level.
        sweeping = true;
    }

    void VolumeSweep::tick()
    {
        if (!sweeping)
            return;
        const bool exponential = (reg & 0x4000u) != 0u;
        const bool decrease = (reg & 0x2000u) != 0u;
        const bool negative = (reg & 0x1000u) != 0u;
        // Negative phase runs the same curve on the inverted level (0 down to -0x7FFF).
        const int32_t magnitude = std::clamp(negative ? -level : level, 0, 0x7FFF);
        const int32_t next = stepEnvelope(magnitude, counter, reg & 0x7Fu, decrease, exponential);
        level = negative ? -next : next;
        if (decrease ? next == 0 : next == 0x7FFF)
            sweeping = false;
    }

    uint32_t reverbAreaSize(uint32_t esa, uint32_t eeaHi)
    {
        const uint32_t start = esa & kRamMask;
        const uint32_t end = ((eeaHi << 16u) | 0xFFFFu) & kRamMask;
        return end >= start ? end - start + 1u : 0u;
    }

    uint32_t reverbAddress(uint32_t esa, uint32_t eeaHi, uint32_t cursor, int32_t offset)
    {
        const uint32_t start = esa & kRamMask;
        const uint32_t size = reverbAreaSize(esa, eeaHi);
        if (size == 0u)
            return start;
        int64_t position = (static_cast<int64_t>(cursor) + offset) % static_cast<int64_t>(size);
        if (position < 0)
            position += size;
        return (start + static_cast<uint32_t>(position)) & kRamMask;
    }

    void decodeAdpcmBlock(const uint16_t *block, int16_t *out, AdpcmHistory &history)
    {
        const uint8_t header = static_cast<uint8_t>(block[0] & 0xFFu);
        uint32_t shift = header & 0x0Fu;
        if (shift > 12u)
            shift = 9u; // reserved shifts behave like 9 on hardware
        const uint32_t filter = std::min<uint32_t>((header >> 4u) & 0x07u, 4u);
        const int32_t positive = kFilterPositive[filter];
        const int32_t negative = kFilterNegative[filter];

        for (uint32_t i = 0; i < 28u; ++i)
        {
            const uint16_t word = block[1u + i / 4u];
            const uint16_t nibble = static_cast<uint16_t>((word >> ((i & 3u) * 4u)) & 0x0Fu);
            int32_t sample = static_cast<int16_t>(static_cast<uint16_t>(nibble << 12u)) >> shift;
            sample += (history.prev1 * positive + history.prev2 * negative + 32) >> 6;
            sample = clamp16(sample);
            history.prev2 = history.prev1;
            history.prev1 = sample;
            out[i] = static_cast<int16_t>(sample);
        }
    }

    IopSpu2::IopSpu2(std::span<uint8_t> iopRam)
        : m_iopRam(iopRam), m_ram(kRamWords), m_reverbEnabled(!envFlag("PS2X_SPU2_NO_REVERB")),
          m_linearInterp(envFlag("PS2X_SPU2_LINEAR_INTERP"))
    {
        reset();
    }

    void IopSpu2::reset()
    {
        std::fill(m_ram.begin(), m_ram.end(), uint16_t{0});
        m_cores = {};
        m_globals = {};
        m_irqInfo = 0u;
        m_admaFrame = 0u;
        m_events = 0u;
    }

    uint32_t IopSpu2::takeEvents() noexcept
    {
        const uint32_t events = m_events;
        m_events = 0u;
        return events;
    }

    int32_t IopSpu2::plainVolume(uint32_t reg) const
    {
        return static_cast<int16_t>(m_globals[reg / 2u]);
    }

    uint16_t IopSpu2::read16(uint32_t phys)
    {
        const uint32_t offset = (phys - kBase) & ~1u;
        if (offset < kGlobalBase)
            return readCore(offset >> 10u, offset & 0x3FFu);
        if (offset == kRegIrqInfo)
        {
            // libsd's handler reads which core fired; the bits clear once read.
            const uint16_t info = m_irqInfo;
            m_irqInfo = 0u;
            return info;
        }
        const uint32_t global = offset - kGlobalBase;
        if (global < 2u * kCoreVolumeStride)
        {
            // MVOLX reports the current (possibly sweeping) master volume.
            const uint32_t reg = global % kCoreVolumeStride;
            if (reg == kRegMvolxL || reg == kRegMvolxR)
                return static_cast<uint16_t>(m_cores[global / kCoreVolumeStride].master[reg == kRegMvolxR ? 1u : 0u].level);
        }
        return m_globals[global / 2u];
    }

    void IopSpu2::write16(uint32_t phys, uint16_t value)
    {
        const uint32_t offset = (phys - kBase) & ~1u;
        if (offset < kGlobalBase)
        {
            writeCore(offset >> 10u, offset & 0x3FFu, value);
            return;
        }
        const uint32_t global = offset - kGlobalBase;
        m_globals[global / 2u] = value;
        if (global < 2u * kCoreVolumeStride)
        {
            const uint32_t reg = global % kCoreVolumeStride;
            if (reg == kRegMvolL || reg == kRegMvolR)
                m_cores[global / kCoreVolumeStride].master[reg == kRegMvolR ? 1u : 0u].write(value);
        }
    }

    uint16_t IopSpu2::readCore(uint32_t coreIndex, uint32_t reg)
    {
        Core &core = m_cores[coreIndex];
        if (reg < kRegPmon)
        {
            const Voice &voice = core.voices[reg >> 4u];
            switch (reg & 0x0Fu)
            {
            case 0x0A:
                return static_cast<uint16_t>(voice.envelope);
            case 0x0C:
                return static_cast<uint16_t>(voice.volumeLeft.level);
            case 0x0E:
                return static_cast<uint16_t>(voice.volumeRight.level);
            default:
                return core.regs[reg / 2u];
            }
        }
        if (reg >= kRegVoiceAddr && reg < kRegVoiceAddrEnd)
        {
            const Voice &voice = core.voices[(reg - kRegVoiceAddr) / 12u];
            uint32_t address = 0u;
            switch ((reg - kRegVoiceAddr) % 12u)
            {
            case 0:
            case 2:
                address = voice.startAddress;
                break;
            case 4:
            case 6:
                address = voice.loopAddress;
                break;
            default:
                address = voice.blockAddress;
                break;
            }
            return ((reg - kRegVoiceAddr) % 4u) == 0u ? static_cast<uint16_t>(address >> 16u)
                                                     : static_cast<uint16_t>(address);
        }
        switch (reg)
        {
        case kRegAttr:
            return core.attr;
        case kRegIrqaHi:
            return static_cast<uint16_t>(core.irqAddress >> 16u);
        case kRegIrqaLo:
            return static_cast<uint16_t>(core.irqAddress);
        case kRegTsaHi:
            return static_cast<uint16_t>(core.transferAddress >> 16u);
        case kRegTsaLo:
            return static_cast<uint16_t>(core.transferAddress);
        case kRegStd:
        {
            const uint16_t value = m_ram[core.transferAddress];
            core.transferAddress = (core.transferAddress + 1u) & kRamMask;
            return value;
        }
        case kRegAdmas:
            return core.admas;
        case kRegEndxLo:
            return static_cast<uint16_t>(core.endFlags);
        case kRegEndxHi:
            return static_cast<uint16_t>(core.endFlags >> 16u);
        case kRegStatx:
            return core.statx;
        default:
            return core.regs[reg / 2u];
        }
    }

    void IopSpu2::writeCore(uint32_t coreIndex, uint32_t reg, uint16_t value)
    {
        Core &core = m_cores[coreIndex];
        core.regs[reg / 2u] = value;
        if (reg < kRegPmon)
        {
            Voice &voice = core.voices[reg >> 4u];
            switch (reg & 0x0Fu)
            {
            case 0x00:
                voice.volumeLeft.write(value);
                break;
            case 0x02:
                voice.volumeRight.write(value);
                break;
            case 0x04:
                voice.pitch = value;
                break;
            case 0x06:
                voice.adsr1 = value;
                break;
            case 0x08:
                voice.adsr2 = value;
                break;
            case 0x0A:
                voice.envelope = value & 0x7FFF;
                break;
            default:
                break;
            }
            return;
        }
        if (reg >= kRegVoiceAddr && reg < kRegVoiceAddrEnd)
        {
            Voice &voice = core.voices[(reg - kRegVoiceAddr) / 12u];
            const uint32_t field = (reg - kRegVoiceAddr) % 12u;
            const bool high = (field % 4u) == 0u;
            const auto merge = [&](uint32_t current)
            {
                return high ? combineAddress(value, static_cast<uint16_t>(current))
                            : combineAddress(static_cast<uint16_t>(current >> 16u), value);
            };
            if (field < 4u)
            {
                voice.startAddress = merge(voice.startAddress);
            }
            else if (field < 8u)
            {
                // A loop address set by the driver wins over loop-start flags in the sample data.
                voice.loopAddress = merge(voice.loopAddress);
                voice.customLoop = true;
            }
            else
            {
                voice.nextAddress = merge(voice.nextAddress);
                voice.blockAddress = voice.nextAddress;
                voice.fresh = true;
            }
            return;
        }

        switch (reg)
        {
        case kRegAttr:
            core.attr = value;
            // libsd resets a core by clearing ATTR and then waits for STATX to read idle.
            if ((value & kAttrCoreEnable) == 0u)
                core.statx = 0u;
            if ((value & kAttrIrqEnable) == 0u)
                m_irqInfo = static_cast<uint16_t>(m_irqInfo & ~(4u << coreIndex));
            break;
        case kRegIrqaHi:
            core.irqAddress = combineAddress(value, static_cast<uint16_t>(core.irqAddress));
            break;
        case kRegIrqaLo:
            core.irqAddress = combineAddress(static_cast<uint16_t>(core.irqAddress >> 16u), value);
            break;
        case kRegKonLo:
            keyOn(core, value);
            break;
        case kRegKonHi:
            keyOn(core, static_cast<uint32_t>(value & 0xFFu) << 16u);
            break;
        case kRegKoffLo:
            keyOff(core, value);
            break;
        case kRegKoffHi:
            keyOff(core, static_cast<uint32_t>(value & 0xFFu) << 16u);
            break;
        case kRegTsaHi:
            core.transferAddress = combineAddress(value, static_cast<uint16_t>(core.transferAddress));
            break;
        case kRegTsaLo:
            core.transferAddress = combineAddress(static_cast<uint16_t>(core.transferAddress >> 16u), value);
            break;
        case kRegStd:
            m_ram[core.transferAddress] = value;
            checkIrqAll(core.transferAddress, 1u);
            core.transferAddress = (core.transferAddress + 1u) & kRamMask;
            break;
        case kRegAdmas:
            core.admas = value;
            if ((value & (1u << coreIndex)) == 0u)
                core.adma.active = false;
            break;
        case kRegEndxLo:
        case kRegEndxHi:
            core.endFlags = 0u;
            break;
        default:
            break;
        }
    }

    void IopSpu2::keyOn(Core &core, uint32_t mask)
    {
        for (uint32_t i = 0; i < kVoicesPerCore; ++i)
        {
            if ((mask & (1u << i)) == 0u)
                continue;
            Voice &voice = core.voices[i];
            voice.phase = Phase::Attack;
            voice.envelope = 0;
            voice.envelopeCounter = 0u;
            voice.nextAddress = voice.startAddress;
            voice.blockAddress = voice.startAddress;
            voice.customLoop = false;
            voice.fresh = true;
            voice.blockFlags = 0u;
            voice.pitchCounter = 0u;
            voice.sampleIndex = 28u;
            voice.history = {};
            voice.oldest = 0;
            voice.older = 0;
            voice.previous = 0;
            voice.current = 0;
            core.endFlags &= ~(1u << i);
        }
    }

    void IopSpu2::keyOff(Core &core, uint32_t mask)
    {
        for (uint32_t i = 0; i < kVoicesPerCore; ++i)
        {
            if ((mask & (1u << i)) != 0u && core.voices[i].phase != Phase::Off)
            {
                core.voices[i].phase = Phase::Release;
                core.voices[i].envelopeCounter = 0u;
            }
        }
    }

    void IopSpu2::checkIrq(uint32_t coreIndex, uint32_t start, uint32_t count)
    {
        Core &core = m_cores[coreIndex];
        if ((core.attr & kAttrIrqEnable) == 0u || (m_irqInfo & (4u << coreIndex)) != 0u)
            return;
        const uint32_t distance = (core.irqAddress - start) & kRamMask;
        if (distance >= count)
            return;
        m_irqInfo = static_cast<uint16_t>(m_irqInfo | (4u << coreIndex));
        m_events |= EventIrq;
    }

    void IopSpu2::checkIrqAll(uint32_t start, uint32_t count)
    {
        // Either core's IRQ address matches accesses made on behalf of both cores.
        checkIrq(0u, start, count);
        checkIrq(1u, start, count);
    }

    void IopSpu2::loadBlock(uint32_t coreIndex, Voice &voice, uint32_t voiceIndex)
    {
        Core &core = m_cores[coreIndex];
        if (!voice.fresh)
        {
            if ((voice.blockFlags & kFlagLoopEnd) != 0u)
            {
                core.endFlags |= 1u << voiceIndex;
                voice.nextAddress = voice.loopAddress;
                if ((voice.blockFlags & kFlagLoopRepeat) == 0u)
                {
                    // End without repeat: the voice is silenced at once, not released.
                    voice.phase = Phase::Off;
                    voice.envelope = 0;
                }
            }
            else
            {
                voice.nextAddress = (voice.blockAddress + 8u) & kRamMask;
            }
        }
        voice.fresh = false;
        voice.blockAddress = voice.nextAddress & kRamMask & ~7u;

        uint16_t block[8];
        for (uint32_t i = 0; i < 8u; ++i)
            block[i] = m_ram[(voice.blockAddress + i) & kRamMask];
        voice.blockFlags = static_cast<uint8_t>(block[0] >> 8u);
        if ((voice.blockFlags & kFlagLoopStart) != 0u && !voice.customLoop)
            voice.loopAddress = voice.blockAddress;
        checkIrqAll(voice.blockAddress, 8u);
        decodeAdpcmBlock(block, voice.samples.data(), voice.history);
        voice.sampleIndex = 0u;
    }

    int32_t IopSpu2::nextSample(uint32_t coreIndex, Voice &voice, uint32_t voiceIndex)
    {
        if (voice.sampleIndex >= 28u)
            loadBlock(coreIndex, voice, voiceIndex);
        return voice.samples[voice.sampleIndex++];
    }

    void IopSpu2::tickEnvelope(Voice &voice)
    {
        const int32_t sustainLevel = static_cast<int32_t>(((voice.adsr1 & 0x0Fu) + 1u) * 0x800u);
        if (voice.phase == Phase::Decay && voice.envelope <= sustainLevel)
        {
            voice.phase = Phase::Sustain;
            voice.envelopeCounter = 0u;
        }

        uint32_t rate = 0u;
        bool decrease = false;
        bool exponential = false;
        switch (voice.phase)
        {
        case Phase::Attack:
            rate = (voice.adsr1 >> 8u) & 0x7Fu;
            exponential = (voice.adsr1 & 0x8000u) != 0u;
            break;
        case Phase::Decay:
            rate = ((voice.adsr1 >> 4u) & 0x0Fu) << 2u;
            decrease = true;
            exponential = true;
            break;
        case Phase::Sustain:
            rate = (voice.adsr2 >> 6u) & 0x7Fu;
            decrease = (voice.adsr2 & 0x4000u) != 0u;
            exponential = (voice.adsr2 & 0x8000u) != 0u;
            break;
        case Phase::Release:
            rate = (voice.adsr2 & 0x1Fu) << 2u;
            decrease = true;
            exponential = (voice.adsr2 & 0x0020u) != 0u;
            break;
        case Phase::Off:
            return;
        }

        voice.envelope = stepEnvelope(voice.envelope, voice.envelopeCounter, rate, decrease, exponential);
        if (voice.envelopeCounter != 0u)
            return;

        switch (voice.phase)
        {
        case Phase::Attack:
            if (voice.envelope >= 0x7FFF)
            {
                voice.phase = Phase::Decay;
                voice.envelopeCounter = 0u;
            }
            break;
        case Phase::Decay:
            if (voice.envelope <= sustainLevel)
            {
                voice.phase = Phase::Sustain;
                voice.envelopeCounter = 0u;
            }
            break;
        case Phase::Release:
            if (voice.envelope == 0)
                voice.phase = Phase::Off;
            break;
        default:
            break;
        }
    }

    void IopSpu2::tickNoise(Core &core)
    {
        // Noise clock in ATTR bits 8-13 (shift 10-13, step 8-9), as the PS1 SPUCNT noise clock.
        const uint32_t shift = (core.attr >> 10u) & 0x0Fu;
        const int32_t step = static_cast<int32_t>((core.attr >> 8u) & 3u) + 4;
        core.noiseTimer -= step;
        if (core.noiseTimer >= 0)
            return;
        const uint16_t level = core.noiseLevel;
        const uint16_t parity = static_cast<uint16_t>(((level >> 15u) ^ (level >> 12u) ^ (level >> 11u) ^ (level >> 10u) ^ 1u) & 1u);
        core.noiseLevel = static_cast<uint16_t>((level << 1u) | parity);
        const int32_t reload = static_cast<int32_t>(0x20000u >> shift);
        core.noiseTimer += reload;
        if (core.noiseTimer < 0)
            core.noiseTimer += reload;
    }

    bool IopSpu2::startDma(uint32_t coreIndex, uint32_t madr, uint32_t bytes, bool toSpu)
    {
        Core &core = m_cores[coreIndex & 1u];
        madr &= 0x1FFFFFu;
        if (toSpu && (core.admas & (1u << coreIndex)) != 0u)
        {
            core.adma = {true, madr, bytes};
            return false;
        }

        const uint32_t available = madr < m_iopRam.size() ? static_cast<uint32_t>(m_iopRam.size()) - madr : 0u;
        const uint32_t words = std::min(bytes, available) / 2u;
        uint8_t *iop = m_iopRam.data() + madr;
        for (uint32_t i = 0; i < words; ++i)
        {
            const uint32_t address = (core.transferAddress + i) & kRamMask;
            if (toSpu)
                std::memcpy(&m_ram[address], iop + i * 2u, 2u);
            else
                std::memcpy(iop + i * 2u, &m_ram[address], 2u);
        }
        checkIrqAll(core.transferAddress, words);
        core.transferAddress = (core.transferAddress + words) & kRamMask;
        // libsd's DMA handler spins until the core reports the transfer drained.
        core.statx |= kStatxDmaReady;
        return true;
    }

    void IopSpu2::pullAdmaBlock(uint32_t coreIndex)
    {
        Core &core = m_cores[coreIndex];
        core.inputLeft.fill(0);
        core.inputRight.fill(0);
        if ((core.admas & (1u << coreIndex)) == 0u || !core.adma.active)
            return;

        // Each block is 256 left samples followed by 256 right samples.
        constexpr uint32_t kBlockBytes = kAdmaBlockFrames * 4u;
        const uint32_t bytes = std::min(core.adma.remaining, kBlockBytes);
        const uint32_t address = core.adma.address;
        const auto copy = [&](uint32_t offset, std::array<int16_t, kAdmaBlockFrames> &target)
        {
            const uint32_t length = std::min<uint32_t>(bytes > offset ? bytes - offset : 0u, kBlockBytes / 2u);
            if (address + offset + length <= m_iopRam.size())
                std::memcpy(target.data(), m_iopRam.data() + address + offset, length);
        };
        copy(0u, core.inputLeft);
        copy(kBlockBytes / 2u, core.inputRight);

        // Mirror the block into the core's input area so IRQ addresses there fire like on hardware.
        const uint32_t base = 0x2000u + coreIndex * 0x400u + core.admaHalf * 0x100u;
        std::memcpy(&m_ram[base], core.inputLeft.data(), kBlockBytes / 2u);
        std::memcpy(&m_ram[base + 0x200u], core.inputRight.data(), kBlockBytes / 2u);
        checkIrqAll(base, 0x100u);
        checkIrqAll(base + 0x200u, 0x100u);
        core.admaHalf ^= 1u;

        core.adma.address += bytes;
        core.adma.remaining -= bytes;
        if (core.adma.remaining == 0u)
        {
            core.adma.active = false;
            core.statx |= kStatxDmaReady;
            m_events |= coreIndex == 0u ? EventDmaDone0 : EventDmaDone1;
        }
    }

    void IopSpu2::reverbStep(uint32_t coreIndex, int32_t inLeft, int32_t inRight, int32_t &outLeft, int32_t &outRight)
    {
        // The documented PS1/PS2 reverb: four IIR reflections (same side and cross side), four comb
        // taps and two all-pass stages, all stored in the core's work area in sound RAM.
        Core &core = m_cores[coreIndex];
        Reverb &reverb = core.reverb;
        outLeft = 0;
        outRight = 0;
        const uint32_t esa = combineAddress(core.regs[kRegEsaHi / 2u], core.regs[kRegEsaHi / 2u + 1u]);
        const uint32_t eea = core.regs[kRegEea / 2u];
        const uint32_t size = reverbAreaSize(esa, eea);
        if (size == 0u)
            return;
        if (reverb.cursor >= size)
            reverb.cursor = 0u;

        int32_t addr[kReverbAddrCount];
        for (uint32_t i = 0; i < kReverbAddrCount; ++i)
        {
            const uint32_t reg = (kRegReverbAddr + i * 4u) / 2u;
            addr[i] = static_cast<int32_t>(combineAddress(core.regs[reg], core.regs[reg + 1u]));
        }
        // Work-area reads and writes match IRQA like voice fetches and DMA do (both cores' IRQA).
        const auto read = [&](int32_t offset) -> int32_t
        {
            const uint32_t address = reverbAddress(esa, eea, reverb.cursor, offset);
            checkIrqAll(address, 1u);
            return static_cast<int16_t>(m_ram[address]);
        };
        const auto write = [&](int32_t offset, int32_t value)
        {
            const uint32_t address = reverbAddress(esa, eea, reverb.cursor, offset);
            checkIrqAll(address, 1u);
            m_ram[address] = static_cast<uint16_t>(clamp16(value));
        };

        const uint32_t g = kCoreVolumeStride * coreIndex;
        const int32_t vIir = plainVolume(g + kRegVIir);
        const int32_t vWall = plainVolume(g + kRegVWall);
        const int32_t vApf1 = plainVolume(g + kRegVApf1);
        const int32_t vApf2 = plainVolume(g + kRegVApf2);
        const int32_t left = mul15(inLeft, plainVolume(g + kRegVLin));
        const int32_t right = mul15(inRight, plainVolume(g + kRegVRin));

        // [m] = (in + [d] * vWALL - [m - 1]) * vIIR + [m - 1]
        const auto reflect = [&](int32_t input, uint32_t dst, uint32_t src)
        {
            const int32_t previous = read(addr[dst] - 1);
            return mul15(clamp16(input + mul15(read(addr[src]), vWall) - previous), vIir) + previous;
        };
        const int32_t sameL = reflect(left, mLSAME, dLSAME);
        const int32_t sameR = reflect(right, mRSAME, dRSAME);
        const int32_t diffL = reflect(left, mLDIFF, dRDIFF);
        const int32_t diffR = reflect(right, mRDIFF, dLDIFF);
        write(addr[mLSAME], sameL);
        write(addr[mRSAME], sameR);
        write(addr[mLDIFF], diffL);
        write(addr[mRDIFF], diffR);

        const auto comb = [&](uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4)
        {
            return clamp16(mul15(plainVolume(g + kRegVComb1), read(addr[c1])) + mul15(plainVolume(g + kRegVComb2), read(addr[c2])) +
                           mul15(plainVolume(g + kRegVComb3), read(addr[c3])) + mul15(plainVolume(g + kRegVComb4), read(addr[c4])));
        };
        // [m] = out - vAPF * [m - d]; out = [m] * vAPF + [m - d]
        const auto allPass = [&](int32_t value, uint32_t dst, int32_t delay, int32_t gain)
        {
            const int32_t delayed = read(addr[dst] - delay);
            const int32_t fed = clamp16(value - mul15(gain, delayed));
            write(addr[dst], fed);
            return clamp16(mul15(fed, gain) + delayed);
        };
        outLeft = allPass(allPass(comb(mLCOMB1, mLCOMB2, mLCOMB3, mLCOMB4), mLAPF1, addr[dAPF1], vApf1), mLAPF2, addr[dAPF2], vApf2);
        outRight = allPass(allPass(comb(mRCOMB1, mRCOMB2, mRCOMB3, mRCOMB4), mRAPF1, addr[dAPF1], vApf1), mRAPF2, addr[dAPF2], vApf2);

        reverb.cursor = (reverb.cursor + 1u) % size;
    }

    void IopSpu2::processReverb(uint32_t coreIndex, int32_t wetLeft, int32_t wetRight, int32_t &outLeft, int32_t &outRight)
    {
        Core &core = m_cores[coreIndex];
        Reverb &reverb = core.reverb;
        if (!m_reverbEnabled || (core.attr & kAttrEffectEnable) == 0u)
        {
            // ATTR effect enable off: the reverb neither reads nor writes its work area.
            if (!reverb.idle)
            {
                const uint32_t cursor = reverb.cursor;
                reverb = Reverb{};
                reverb.cursor = cursor;
            }
            outLeft = 0;
            outRight = 0;
            return;
        }
        reverb.idle = false;

        // The reverb runs at half the output rate: the wet input goes through the half-band FIR on
        // every other frame, and its output is zero-stuffed back to 48 kHz through the same FIR.
        const uint32_t ring = reverb.ring;
        reverb.inLeft[ring] = static_cast<int16_t>(clamp16(wetLeft));
        reverb.inRight[ring] = static_cast<int16_t>(clamp16(wetRight));
        int32_t stepLeft = 0;
        int32_t stepRight = 0;
        if (reverb.odd)
            reverbStep(coreIndex, clamp16(fir(reverb.inLeft, ring) >> 15), clamp16(fir(reverb.inRight, ring) >> 15), stepLeft, stepRight);
        reverb.outLeft[ring] = static_cast<int16_t>(stepLeft);
        reverb.outRight[ring] = static_cast<int16_t>(stepRight);
        // Each output phase sees half the filter (~0x4000), hence >> 14.
        outLeft = clamp16(fir(reverb.outLeft, ring) >> 14);
        outRight = clamp16(fir(reverb.outRight, ring) >> 14);
        reverb.ring = (ring + 1u) & 63u;
        reverb.odd = !reverb.odd;
    }

    void IopSpu2::generate(uint32_t frames, std::vector<int16_t> &out)
    {
        out.reserve(out.size() + frames * 2u);
        for (uint32_t frame = 0; frame < frames; ++frame)
        {
            if (m_admaFrame == 0u)
            {
                pullAdmaBlock(0u);
                pullAdmaBlock(1u);
            }

            int32_t external[2] = {0, 0};
            int32_t result[2] = {0, 0};
            for (uint32_t coreIndex = 0; coreIndex < 2u; ++coreIndex)
            {
                Core &core = m_cores[coreIndex];
                const auto mask = [&](uint32_t reg)
                {
                    return core.regs[reg / 2u] | (static_cast<uint32_t>(core.regs[reg / 2u + 1u]) << 16u);
                };
                const uint32_t vmixL = mask(kRegVmixL);
                const uint32_t vmixR = mask(kRegVmixR);
                const uint32_t vmixEL = mask(kRegVmixEL);
                const uint32_t vmixER = mask(kRegVmixER);
                const uint32_t pmon = mask(kRegPmon) & ~1u; // voice 0 has no previous voice
                const uint32_t non = mask(kRegNon);
                tickNoise(core);

                int32_t dryL = 0;
                int32_t dryR = 0;
                int32_t wetL = 0;
                int32_t wetR = 0;
                int32_t previousOutput = 0; // OUTX of the previous voice, for pitch modulation
                for (uint32_t i = 0; i < kVoicesPerCore; ++i)
                {
                    Voice &voice = core.voices[i];
                    if (voice.volumeLeft.sweeping) // most voices do not sweep: skip the call (tick() returns at once)
                        voice.volumeLeft.tick();
                    if (voice.volumeRight.sweeping) // most voices do not sweep: skip the call (tick() returns at once)
                        voice.volumeRight.tick();
                    if (voice.phase == Phase::Off)
                    {
                        previousOutput = 0;
                        continue;
                    }

                    uint32_t step = voice.pitch;
                    if ((pmon & (1u << i)) != 0u)
                    {
                        // Factor 0..1.99 from the previous voice; pitches above 0x7FFF act as negative.
                        const int32_t factor = previousOutput + 0x8000;
                        step = static_cast<uint32_t>((static_cast<int32_t>(static_cast<int16_t>(voice.pitch)) * factor) >> 15) & 0xFFFFu;
                    }
                    voice.pitchCounter += std::min<uint32_t>(step, 0x3FFFu);
                    while (voice.pitchCounter >= 0x1000u && voice.phase != Phase::Off)
                    {
                        voice.pitchCounter -= 0x1000u;
                        voice.oldest = voice.older;
                        voice.older = voice.previous;
                        voice.previous = voice.current;
                        voice.current = nextSample(coreIndex, voice, i);
                    }
                    if (voice.phase == Phase::Off)
                    {
                        previousOutput = 0;
                        continue;
                    }

                    int32_t sample = 0;
                    if ((non & (1u << i)) != 0u)
                    {
                        // Noise replaces the decoded sample; ADPCM decoding still runs for the loop flags.
                        sample = static_cast<int16_t>(core.noiseLevel);
                    }
                    else if (m_linearInterp)
                    {
                        const int32_t fraction = static_cast<int32_t>(voice.pitchCounter);
                        sample = voice.previous + (((voice.current - voice.previous) * fraction) >> 12);
                    }
                    else
                    {
                        sample = gaussInterpolate(voice.pitchCounter, voice.oldest, voice.older, voice.previous, voice.current);
                    }
                    const int32_t value = (sample * voice.envelope) >> 15;
                    previousOutput = value;
                    tickEnvelope(voice);
                    const int32_t left = (value * voice.volumeLeft.level) >> 15;
                    const int32_t right = (value * voice.volumeRight.level) >> 15;
                    const uint32_t bit = 1u << i;
                    if ((vmixL & bit) != 0u)
                        dryL += left;
                    if ((vmixR & bit) != 0u)
                        dryR += right;
                    if ((vmixEL & bit) != 0u)
                        wetL += left;
                    if ((vmixER & bit) != 0u)
                        wetR += right;
                }

                const uint32_t volumes = kCoreVolumeStride * coreIndex;
                const uint16_t mmix = core.regs[kRegMmix / 2u];
                const int32_t inputL = (core.inputLeft[m_admaFrame] * plainVolume(volumes + kRegBvolL)) >> 15;
                const int32_t inputR = (core.inputRight[m_admaFrame] * plainVolume(volumes + kRegBvolR)) >> 15;
                const int32_t extL = (external[0] * plainVolume(volumes + kRegAvolL)) >> 15;
                const int32_t extR = (external[1] * plainVolume(volumes + kRegAvolR)) >> 15;

                int32_t left = 0;
                int32_t right = 0;
                if (mmix & 0x0800u)
                    left += clamp16(dryL);
                if (mmix & 0x0400u)
                    right += clamp16(dryR);
                if (mmix & 0x0080u)
                    left += inputL;
                if (mmix & 0x0040u)
                    right += inputR;
                if (mmix & 0x0008u)
                    left += extL;
                if (mmix & 0x0004u)
                    right += extR;

                // Wet sends: voices (VMIXEL/VMIXER), sound data input and external input.
                int32_t sendL = 0;
                int32_t sendR = 0;
                if (mmix & 0x0200u)
                    sendL += clamp16(wetL);
                if (mmix & 0x0100u)
                    sendR += clamp16(wetR);
                if (mmix & 0x0020u)
                    sendL += inputL;
                if (mmix & 0x0010u)
                    sendR += inputR;
                if (mmix & 0x0002u)
                    sendL += extL;
                if (mmix & 0x0001u)
                    sendR += extR;
                int32_t fxL = 0;
                int32_t fxR = 0;
                processReverb(coreIndex, sendL, sendR, fxL, fxR);
                left += mul15(fxL, plainVolume(volumes + kRegEvolL));
                right += mul15(fxR, plainVolume(volumes + kRegEvolR));

                // Core 0's output feeds core 1's external input; core 1's output is the DAC.
                const int32_t masteredL = clamp16((clamp16(left) * core.master[0].level) >> 15);
                const int32_t masteredR = clamp16((clamp16(right) * core.master[1].level) >> 15);
                if (core.master[0].sweeping) // the master volume rarely sweeps: skip the call (tick() returns at once)
                    core.master[0].tick();
                if (core.master[1].sweeping) // the master volume rarely sweeps: skip the call (tick() returns at once)
                    core.master[1].tick();
                external[0] = masteredL;
                external[1] = masteredR;
                result[0] = masteredL;
                result[1] = masteredR;
            }

            out.push_back(static_cast<int16_t>(result[0]));
            out.push_back(static_cast<int16_t>(result[1]));
            m_admaFrame = (m_admaFrame + 1u) % kAdmaBlockFrames;
        }
    }
}
