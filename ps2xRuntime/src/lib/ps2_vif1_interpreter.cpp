// Based on Blackline Interactive implementation
#include "runtime/ps2_memory.h"
#include "ps2_log.h"
#include "gs/ps2_gif_path3.h"
#include "ps2_dma_chain.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

enum VIFCmd : uint8_t
{
    VIF_NOP = 0x00,
    VIF_STCYCL = 0x01,
    VIF_OFFSET = 0x02,
    VIF_BASE = 0x03,
    VIF_ITOP = 0x04,
    VIF_STMOD = 0x05,
    VIF_MSKPATH3 = 0x06,
    VIF_MARK = 0x07,
    VIF_FLUSHE = 0x10,
    VIF_FLUSH = 0x11,
    VIF_FLUSHA = 0x13,
    VIF_MSCAL = 0x14,
    VIF_MSCALF = 0x15,
    VIF_MSCNT = 0x17,
    VIF_STMASK = 0x20,
    VIF_STROW = 0x30,
    VIF_STCOL = 0x31,
    VIF_MPG = 0x4A,
    VIF_DIRECT = 0x50,
    VIF_DIRECTHL = 0x51,
};

namespace
{
    constexpr uint8_t kGifFmtImage = 2u;

    // One log line per (VIF unit, opcode) for VIFcodes the interpreter cannot honour; the stream
    // desyncs or VU work is lost after these, so the first occurrence is what matters.
    std::atomic<uint64_t> s_vifReportedOpcodes[2][2] = {};

    bool firstVifReport(int unit, uint8_t opcode)
    {
        const uint64_t bit = 1ull << (opcode & 63u);
        std::atomic<uint64_t> &word = s_vifReportedOpcodes[unit & 1][(opcode >> 6) & 1u];
        return (word.fetch_or(bit, std::memory_order_relaxed) & bit) == 0u;
    }

    void reportVifCode(int unit, uint8_t opcode, uint32_t cmd, const char *what)
    {
        if (!firstVifReport(unit, opcode))
            return;
        RUNTIME_ERROR("[VIF" << unit << "] " << what << " vifcode=0x" << std::hex << cmd << " opcode=0x"
                             << static_cast<uint32_t>(opcode) << std::dec << " (logged once per opcode)\n");
    }

    uint32_t pendingGifImageQwc(const uint8_t *data, uint32_t sizeBytes)
    {
        if (!data || sizeBytes < 16u)
            return 0u;

        uint32_t offset = 0u;
        while (offset + 16u <= sizeBytes)
        {
            uint64_t tagLo = 0u;
            std::memcpy(&tagLo, data + offset, sizeof(tagLo));
            offset += 16u;

            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;

            uint64_t payloadBytes = 0u;
            if (flg == 0u) // PACKED
            {
                payloadBytes = static_cast<uint64_t>(nloop) * nreg * 16ull;
            }
            else if (flg == 1u) // REGLIST, padded to a quadword
            {
                payloadBytes = static_cast<uint64_t>(nloop) * nreg * 8ull;
                payloadBytes = (payloadBytes + 15ull) & ~15ull;
            }
            else if (flg == kGifFmtImage || flg == 3u) // FLG=3 ("disabled" in the GS manual) behaves exactly like IMAGE: NLOOP qwords of image data.
            {
                payloadBytes = static_cast<uint64_t>(nloop) * 16ull;
                const uint64_t availableBytes = sizeBytes - offset;
                if (payloadBytes > availableBytes)
                {
                    return static_cast<uint32_t>((payloadBytes - availableBytes) / 16ull);
                }
            }
            else
            {
                return 0u;
            }

            if (payloadBytes > static_cast<uint64_t>(sizeBytes - offset))
                return 0u;
            offset += static_cast<uint32_t>(payloadBytes);
        }

        return 0u;
    }

    inline __m128i loadBytes(const uint8_t *p, uint32_t bytes) // 1..16 bytes, never reads past them
    {
        if (bytes == 16u)
            return _mm_loadu_si128(reinterpret_cast<const __m128i *>(p));
        if (bytes >= 8u)
        {
            const __m128i low = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p));
            if (bytes == 8u)
                return low;
            uint32_t high;
            std::memcpy(&high, p + 8u, 4); // 12: V3-32
            return _mm_insert_epi32(low, static_cast<int>(high), 2);
        }
        uint32_t w = 0u;
        if (bytes >= 4u)
        {
            std::memcpy(&w, p, 4);
            const __m128i low = _mm_cvtsi32_si128(static_cast<int>(w));
            if (bytes == 4u)
                return low;
            uint16_t high;
            std::memcpy(&high, p + 4u, 2); // 6: V3-16
            return _mm_insert_epi16(low, high, 2);
        }
        if (bytes == 1u)
            w = p[0];
        else
        {
            uint16_t low;
            std::memcpy(&low, p, 2);
            w = low;
            if (bytes == 3u) // V3-8
                w |= static_cast<uint32_t>(p[2]) << 16u;
        }
        return _mm_cvtsi32_si128(static_cast<int>(w));
    }

    // VL: 0 = 32-bit, 1 = 16-bit, 2 = 8-bit components. The lanes a V2 / V3 vector does not have keep their value.
    template <uint32_t VN, uint32_t VL, bool ZeroExtend>
    void unpackPlainLoop(uint8_t *vu, uint32_t address, uint32_t cl, uint32_t wl, uint32_t count, const uint8_t *src)
    {
        constexpr uint32_t kBytes = (VN + 1u) * (4u >> VL);
        uint32_t inBlock = 0u;
        for (uint32_t i = 0; i < count; ++i, src += kBytes)
        {
            __m128i v = loadBytes(src, kBytes);
            if constexpr (VL == 1u)
                v = ZeroExtend ? _mm_cvtepu16_epi32(v) : _mm_cvtepi16_epi32(v);
            else if constexpr (VL == 2u)
                v = ZeroExtend ? _mm_cvtepu8_epi32(v) : _mm_cvtepi8_epi32(v);
            __m128i *dst = reinterpret_cast<__m128i *>(vu + ((address + inBlock) & 0x3FFu) * 16u);
            if constexpr (VN == 0u)
                v = _mm_shuffle_epi32(v, 0);
            else if constexpr (VN == 1u)
                v = _mm_blend_epi16(_mm_loadu_si128(dst), v, 0x0F);
            else if constexpr (VN == 2u)
                v = _mm_blend_epi16(_mm_loadu_si128(dst), v, 0x3F);
            _mm_storeu_si128(dst, v);
            if (++inBlock == wl)
            {
                inBlock = 0u;
                address += cl;
            }
        }
    }

    // UNPACK without mask, row addition or filling writes (CL >= WL): every write takes one source vector.
    void unpackPlain(uint8_t *vu, uint32_t address, uint32_t cl, uint32_t wl, uint32_t count, const uint8_t *src,
                     uint32_t vn, uint32_t vl, bool zeroExtend)
    {
        using Loop = void (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, const uint8_t *);
        static constexpr Loop kLoops[2][3][4] = {
            {{unpackPlainLoop<0, 0, false>, unpackPlainLoop<1, 0, false>, unpackPlainLoop<2, 0, false>, unpackPlainLoop<3, 0, false>},
             {unpackPlainLoop<0, 1, false>, unpackPlainLoop<1, 1, false>, unpackPlainLoop<2, 1, false>, unpackPlainLoop<3, 1, false>},
             {unpackPlainLoop<0, 2, false>, unpackPlainLoop<1, 2, false>, unpackPlainLoop<2, 2, false>, unpackPlainLoop<3, 2, false>}},
            {{unpackPlainLoop<0, 0, true>, unpackPlainLoop<1, 0, true>, unpackPlainLoop<2, 0, true>, unpackPlainLoop<3, 0, true>},
             {unpackPlainLoop<0, 1, true>, unpackPlainLoop<1, 1, true>, unpackPlainLoop<2, 1, true>, unpackPlainLoop<3, 1, true>},
             {unpackPlainLoop<0, 2, true>, unpackPlainLoop<1, 2, true>, unpackPlainLoop<2, 2, true>, unpackPlainLoop<3, 2, true>}}};
        kLoops[zeroExtend ? 1 : 0][vl][vn](vu, address, cl, wl, count, src);
    }

    // PS2X_VIF1_DIRECT=0: every VIFcode and UNPACK by the general way below.
    bool vif1Direct()
    {
        static const bool on = [] { const char *v = std::getenv("PS2X_VIF1_DIRECT"); return !(v && v[0] == '0'); }();
        return on;
    }

    // The same for writes that lie `stride` bytes apart and do not wrap (CL = WL, or WL = 1): nearly all of the game's data.
    template <uint32_t VN, uint32_t VL, bool ZeroExtend>
    void unpackStrideLoop(uint8_t *dst, size_t stride, uint32_t count, const uint8_t *src)
    {
        constexpr uint32_t kBytes = (VN + 1u) * (4u >> VL);
        do
        {
            __m128i v = loadBytes(src, kBytes);
            if constexpr (VL == 1u)
                v = ZeroExtend ? _mm_cvtepu16_epi32(v) : _mm_cvtepi16_epi32(v);
            else if constexpr (VL == 2u)
                v = ZeroExtend ? _mm_cvtepu8_epi32(v) : _mm_cvtepi8_epi32(v);
            __m128i *const to = reinterpret_cast<__m128i *>(dst);
            if constexpr (VN == 0u)
                _mm_store_si128(to, _mm_shuffle_epi32(v, 0));
            else if constexpr (VN == 1u)
                _mm_storel_epi64(to, v); // Z and W keep their value
            else if constexpr (VN == 2u)
                _mm_store_si128(to, _mm_blend_epi16(_mm_load_si128(to), v, 0x3F));
            else
                _mm_store_si128(to, v);
            src += kBytes;
            dst += stride;
        } while (--count != 0u);
    }

    struct UnpackFormat
    {
        void (*loop[2])(uint8_t *, size_t, uint32_t, const uint8_t *); // sign, zero extended
        uint32_t bytes;                                                // of a source vector; 0: not one of these
    };
    template <uint32_t VN, uint32_t VL>
    constexpr UnpackFormat kUnpackFormat = {{unpackStrideLoop<VN, VL, false>, unpackStrideLoop<VN, VL, true>}, (VN + 1u) * (4u >> VL)};
    // By the VIFcode's low four bits (VN, VL).
    constexpr UnpackFormat kUnpackFormats[16] = {
        kUnpackFormat<0, 0>, kUnpackFormat<0, 1>, kUnpackFormat<0, 2>, {}, kUnpackFormat<1, 0>, kUnpackFormat<1, 1>, kUnpackFormat<1, 2>, {},
        kUnpackFormat<2, 0>, kUnpackFormat<2, 1>, kUnpackFormat<2, 2>, {}, kUnpackFormat<3, 0>, kUnpackFormat<3, 1>, kUnpackFormat<3, 2>, {}};

    // Runs the VIFcodes that only set a register or move data, from `pos` on, up to the first one that does more, is not
    // there completely or needs the general UNPACK. Returns its position. Most words are the NOPs of the DMA tags, and a
    // frame has some 25,000 STCYCL and UNPACK: they stay in here with everything in registers.
    uint32_t runSimpleCodes(const uint8_t *data, uint32_t pos, const uint32_t end, VIFRegisters &regs, uint8_t *vu)
    {
        const uint32_t first = pos;
        const bool plainMode = (regs.mode & 3u) - 1u > 1u; // no row addition
        uint32_t cycle = regs.cycle & 0xFFFFu, tops = regs.tops & 0x3FFu;
        uint32_t last = 0u, bits = 0u;
        while (pos + 4u <= end)
        {
            uint32_t cmd;
            std::memcpy(&cmd, data + pos, 4);
            const uint32_t opcode = (cmd >> 24) & 0x7Fu;
            uint32_t bytes = 0u;
            if (opcode == VIF_NOP)
            {
            }
            else if (opcode == VIF_STCYCL)
                cycle = cmd & 0xFFFFu;
            else if (opcode >= 0x60u)
            {
                const UnpackFormat &format = kUnpackFormats[opcode & 0xFu];
                const uint32_t count = (((cmd >> 16) - 1u) & 0xFFu) + 1u; // NUM = 0: 256
                const uint32_t cl = cycle & 0xFFu, wl = cycle >> 8;
                const uint32_t step = cl == wl ? 1u : cl;
                const uint32_t address = ((cmd & 0x8000u) != 0u ? cmd + tops : cmd) & 0x3FFu;
                bytes = (count * format.bytes + 3u) & ~3u;
                if ((opcode & 0x10u) != 0u || format.bytes == 0u || !plainMode || (cl != wl && wl != 1u) || step == 0u ||
                    address + (count - 1u) * step >= 0x400u || bytes > end - pos - 4u)
                    break;
                format.loop[(cmd >> 14) & 1u](vu + address * 16u, step * 16u, count, data + pos + 4u);
            }
            else if (opcode == VIF_ITOP)
                regs.itops = cmd & 0x3FFu;
            else if (opcode == VIF_BASE)
                regs.base = cmd & 0x3FFu;
            else if (opcode == VIF_OFFSET)
            {
                regs.ofst = cmd & 0x3FFu;
                regs.tops = tops = regs.base & 0x3FFu;
                regs.stat &= ~(1u << 7); // DBF
            }
            else if (opcode != VIF_FLUSHE && opcode != VIF_FLUSH)
                break;
            last = cmd;
            bits |= cmd;
            pos += 4u + bytes;
        }
        if (pos != first)
        {
            if (cycle != (regs.cycle & 0xFFFFu))
                regs.cycle = cycle;
            regs.code = last;
            regs.num = (last >> 16) & 0xFFu;
            if ((bits & 0x80000000u) != 0u)
                regs.stat |= (1u << 11); // INT
        }
        return pos;
    }
}

void PS2Memory::processVIF0Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF0Data(m_rdram + srcPhys, sizeBytes);
}

void PS2Memory::processVIF0Data(const uint8_t *data, uint32_t sizeBytes)
{
    if (sizeBytes == 0u)
        return;

    uint32_t pos = 0;
    while (pos + 4 <= sizeBytes)
    {
        uint32_t cmd = 0u;
        std::memcpy(&cmd, data + pos, sizeof(cmd));
        pos += 4u;

        const uint8_t opcode = static_cast<uint8_t>((cmd >> 24) & 0x7Fu);
        const uint16_t imm = static_cast<uint16_t>(cmd & 0xFFFFu);
        const uint8_t num = static_cast<uint8_t>((cmd >> 16) & 0xFFu);
        const bool irq = (cmd & 0x80000000u) != 0u;

        vif0_regs.code = cmd;
        vif0_regs.num = num;
        if (irq)
            vif0_regs.stat |= (1u << 11);

        if (opcode == VIF_NOP)
        {
            continue;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif0_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            vif0_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif0_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif0_regs.mark = imm;
            vif0_regs.stat |= (1u << 6);
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            if (pos + 4u > sizeBytes)
                break;
            std::memcpy(&vif0_regs.mask, data + pos, sizeof(vif0_regs.mask));
            pos += 4u;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.row, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            if (pos + 16u > sizeBytes)
                break;
            std::memcpy(vif0_regs.col, data + pos, 16u);
            pos += 16u;
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            const uint32_t destAddr = static_cast<uint32_t>(imm & 0x1FFu) * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            uint32_t copyBytes = 0u;
            if (m_vu0Code && destAddr < PS2_VU0_CODE_SIZE && mpgBytes > 0u)
            {
                copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU0_CODE_SIZE)
                    copyBytes = PS2_VU0_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu0Code + destAddr, data + pos, copyBytes);
                    markVU0CodeModified();
                }
            }

            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if ((opcode & 0x60u) == 0x60u)
        {
            const uint8_t vn = static_cast<uint8_t>((opcode >> 2) & 0x3u);
            const uint8_t vl = static_cast<uint8_t>(opcode & 0x3u);
            const int components = static_cast<int>(vn) + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3u) ? 4 : 16;
                break;
            default:
                break;
            }
            const int bitsPerVector = (vl == 3u && vn == 3u) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = static_cast<uint32_t>((bitsPerVector + 7) / 8);
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            uint32_t cl = vif0_regs.cycle & 0xFFu;
            uint32_t wl = (vif0_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;
            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }
            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3u) & ~3u;

            if (vl != 0u)
                reportVifCode(0, static_cast<uint8_t>(opcode & 0x6Fu), cmd, "UNPACK format not supported on VIF0, data skipped:");
            else if ((opcode & 0x10u) != 0u || (vif0_regs.mode & 3u) != 0u)
                reportVifCode(0, static_cast<uint8_t>(opcode | 0x10u), cmd, "UNPACK mask/STMOD ignored on VIF0:");

            if (m_vu0Data && pos + totalBytes <= sizeBytes && vl == 0u)
            {
                uint32_t vuAddr = static_cast<uint32_t>(imm & 0x3FFu);
                if ((imm & 0x8000u) != 0u)
                    vuAddr = (vuAddr + (vif0_regs.tops & 0x3FFu)) & 0x3FFu;
                const uint8_t *srcBase = data + pos;
                uint32_t srcIndex = 0u;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);
                    uint32_t destVec = (cl >= wl) ? ((vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu)
                                                  : ((vuAddr + writeIndex) & 0x3FFu);
                    const uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU0_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }
                    if (!sourceAvailable || srcIndex >= sourceVectorCount)
                        continue;
                    const uint8_t *srcVec = srcBase + srcIndex * bytesPerVector;
                    ++srcIndex;
                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu0Data + destOff, sizeof(lanes));
                    const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                    for (uint32_t c = 0; c < limit; ++c)
                    {
                        uint32_t scalar = 0u;
                        std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                        lanes[c] = scalar;
                    }
                    _mm_storeu_si128(reinterpret_cast<__m128i *>(m_vu0Data + destOff), _mm_loadu_si128(reinterpret_cast<const __m128i *>(lanes)));
                }
            }
            pos += totalBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF || opcode == VIF_MSCNT)
        {
            // VU0 micro mode started from VIF0 has no hook into the VU0 interpreter (that needs a
            // PS2Memory callback, i.e. a header change). Keep parsing so later MPG/UNPACK data still lands.
            reportVifCode(0, opcode, cmd, "VU0 microprogram start via VIF0 is not executed:");
            vif0_regs.itop = vif0_regs.itops;
            continue;
        }
        else
        {
            // OFFSET/BASE/MSKPATH3/DIRECT/DIRECTHL are VIF1-only; anything else is undefined. Either way the
            // payload length is unknown, so parsing stops here.
            reportVifCode(0, opcode, cmd, "unsupported VIFcode, rest of the VIF0 packet dropped:");
            break;
        }
    }
}

void PS2Memory::processVIF1Data(uint32_t srcPhys, uint32_t sizeBytes)
{
    if (sizeBytes == 0u || srcPhys >= PS2_RAM_SIZE)
        return;

    const uint64_t requestedEnd = static_cast<uint64_t>(srcPhys) + static_cast<uint64_t>(sizeBytes);
    if (requestedEnd > static_cast<uint64_t>(PS2_RAM_SIZE))
        sizeBytes = PS2_RAM_SIZE - srcPhys;

    processVIF1Data(m_rdram + srcPhys, sizeBytes);
}

namespace
{
    // PS2X_VIF1_RECORD=<dir>: what goes into VIF1, for ps2x_vif1_async_check. Every PS2X_VIF1_RECORD_EVERY seconds
    // (default 10) a new vif1_NN.bin of about PS2X_VIF1_RECORD_MB (default 12): "VIF1REC1", CYCLE, TOP(S)/BASE/OFST/DBF,
    // the VU1 data and code memory, then per transfer [u32 bytes][u32 ms since the start][data]. Game data: keep it private.
    void recordVif1(const uint8_t *data, uint32_t sizeBytes, const uint8_t *vuData, const uint8_t *vuCode, const VIFRegisters &regs)
    {
        static const char *const dir = std::getenv("PS2X_VIF1_RECORD");
        if (!dir || !*dir || !vuData || !vuCode)
            return;
        using Clock = std::chrono::steady_clock;
        static const auto number = [](const char *name, uint32_t fallback)
        {
            const char *v = std::getenv(name);
            return v && *v ? static_cast<uint32_t>(std::strtoul(v, nullptr, 0)) : fallback;
        };
        static const uint32_t every = number("PS2X_VIF1_RECORD_EVERY", 10u);
        static const uint64_t limit = static_cast<uint64_t>(number("PS2X_VIF1_RECORD_MB", 12u)) << 20u;
        static std::mutex mutex;
        static const Clock::time_point start = Clock::now();
        static Clock::time_point next = start + std::chrono::seconds(every);
        static std::FILE *file = nullptr;
        static uint64_t written = 0u;
        static int index = 0;
        std::lock_guard<std::mutex> lock(mutex);
        const Clock::time_point now = Clock::now();
        if (!file)
        {
            if (now < next || index >= 100)
                return;
            next = now + std::chrono::seconds(every);
            char name[32];
            std::snprintf(name, sizeof(name), "/vif1_%02d.bin", index++);
            file = std::fopen((std::string(dir) + name).c_str(), "wb");
            if (!file)
                return;
            const uint32_t head[6] = {regs.cycle, regs.top, regs.tops, regs.base, regs.ofst, regs.stat};
            std::fwrite("VIF1REC1", 1u, 8u, file);
            std::fwrite(head, 1u, sizeof(head), file);
            std::fwrite(vuData, 1u, PS2_VU1_DATA_SIZE, file);
            std::fwrite(vuCode, 1u, PS2_VU1_CODE_SIZE, file);
            written = 0u;
        }
        const uint32_t head[2] = {sizeBytes, static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count())};
        std::fwrite(head, 1u, sizeof(head), file);
        std::fwrite(data, 1u, sizeBytes, file);
        written += sizeBytes;
        if (written >= limit)
        {
            std::fclose(file);
            file = nullptr;
        }
    }
}

void PS2Memory::processVIF1Data(const uint8_t *data, uint32_t sizeBytes)
{
    // A chain that is still being gathered: `need` waits until as many bytes are there, or all there will be.
    ps2dma::ChainFeed *const feed = std::exchange(ps2dma::t_vif1Feed, nullptr);
    auto need = [&](uint64_t bytes)
    {
        if (bytes > sizeBytes && feed != nullptr)
            sizeBytes = static_cast<uint32_t>(feed->waitFor(static_cast<size_t>(bytes), data));
    };
    need(1u);
    if (sizeBytes == 0u)
        return;

    static const bool s_record = std::getenv("PS2X_VIF1_RECORD") != nullptr;
    if (s_record)
        need(UINT32_MAX);
    if (s_record)
        recordVif1(data, sizeBytes, m_vu1Data, m_vu1Code, vif1_regs);

    uint32_t pos = 0;
    const bool direct = vif1Direct() && m_vu1Data != nullptr && (reinterpret_cast<uintptr_t>(m_vu1Data) & 15u) == 0u;

    for (;;)
    {
        need(static_cast<uint64_t>(pos) + 4u);
        if (pos + 4 > sizeBytes)
            break;
        if (m_vif1PendingPath2ImageQwc != 0u)
        {
            need(pos + static_cast<uint64_t>(m_vif1PendingPath2ImageQwc) * 16u);
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            if (availableQw == 0u)
            {
                break;
            }

            const uint32_t chunkQw = std::min<uint32_t>(m_vif1PendingPath2ImageQwc, availableQw);
            std::vector<uint8_t> imagePacket(16u + static_cast<size_t>(chunkQw) * 16u, 0u);
            const uint64_t imageTag =
                static_cast<uint64_t>(chunkQw & 0x7FFFu) |
                ((m_vif1PendingPath2ImageQwc == chunkQw) ? (1ull << 15) : 0ull) |
                (static_cast<uint64_t>(kGifFmtImage) << 58);
            std::memcpy(imagePacket.data(), &imageTag, sizeof(imageTag));
            std::memcpy(imagePacket.data() + 16u, data + pos, static_cast<size_t>(chunkQw) * 16u);
            submitGifPacket(GifPathId::Path2, imagePacket.data(), static_cast<uint32_t>(imagePacket.size()), true, m_vif1PendingPath2DirectHl);

            pos += chunkQw * 16u;
            m_vif1PendingPath2ImageQwc -= chunkQw;
            if (m_vif1PendingPath2ImageQwc == 0u)
            {
                m_vif1PendingPath2DirectHl = false;
            }
            continue;
        }

        if (direct)
        {
            pos = runSimpleCodes(data, pos, sizeBytes, vif1_regs, m_vu1Data);
            if (pos + 4u > sizeBytes)
                continue; // more of the chain may come
        }

        uint32_t cmd;
        memcpy(&cmd, data + pos, 4);
        pos += 4;

        uint8_t opcode = (cmd >> 24) & 0x7F;
        uint16_t imm = cmd & 0xFFFF;
        uint8_t num = (cmd >> 16) & 0xFF;
        const bool irq = (cmd & 0x80000000u) != 0u;

        // Track most-recent command for VIFn_CODE emulation.
        vif1_regs.code = cmd;
        vif1_regs.num = num;
        if (irq)
            vif1_regs.stat |= (1u << 11); // INT

        if (opcode == VIF_NOP)
        {
            continue;
        }
        else if (opcode == VIF_STCYCL)
        {
            vif1_regs.cycle = imm;
            continue;
        }
        else if (opcode == VIF_OFFSET)
        {
            // VIF double-buffer setup. OFFSET clears DBF and resets TOPS to BASE.
            // Do not rewrite BASE from the previous TOPS value.
            vif1_regs.ofst = imm & 0x3FFu;
            vif1_regs.tops = vif1_regs.base & 0x3FFu;
            vif1_regs.stat &= ~(1u << 7); // clear DBF
            continue;
        }
        else if (opcode == VIF_BASE)
        {
            // BASE only updates the base register. TOPS changes on OFFSET/MSCAL.
            vif1_regs.base = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_ITOP)
        {
            // ITOP VIFcode writes pending ITOPS; VU XITOP observes it after MSCAL/MSCNT.
            vif1_regs.itops = imm & 0x3FFu;
            continue;
        }
        else if (opcode == VIF_STMOD)
        {
            vif1_regs.mode = imm & 3u;
            continue;
        }
        else if (opcode == VIF_MSKPATH3)
        {
            // VIF command docs: MSKPATH3 uses IMMEDIATE bit 15.
            const bool wasMasked = m_path3Masked;
            m_path3Masked = (imm & 0x8000u) != 0u;
            if (wasMasked && !m_path3Masked)
            {
                if (ps2gif::legacyArbiter())
                {
                    flushMaskedPath3Packets();
                }
                else if (!m_path3MaskedFifo.empty())
                {
                    // PATH3 was waiting with data: it takes the GIF at once and the next VIF1 commands run
                    // while that packet transfers, so one packet goes now. A later MSKPATH3 1 stops PATH3 at
                    // the end of it; PATH1/PATH2 packets, FLUSHA or the end of the transfer let more through.
                    ps2gif::grantPackets(m_path3MaskedFifo, m_gifArbiter, m_gifPacketCallback, 1u, ps2gif::kGrantUnmask);
                    if (m_gifArbiter)
                        m_gifArbiter->drain();
                }
            }
            continue;
        }
        else if (opcode == VIF_MARK)
        {
            vif1_regs.mark = imm;
            vif1_regs.stat |= (1u << 6); // MRK
            continue;
        }
        else if (opcode == VIF_FLUSHE || opcode == VIF_FLUSH || opcode == VIF_FLUSHA)
        {
            // FLUSHA also waits until PATH3 has nothing left to send; a masked PATH3 only finishes the
            // packet it already started (already queued ahead of anything later).
            if (opcode == VIF_FLUSHA && !m_path3Masked && !m_path3MaskedFifo.empty() && !ps2gif::legacyArbiter())
            {
                ps2gif::grantPackets(m_path3MaskedFifo, m_gifArbiter, m_gifPacketCallback, UINT32_MAX, ps2gif::kGrantFlusha);
                if (m_gifArbiter)
                    m_gifArbiter->drain();
            }
            continue;
        }
        else if (opcode == VIF_MSCAL || opcode == VIF_MSCALF)
        {
            uint32_t startPC = (uint32_t)imm * 8u;

            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscalCallback)
                m_vu1MscalCallback(startPC, runTop, runItop);
            continue;
        }
        else if (opcode == VIF_MSCNT)
        {
            const uint32_t runTop = vif1_regs.tops & 0x3FFu;
            const uint32_t runItop = vif1_regs.itops & 0x3FFu;
            vif1_regs.top = runTop;
            vif1_regs.itop = runItop;

            const bool dbf = (vif1_regs.stat & (1u << 7)) != 0u;
            if (dbf)
                vif1_regs.tops = vif1_regs.base & 0x3FFu;
            else
                vif1_regs.tops = (vif1_regs.base + vif1_regs.ofst) & 0x3FFu;
            vif1_regs.stat ^= (1u << 7); // toggle DBF

            if (m_vu1MscntCallback)
                m_vu1MscntCallback(runTop, runItop);
            continue;
        }
        else if (opcode == VIF_STMASK)
        {
            need(static_cast<uint64_t>(pos) + 4u);
            if (pos + 4 > sizeBytes)
                break;
            uint32_t maskValue = 0;
            std::memcpy(&maskValue, data + pos, sizeof(maskValue));
            vif1_regs.mask = maskValue;
            pos += 4;
            continue;
        }
        else if (opcode == VIF_STROW)
        {
            need(static_cast<uint64_t>(pos) + 16u);
            if (pos + 16 > sizeBytes)
                break;
            std::memcpy(vif1_regs.row, data + pos, 16);
            pos += 16;
            continue;
        }
        else if (opcode == VIF_STCOL)
        {
            need(static_cast<uint64_t>(pos) + 16u);
            if (pos + 16 > sizeBytes)
                break;
            std::memcpy(vif1_regs.col, data + pos, 16);
            pos += 16;
            continue;
        }
        else if (opcode == VIF_MPG)
        {
            uint32_t destAddr = (uint32_t)imm * 8u;
            const uint32_t instructionCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);
            const uint32_t mpgBytes = instructionCount * 8u;
            need(static_cast<uint64_t>(pos) + mpgBytes);
            if (m_vu1Code && destAddr < PS2_VU1_CODE_SIZE && mpgBytes > 0)
            {
                uint32_t copyBytes = mpgBytes;
                if (destAddr + copyBytes > PS2_VU1_CODE_SIZE)
                    copyBytes = PS2_VU1_CODE_SIZE - destAddr;
                if (pos + copyBytes <= sizeBytes)
                {
                    std::memcpy(m_vu1Code + destAddr, data + pos, copyBytes);
                    markVU1CodeModified();
                }
            }
            pos += mpgBytes;
            if (pos > sizeBytes)
                break;
            continue;
        }
        else if (opcode == VIF_DIRECT || opcode == VIF_DIRECTHL)
        {
            uint32_t qwCount = imm;
            if (qwCount == 0)
                qwCount = 65536;
            need(pos + static_cast<uint64_t>(qwCount) * 16u);
            const uint32_t availableQw = (sizeBytes - pos) / 16u;
            const bool truncated = qwCount > availableQw;
            if (qwCount > availableQw)
                qwCount = availableQw;

            if (qwCount > 0)
            {
                const bool directHl = (opcode == VIF_DIRECTHL);
                submitGifPacket(GifPathId::Path2, data + pos, qwCount * 16, true, directHl);

                const uint32_t pendingImageQw = pendingGifImageQwc(data + pos, qwCount * 16u);
                if (pendingImageQw != 0u)
                {
                    m_vif1PendingPath2ImageQwc = pendingImageQw;
                    m_vif1PendingPath2DirectHl = directHl;
                }
            }

            pos += qwCount * 16;
            if (truncated)
            {
                pos = sizeBytes;
                break;
            }
            continue;
        }
        else if ((opcode & 0x60) == 0x60)
        {
            uint8_t vn = (opcode >> 2) & 0x3;
            uint8_t vl = opcode & 0x3;
            const bool maskEnable = (opcode & 0x10u) != 0u;
            int components = vn + 1;
            int bitsPerComponent = 32;
            switch (vl)
            {
            case 0:
                bitsPerComponent = 32;
                break;
            case 1:
                bitsPerComponent = 16;
                break;
            case 2:
                bitsPerComponent = 8;
                break;
            case 3:
                bitsPerComponent = (vn == 3) ? 4 : 16;
                break;
            default:
                break;
            }
            int bitsPerVector = (vl == 3 && vn == 3) ? 16 : (components * bitsPerComponent);
            uint32_t bytesPerVector = (bitsPerVector + 7) / 8;
            // UNPACK semantics: NUM is 8-bit and NUM==0 means 256 vectors (writes).
            const uint32_t writeVectorCount = (num == 0u) ? 256u : static_cast<uint32_t>(num);

            // STCYCL controls write cycles for UNPACK.
            uint32_t cl = vif1_regs.cycle & 0xFFu;
            uint32_t wl = (vif1_regs.cycle >> 8) & 0xFFu;
            if (cl == 0u)
                cl = 1u;
            if (wl == 0u)
                wl = 1u;

            uint32_t sourceVectorCount = writeVectorCount;
            if (cl < wl)
            {
                const uint32_t fullBlocks = writeVectorCount / wl;
                uint32_t remainder = writeVectorCount % wl;
                if (remainder > cl)
                    remainder = cl;
                sourceVectorCount = fullBlocks * cl + remainder;
            }

            uint32_t totalBytes = sourceVectorCount * bytesPerVector;
            totalBytes = (totalBytes + 3) & ~3u;
            need(static_cast<uint64_t>(pos) + totalBytes);

            uint32_t vuAddr = (uint32_t)imm & 0x3FFu;
            if ((imm & 0x8000u) != 0u)
                vuAddr = (vuAddr + (vif1_regs.tops & 0x3FFu)) & 0x3FFu;

            const bool zeroExtend = (imm & 0x4000u) != 0u;

            const uint32_t addMode = vif1_regs.mode & 3u;
            if (m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes && !maskEnable &&
                addMode != 1u && addMode != 2u && cl >= wl && vl < 3u)
            {
                // Fast path (the common case: no mask, no row add, no skipping write): the same result as the
                // general loop below, without its per-lane mask/mode work. Every write consumes one source vector.
                unpackPlain(m_vu1Data, vuAddr, cl, wl, writeVectorCount, data + pos, vn, vl, zeroExtend);
            }
            else if (m_vu1Data && totalBytes > 0 && pos + totalBytes <= sizeBytes)
            {
                const uint8_t *srcBase = data + pos;
                uint32_t srcIndex = 0u;
                for (uint32_t writeIndex = 0; writeIndex < writeVectorCount; ++writeIndex)
                {
                    const uint32_t cyclePos = writeIndex % wl;
                    const bool sourceAvailable = (cl >= wl) || (cyclePos < cl);

                    uint32_t destVec = 0;
                    if (cl >= wl)
                    {
                        destVec = (vuAddr + (writeIndex / wl) * cl + cyclePos) & 0x3FFu;
                    }
                    else
                    {
                        destVec = (vuAddr + writeIndex) & 0x3FFu;
                    }

                    uint32_t destOff = destVec * 16u;
                    if (destOff + 16u > PS2_VU1_DATA_SIZE)
                    {
                        if (sourceAvailable && srcIndex < sourceVectorCount)
                            ++srcIndex;
                        continue;
                    }

                    uint32_t lanes[4] = {0u, 0u, 0u, 0u};
                    std::memcpy(lanes, m_vu1Data + destOff, sizeof(lanes));
                    uint32_t decompressed[4] = {lanes[0], lanes[1], lanes[2], lanes[3]};
                    bool decoded = false;

                    const uint8_t *srcVec = nullptr;
                    if (sourceAvailable && srcIndex < sourceVectorCount)
                    {
                        srcVec = srcBase + srcIndex * bytesPerVector;
                        ++srcIndex;
                        decoded = true;
                    }

                    auto extend16 = [&](uint16_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(raw)));
                    };

                    auto extend8 = [&](uint8_t raw) -> uint32_t
                    {
                        if (zeroExtend)
                            return static_cast<uint32_t>(raw);
                        return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(raw)));
                    };

                    bool handledFormat = true;
                    if (!decoded)
                    {
                        handledFormat = false;
                    }
                    else if (vl == 0u)
                    {
                        if (components == 1)
                        {
                            uint32_t scalar = 0;
                            std::memcpy(&scalar, srcVec, sizeof(scalar));
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint32_t scalar = 0;
                                std::memcpy(&scalar, srcVec + c * 4u, sizeof(scalar));
                                decompressed[c] = scalar;
                            }
                        }
                    }
                    else if (vl == 1u)
                    {
                        if (components == 1)
                        {
                            uint16_t raw = 0;
                            std::memcpy(&raw, srcVec, sizeof(raw));
                            const uint32_t scalar = extend16(raw);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                uint16_t raw = 0;
                                std::memcpy(&raw, srcVec + c * 2u, sizeof(raw));
                                decompressed[c] = extend16(raw);
                            }
                        }
                    }
                    else if (vl == 2u)
                    {
                        if (components == 1)
                        {
                            const uint32_t scalar = extend8(srcVec[0]);
                            decompressed[0] = scalar;
                            decompressed[1] = scalar;
                            decompressed[2] = scalar;
                            decompressed[3] = scalar;
                        }
                        else
                        {
                            const uint32_t limit = (components > 4) ? 4u : static_cast<uint32_t>(components);
                            for (uint32_t c = 0; c < limit; ++c)
                            {
                                decompressed[c] = extend8(srcVec[c]);
                            }
                        }
                    }
                    else if (vl == 3u && vn == 3u)
                    {
                        // V4-5: RGBA 5:5:5:1 expanded to 8-bit lanes (R/G/B << 3, A << 7), as the VIF does.
                        uint16_t packed = 0;
                        std::memcpy(&packed, srcVec, sizeof(packed));
                        decompressed[0] = (packed & 0x1Fu) << 3;
                        decompressed[1] = ((packed >> 5) & 0x1Fu) << 3;
                        decompressed[2] = ((packed >> 10) & 0x1Fu) << 3;
                        decompressed[3] = ((packed >> 15) & 0x01u) << 7;
                    }
                    else
                    {
                        handledFormat = false;
                    }

                    // Unknown compressed format fallback: preserve legacy raw-copy behavior.
                    if (!handledFormat && decoded && !maskEnable && (vif1_regs.mode == 0u || vif1_regs.mode == 3u))
                    {
                        uint32_t copyBytes = (bytesPerVector < 16u) ? bytesPerVector : 16u;
                        std::memcpy(m_vu1Data + destOff, srcVec, copyBytes);
                        continue;
                    }

                    const bool canAdd = (vl != 3u || vn != 3u);
                    const uint32_t mode = vif1_regs.mode & 3u;
                    const uint32_t colIdx = (cyclePos > 3u) ? 3u : cyclePos;
                    const uint32_t maskCycle = (cyclePos > 3u) ? 3u : cyclePos;

                    for (uint32_t field = 0u; field < 4u; ++field)
                    {
                        uint32_t maskSpec = 0u;
                        if (maskEnable)
                        {
                            const uint32_t shift = ((maskCycle * 4u) + field) * 2u;
                            maskSpec = (vif1_regs.mask >> shift) & 0x3u;
                        }

                        // In fill-write cycles with suspended source reads, treat raw-data selections as row-fill.
                        if (!decoded && maskSpec == 0u)
                            maskSpec = 1u;

                        uint32_t writeVal = lanes[field];
                        if (maskSpec == 0u)
                        {
                            if (handledFormat)
                            {
                                writeVal = decompressed[field];
                                if (canAdd && (mode == 1u || mode == 2u))
                                {
                                    writeVal = writeVal + vif1_regs.row[field];
                                    if (mode == 2u)
                                        vif1_regs.row[field] = writeVal;
                                }
                            }
                        }
                        else if (maskSpec == 1u)
                        {
                            writeVal = vif1_regs.row[field];
                        }
                        else if (maskSpec == 2u)
                        {
                            writeVal = vif1_regs.col[colIdx];
                        }
                        else
                        {
                            continue; // write-protect
                        }

                        lanes[field] = writeVal;
                    }

                    std::memcpy(m_vu1Data + destOff, lanes, sizeof(lanes));
                }
            }
            else if (totalBytes > 0 && pos + totalBytes > sizeBytes)
            {
                reportVifCode(1, static_cast<uint8_t>(opcode & 0x6Fu), cmd, "UNPACK runs past the end of the DMA data, dropped:");
            }
            pos += totalBytes;

            if (pos > sizeBytes)
                break;
            continue;
        }
        else
        {
            // Undefined VIFcode: hardware raises ER1 and stalls (unless ERR.ME1); we skip one word.
            reportVifCode(1, opcode, cmd, "undefined VIFcode skipped:");
            continue;
        }
    }

    // The VIF1 transfer is done and time passes: an unmasked PATH3 sends everything it still holds.
    // (Not while a DIRECT IMAGE still waits for the rest of its data: PATH2 keeps the GIF until its EOP.)
    if (!ps2gif::legacyArbiter() && m_vif1PendingPath2ImageQwc == 0u)
        flushMaskedPath3Packets();
}
