#ifndef PS2_VU1_FAST_IMPL_H
#define PS2_VU1_FAST_IMPL_H

// Internal to the runtime: the fast/trace engine implementation (FastVu::Impl and its decoder and
// float helpers). Included by ps2_vu1_fast.cpp, ps2_vu1_aot.cpp and the generated VU1 AOT sources
// (see ps2_vu1_aot.h). Never reachable from ps2_runtime.h.

#include "ps2_vu1_fast.h"
#include "ps2_vu1_aot.h"
#include "ps2_vu1_detail.h"
#include "runtime/ps2_vu1.h"
#include "runtime/ps2_memory.h"
#include "runtime/gs/gs_frontend.h"

#include <ps2_log.h>

#include <algorithm>
#include <atomic>
#include <cfenv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>
#include <utility>

#if defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h>
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(_MSC_VER)
#define VU_INLINE __forceinline
#else
#define VU_INLINE inline __attribute__((always_inline))
#endif
#define VU_INLINE_FMAC inline
#if defined(_MSC_VER)
#define VU_NOINLINE __declspec(noinline)
#else
#define VU_NOINLINE __attribute__((noinline))
#endif

namespace ps2vu
{
namespace fastimpl
{
    using namespace ps2vu;

    inline constexpr uint32_t kFmacLatency = 4u;
    inline constexpr uint32_t kAccForwardLatency = 1u;
    inline constexpr uint32_t kFlagCap = 8u;
    inline constexpr uint32_t kVfCap = 16u;
    inline constexpr uint32_t kStoreCap = 8u;
    inline constexpr uint32_t kKickBuffer = 0x10000u;
    inline constexpr uint64_t kNever = ~0ull;

    constexpr uint8_t laneBit(uint32_t c) { return static_cast<uint8_t>(8u >> c); }

    // Component bit mask (bit c = component c) -> per-component all-ones mask.
    alignas(16) inline constexpr uint32_t kCompMask[16][4] = {
        {0, 0, 0, 0}, {~0u, 0, 0, 0}, {0, ~0u, 0, 0}, {~0u, ~0u, 0, 0},
        {0, 0, ~0u, 0}, {~0u, 0, ~0u, 0}, {0, ~0u, ~0u, 0}, {~0u, ~0u, ~0u, 0},
        {0, 0, 0, ~0u}, {~0u, 0, 0, ~0u}, {0, ~0u, 0, ~0u}, {~0u, ~0u, 0, ~0u},
        {0, 0, ~0u, ~0u}, {~0u, 0, ~0u, ~0u}, {0, ~0u, ~0u, ~0u}, {~0u, ~0u, ~0u, ~0u}};

    // 4-bit reverse: lane bits (x=8..w=1) <-> component bits (x=1..w=8).
    inline constexpr uint8_t kRev4[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};

    enum Pipe : uint8_t
    {
        PipeNone = 0,
        PipeFmac,
        PipeLsu,
        PipeFdiv,
        PipeEfu,
        PipeIalu,
        PipeBranch,
        PipeXgkick
    };

    enum UpperKind : uint8_t
    {
        UK_NOP = 0,
        UK_FMAC,   // arithmetic with exact-result flags (applyFmacDest)
        UK_MAXMIN, // applyDest, no flags
        UK_ITOF,
        UK_FTOI,
        UK_ABS,
        UK_CLIP,
    };

    enum Arith : uint8_t
    {
        AR_ADD,
        AR_SUB,
        AR_MUL,
        AR_MADD,
        AR_MSUB,
        AR_OPMSUB,
        AR_OPMULA,
        AR_MAX,
        AR_MIN
    };

    enum Op2 : uint8_t
    {
        OP2_BC,
        OP2_Q,
        OP2_I,
        OP2_VEC
    };

    enum LowerKind : uint8_t
    {
        LK_NOP = 0,
        LK_LQ, LK_SQ, LK_ILW, LK_ISW, LK_IADDIU, LK_ISUBIU,
        LK_FCEQ, LK_FCSET, LK_FCAND, LK_FCOR, LK_FSEQ, LK_FSSET, LK_FSAND, LK_FSOR,
        LK_FMEQ, LK_FMAND, LK_FMOR, LK_FCGET,
        LK_B, LK_BAL, LK_JR, LK_JALR, LK_IBEQ, LK_IBNE, LK_IBLTZ, LK_IBGTZ, LK_IBLEZ, LK_IBGEZ,
        LK_IADD, LK_ISUB, LK_IADDI, LK_IAND, LK_IOR,
        LK_MOVE, LK_MR32, LK_LQI, LK_SQI, LK_LQD, LK_SQD, LK_DIV, LK_SQRT, LK_RSQRT, LK_WAITQ,
        LK_MTIR, LK_MFIR, LK_ILWR, LK_ISWR, LK_RNEXT, LK_RGET, LK_RINIT, LK_RXOR, LK_MFP,
        LK_XTOP, LK_XITOP, LK_XGKICK,
        LK_ESADD, LK_ERSADD, LK_ELENG, LK_ERLENG, LK_EATANXY, LK_EATANXZ, LK_ESUM, LK_ERSQRT,
        LK_ESQRT, LK_ESIN, LK_ERCPR, LK_WAITP, LK_EATAN, LK_EEXP,
    };

    // Usage as decodeUpperUsage/decodeLowerUsage compute it.
    struct Usage
    {
        uint8_t readReg[2]{};
        uint8_t readLanes[2]{};
        uint8_t readCount = 0;
        uint8_t writeReg = 0;
        uint8_t writeLanes = 0;
        uint16_t viRead = 0;
        uint16_t viWrite = 0;
        uint8_t accRead = 0;
        uint8_t accWrite = 0;
        uint8_t latency = 0;
        uint8_t viLatency = 0;
        uint8_t pipe = PipeNone;
        bool waitQ = false;
        bool waitP = false;
        bool delaysBranch = false;
        bool reserved = false;

        void read(uint8_t reg, uint8_t lanes)
        {
            if (lanes == 0u)
                return;
            for (uint32_t i = 0; i < readCount; ++i)
            {
                if (readReg[i] == reg)
                {
                    readLanes[i] |= lanes;
                    return;
                }
            }
            if (readCount < 2u)
            {
                readReg[readCount] = reg;
                readLanes[readCount] = lanes;
                ++readCount;
            }
        }
        void write(uint8_t reg, uint8_t lanes)
        {
            if (reg == 0u || lanes == 0u)
                return;
            if (writeReg == 0u)
            {
                writeReg = reg;
                writeLanes = lanes;
            }
            else if (writeReg == reg)
                writeLanes |= lanes;
        }
        uint8_t lanesRead(uint8_t reg) const
        {
            for (uint32_t i = 0; i < readCount; ++i)
                if (readReg[i] == reg)
                    return readLanes[i];
            return 0u;
        }
        void rdVi(uint8_t reg)
        {
            if (reg)
                viRead |= static_cast<uint16_t>(1u << reg);
        }
        void wrVi(uint8_t reg)
        {
            if (reg)
                viWrite |= static_cast<uint16_t>(1u << reg);
        }
    };

    struct DPair
    {
        uint64_t raw = 0;
        uint32_t lower = 0;
        uint32_t upper = 0;
        bool valid = false;
        bool iBit = false, eBit = false, dBit = false, tBit = false;
        bool reservedUpper = false, reservedLower = false;

        // upper
        uint8_t uKind = UK_NOP;
        uint8_t uArith = AR_ADD;
        uint8_t uOp2 = OP2_VEC;
        uint8_t uBc = 0;
        uint8_t uDest = 0;
        uint8_t uDestC = 0; // dest as component bits
        uint8_t uFs = 0, uFt = 0;
        uint8_t uTargetReg = 0; // fd or ft
        bool uToAcc = false;
        bool uProduct = false; // product-sum: product sticky flags
        uint8_t uScale = 0;    // ITOF/FTOI: 0,4,12,15

        // lower
        uint8_t lKind = LK_NOP;
        uint8_t lDest = 0;
        uint8_t lFt = 0, lFs = 0, lIt = 0, lIs = 0, lId = 0, lComp = 0;
        int32_t lImm = 0;
        uint32_t lImmU = 0;

        // scheduling
        uint8_t nReads = 0;
        uint8_t readReg[4]{};
        uint8_t readLanes[4]{};
        uint16_t viRead = 0;
        uint8_t accRead = 0;
        uint8_t lowerPipe = PipeNone;
        bool waitQ = false, waitP = false;
        uint8_t upWReg = 0, upWLanes = 0;
        uint8_t loWReg = 0, loWLanes = 0, loLat = 0;
        uint8_t viWReg = 0, viLat = 0;
        bool delaysBranch = false;
        uint8_t accWLanes = 0;
    };

    inline void decodeUpper(uint32_t upper, Usage &u, DPair &d)
    {
        u.pipe = PipeFmac;
        u.latency = kFmacLatency;
        const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
        const uint8_t dest = DEST(upper), fs = FS(upper), ft = FT(upper), fd = FD(upper);
        d.uDest = dest;
        d.uDestC = kRev4[dest];
        d.uFs = fs;
        d.uFt = ft;

        if (op <= 0x2Fu)
        {
            u.read(fs, dest);
            u.write(fd, dest);
            if (op <= 0x1Bu)
                u.read(ft, laneBit(op & 3u));
            else if (op >= 0x28u)
                u.read(ft, op == 0x2Eu ? 0xEu : dest);
            if ((op >= 0x08u && op <= 0x0Fu) || op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u ||
                op == 0x29u || op == 0x2Du || op == 0x2Eu)
                u.accRead = dest;

            d.uTargetReg = fd;
            d.uKind = UK_FMAC;
            d.uBc = op & 3u;
            if (op <= 0x1Bu)
            {
                d.uOp2 = OP2_BC;
                static constexpr uint8_t ar[7] = {AR_ADD, AR_SUB, AR_MADD, AR_MSUB, AR_MAX, AR_MIN, AR_MUL};
                d.uArith = ar[op >> 2];
                if (d.uArith == AR_MAX || d.uArith == AR_MIN)
                    d.uKind = UK_MAXMIN;
            }
            else
            {
                switch (op)
                {
                case 0x1C: d.uOp2 = OP2_Q; d.uArith = AR_MUL; break;
                case 0x1D: d.uOp2 = OP2_I; d.uArith = AR_MAX; d.uKind = UK_MAXMIN; break;
                case 0x1E: d.uOp2 = OP2_I; d.uArith = AR_MUL; break;
                case 0x1F: d.uOp2 = OP2_I; d.uArith = AR_MIN; d.uKind = UK_MAXMIN; break;
                case 0x20: d.uOp2 = OP2_Q; d.uArith = AR_ADD; break;
                case 0x21: d.uOp2 = OP2_Q; d.uArith = AR_MADD; break;
                case 0x22: d.uOp2 = OP2_I; d.uArith = AR_ADD; break;
                case 0x23: d.uOp2 = OP2_I; d.uArith = AR_MADD; break;
                case 0x24: d.uOp2 = OP2_Q; d.uArith = AR_SUB; break;
                case 0x25: d.uOp2 = OP2_Q; d.uArith = AR_MSUB; break;
                case 0x26: d.uOp2 = OP2_I; d.uArith = AR_SUB; break;
                case 0x27: d.uOp2 = OP2_I; d.uArith = AR_MSUB; break;
                case 0x28: d.uOp2 = OP2_VEC; d.uArith = AR_ADD; break;
                case 0x29: d.uOp2 = OP2_VEC; d.uArith = AR_MADD; break;
                case 0x2A: d.uOp2 = OP2_VEC; d.uArith = AR_MUL; break;
                case 0x2B: d.uOp2 = OP2_VEC; d.uArith = AR_MAX; d.uKind = UK_MAXMIN; break;
                case 0x2C: d.uOp2 = OP2_VEC; d.uArith = AR_SUB; break;
                case 0x2D: d.uOp2 = OP2_VEC; d.uArith = AR_MSUB; break;
                case 0x2E: d.uOp2 = OP2_VEC; d.uArith = AR_OPMSUB; break;
                case 0x2F: d.uOp2 = OP2_VEC; d.uArith = AR_MIN; d.uKind = UK_MAXMIN; break;
                default: break;
                }
            }
            d.uProduct = d.uKind == UK_FMAC && (d.uArith == AR_MADD || d.uArith == AR_MSUB || d.uArith == AR_OPMSUB);
            return;
        }

        if (op >= 0x3Cu)
        {
            const uint8_t s = static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu));
            const bool writesAcc = s <= 0x0Fu || (s >= 0x18u && s <= 0x1Cu) || s == 0x1Eu ||
                                   (s >= 0x20u && s <= 0x2Au) || (s >= 0x2Cu && s <= 0x2Eu);
            if (writesAcc)
            {
                u.read(fs, dest);
                if (s <= 0x1Bu)
                    u.read(ft, laneBit(s & 3u));
                else if (s >= 0x28u && s <= 0x2Eu)
                    u.read(ft, s == 0x2Eu ? 0xEu : dest);
                u.accWrite = dest;
                if ((s >= 0x08u && s <= 0x0Fu) || s == 0x21u || s == 0x23u || s == 0x25u || s == 0x27u ||
                    s == 0x29u || s == 0x2Du)
                    u.accRead = dest;

                d.uKind = UK_FMAC;
                d.uToAcc = true;
                d.uBc = s & 3u;
                if (s <= 0x0Fu || (s >= 0x18u && s <= 0x1Bu))
                {
                    d.uOp2 = OP2_BC;
                    static constexpr uint8_t ar[7] = {AR_ADD, AR_SUB, AR_MADD, AR_MSUB, AR_ADD, AR_ADD, AR_MUL};
                    d.uArith = ar[s >> 2];
                }
                else
                {
                    switch (s)
                    {
                    case 0x1C: d.uOp2 = OP2_Q; d.uArith = AR_MUL; break;
                    case 0x1E: d.uOp2 = OP2_I; d.uArith = AR_MUL; break;
                    case 0x20: d.uOp2 = OP2_Q; d.uArith = AR_ADD; break;
                    case 0x21: d.uOp2 = OP2_Q; d.uArith = AR_MADD; break;
                    case 0x22: d.uOp2 = OP2_I; d.uArith = AR_ADD; break;
                    case 0x23: d.uOp2 = OP2_I; d.uArith = AR_MADD; break;
                    case 0x24: d.uOp2 = OP2_Q; d.uArith = AR_SUB; break;
                    case 0x25: d.uOp2 = OP2_Q; d.uArith = AR_MSUB; break;
                    case 0x26: d.uOp2 = OP2_I; d.uArith = AR_SUB; break;
                    case 0x27: d.uOp2 = OP2_I; d.uArith = AR_MSUB; break;
                    case 0x28: d.uOp2 = OP2_VEC; d.uArith = AR_ADD; break;
                    case 0x29: d.uOp2 = OP2_VEC; d.uArith = AR_MADD; break;
                    case 0x2A: d.uOp2 = OP2_VEC; d.uArith = AR_MUL; break;
                    case 0x2C: d.uOp2 = OP2_VEC; d.uArith = AR_SUB; break;
                    case 0x2D: d.uOp2 = OP2_VEC; d.uArith = AR_MSUB; break;
                    case 0x2E: d.uOp2 = OP2_VEC; d.uArith = AR_OPMULA; break;
                    default: break;
                    }
                }
                // calculateFmacProductSticky: special product-sums exclude OPMULA.
                d.uProduct = d.uArith == AR_MADD || d.uArith == AR_MSUB;
            }
            else if (s >= 0x10u && s <= 0x17u)
            {
                u.read(fs, dest);
                u.write(ft, dest);
                d.uKind = s <= 0x13u ? UK_ITOF : UK_FTOI;
                static constexpr uint8_t sc[4] = {0, 4, 12, 15};
                d.uScale = sc[s & 3u];
                d.uTargetReg = ft;
            }
            else if (s == 0x1Du)
            {
                u.read(fs, dest);
                u.write(ft, dest);
                d.uKind = UK_ABS;
                d.uTargetReg = ft;
            }
            else if (s == 0x1Fu)
            {
                u.read(fs, 0xEu);
                u.read(ft, 0x1u);
                d.uKind = UK_CLIP;
            }
            else if (s != 0x2Fu && s != 0x30u)
                u.reserved = true;
            return;
        }
        u.reserved = true;
    }

    inline void decodeLower(uint32_t lower, bool vu1, Usage &u, DPair &d)
    {
        if (lower == 0u || lower == 0x8000033Cu)
            return;
        const uint8_t opHi = static_cast<uint8_t>((lower >> 25) & 0x7Fu);
        const uint8_t vfT = FT(lower), vfS = FS(lower), viT = VIT(lower), viS = VIS(lower), viD = VID(lower);
        const uint8_t dest = DEST(lower);
        d.lDest = dest;
        d.lFt = vfT;
        d.lFs = vfS;
        d.lIt = viT;
        d.lIs = viS;
        d.lId = viD;
        d.lImm = IMM11(lower);
        // ILW/ILWR component: first lane of dest in xyzw order.
        d.lComp = (dest & 8u) ? 0u : (dest & 4u) ? 1u : (dest & 2u) ? 2u : 3u;

        switch (opHi)
        {
        case 0x00: u.pipe = PipeLsu; u.latency = 4; u.rdVi(viS); u.write(vfT, dest); d.lKind = LK_LQ; return;
        case 0x01: u.pipe = PipeLsu; u.latency = 1; u.rdVi(viT); u.read(vfS, dest); d.lKind = LK_SQ; return;
        case 0x04: u.pipe = PipeLsu; u.latency = 4; u.rdVi(viS); u.wrVi(viT); d.lKind = LK_ILW; return;
        case 0x05: u.pipe = PipeLsu; u.latency = 1; u.rdVi(viS); u.rdVi(viT); d.lKind = LK_ISW; return;
        case 0x08:
        case 0x09:
            u.pipe = PipeIalu; u.latency = 1; u.delaysBranch = true; u.rdVi(viS); u.wrVi(viT);
            d.lKind = opHi == 0x08 ? LK_IADDIU : LK_ISUBIU;
            d.lImm = static_cast<int32_t>((lower & 0x7FFu) | ((lower >> 10) & 0x7800u));
            return;
        case 0x10:
        case 0x12:
        case 0x13:
            u.pipe = PipeIalu; u.latency = 1; u.wrVi(1u);
            d.lKind = opHi == 0x10 ? LK_FCEQ : opHi == 0x12 ? LK_FCAND : LK_FCOR;
            d.lImmU = lower & 0xFFFFFFu;
            return;
        case 0x11: u.pipe = PipeFmac; u.latency = kFmacLatency; d.lKind = LK_FCSET; d.lImmU = lower & 0xFFFFFFu; return;
        case 0x14:
        case 0x16:
        case 0x17:
            u.pipe = PipeIalu; u.latency = 1; u.wrVi(viT);
            d.lKind = opHi == 0x14 ? LK_FSEQ : opHi == 0x16 ? LK_FSAND : LK_FSOR;
            d.lImmU = (((lower >> 21) & 0x1u) << 11) | (lower & 0x7FFu);
            return;
        case 0x15:
            u.pipe = PipeFmac; u.latency = kFmacLatency; d.lKind = LK_FSSET;
            d.lImmU = (((lower >> 21) & 0x1u) << 11) | (lower & 0x7FFu);
            return;
        case 0x18:
        case 0x1A:
        case 0x1B:
            u.pipe = PipeIalu; u.latency = 1; u.rdVi(viS); u.wrVi(viT);
            d.lKind = opHi == 0x18 ? LK_FMEQ : opHi == 0x1A ? LK_FMAND : LK_FMOR;
            return;
        case 0x1C: u.pipe = PipeIalu; u.latency = 1; u.wrVi(viT); d.lKind = LK_FCGET; return;
        case 0x20: u.pipe = PipeBranch; d.lKind = LK_B; return;
        case 0x21: u.pipe = PipeBranch; u.latency = 1; u.wrVi(viT); d.lKind = LK_BAL; return;
        case 0x24: u.pipe = PipeBranch; u.rdVi(viS); d.lKind = LK_JR; return;
        case 0x25: u.pipe = PipeBranch; u.latency = 1; u.rdVi(viS); u.wrVi(viT); d.lKind = LK_JALR; return;
        case 0x28:
        case 0x29:
            u.pipe = PipeBranch; u.rdVi(viS); u.rdVi(viT); d.lKind = opHi == 0x28 ? LK_IBEQ : LK_IBNE; return;
        case 0x2C:
        case 0x2D:
        case 0x2E:
        case 0x2F:
            u.pipe = PipeBranch; u.rdVi(viS);
            d.lKind = static_cast<uint8_t>(LK_IBLTZ + (opHi - 0x2C));
            return;
        case 0x40: break;
        default: u.reserved = true; return;
        }

        const uint8_t direct = static_cast<uint8_t>(lower & 0x3Fu);
        if (direct == 0x30u || direct == 0x31u || direct == 0x34u || direct == 0x35u)
        {
            u.pipe = PipeIalu; u.latency = 1; u.delaysBranch = true; u.rdVi(viS); u.rdVi(viT); u.wrVi(viD);
            d.lKind = direct == 0x30u ? LK_IADD : direct == 0x31u ? LK_ISUB : direct == 0x34u ? LK_IAND : LK_IOR;
            return;
        }
        if (direct == 0x32u)
        {
            u.pipe = PipeIalu; u.latency = 1; u.delaysBranch = true; u.rdVi(viS); u.wrVi(viT);
            d.lKind = LK_IADDI;
            d.lImm = static_cast<int16_t>(static_cast<int32_t>((lower >> 6) & 0x1Fu) << 27 >> 27);
            return;
        }
        if (direct < 0x3Cu)
        {
            u.reserved = true;
            return;
        }

        const uint8_t s = static_cast<uint8_t>((lower & 3u) | ((lower >> 4) & 0x7Cu));
        const uint8_t fsfLane = laneBit((lower >> 21) & 3u);
        const uint8_t ftfLane = laneBit((lower >> 23) & 3u);
        d.lComp = static_cast<uint8_t>((lower >> 21) & 3u); // fsf for MTIR/RINIT/RXOR/EFU; DIV uses its own fields
        switch (s)
        {
        case 0x30:
        case 0x31:
            u.pipe = PipeFmac; u.latency = 4; u.read(vfS, s == 0x31u ? 0xFu : dest); u.write(vfT, dest);
            d.lKind = s == 0x30u ? LK_MOVE : LK_MR32;
            break;
        case 0x34:
        case 0x36:
            u.pipe = PipeLsu; u.latency = 4; u.viLatency = 1; u.delaysBranch = true; u.rdVi(viS); u.wrVi(viS); u.write(vfT, dest);
            d.lKind = s == 0x34u ? LK_LQI : LK_LQD;
            break;
        case 0x35:
        case 0x37:
            u.pipe = PipeLsu; u.latency = 1; u.delaysBranch = true; u.rdVi(viT); u.wrVi(viT); u.read(vfS, dest);
            d.lKind = s == 0x35u ? LK_SQI : LK_SQD;
            break;
        case 0x38: u.pipe = PipeFdiv; u.latency = 7; u.read(vfS, fsfLane); u.read(vfT, ftfLane); d.lKind = LK_DIV; break;
        case 0x39: u.pipe = PipeFdiv; u.latency = 7; u.read(vfT, ftfLane); d.lKind = LK_SQRT; break;
        case 0x3A: u.pipe = PipeFdiv; u.latency = 13; u.read(vfS, fsfLane); u.read(vfT, ftfLane); d.lKind = LK_RSQRT; break;
        case 0x3B: u.pipe = PipeFdiv; u.waitQ = true; d.lKind = LK_WAITQ; break;
        case 0x3C: u.pipe = PipeIalu; u.latency = 1; u.delaysBranch = true; u.read(vfS, fsfLane); u.wrVi(viT); d.lKind = LK_MTIR; break;
        case 0x3D: u.pipe = PipeFmac; u.latency = 4; u.rdVi(viS); u.write(vfT, dest); d.lKind = LK_MFIR; break;
        case 0x3E: u.pipe = PipeLsu; u.latency = 4; u.rdVi(viS); u.wrVi(viT); d.lKind = LK_ILWR; d.lComp = (dest & 8u) ? 0u : (dest & 4u) ? 1u : (dest & 2u) ? 2u : 3u; break;
        case 0x3F: u.pipe = PipeLsu; u.latency = 1; u.rdVi(viS); u.rdVi(viT); d.lKind = LK_ISWR; break;
        case 0x40:
        case 0x41: u.pipe = PipeFmac; u.latency = 4; u.write(vfT, dest); d.lKind = s == 0x40u ? LK_RNEXT : LK_RGET; break;
        case 0x42:
        case 0x43: u.pipe = PipeIalu; u.latency = 1; u.read(vfS, fsfLane); d.lKind = s == 0x42u ? LK_RINIT : LK_RXOR; break;
        case 0x64:
            if (!vu1) { u.reserved = true; break; }
            u.pipe = PipeFmac; u.latency = 4; u.write(vfT, dest); d.lKind = LK_MFP;
            break;
        case 0x68:
        case 0x69: u.pipe = PipeIalu; u.latency = 1; u.wrVi(viT); d.lKind = s == 0x68u ? LK_XTOP : LK_XITOP; break;
        case 0x6C:
            if (!vu1) { u.reserved = true; break; }
            u.pipe = PipeXgkick; u.latency = 2; u.rdVi(viS); d.lKind = LK_XGKICK;
            break;
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76:
        case 0x77: case 0x78: case 0x79: case 0x7A: case 0x7C: case 0x7D:
        {
            if (!vu1) { u.reserved = true; break; }
            u.pipe = PipeEfu;
            static constexpr uint8_t lat[14] = {11, 18, 18, 24, 54, 54, 12, 18, 12, 29, 12, 0, 54, 44};
            static constexpr uint8_t kind[14] = {LK_ESADD, LK_ERSADD, LK_ELENG, LK_ERLENG, LK_EATANXY, LK_EATANXZ, LK_ESUM,
                                                 LK_ERSQRT, LK_ESQRT, LK_ESIN, LK_ERCPR, LK_WAITP, LK_EATAN, LK_EEXP};
            u.latency = lat[s - 0x70u];
            d.lKind = kind[s - 0x70u];
            if (s <= 0x73u)
                u.read(vfS, 0xEu);
            else if (s == 0x74u)
                u.read(vfS, 0xCu);
            else if (s == 0x75u)
                u.read(vfS, 0xAu);
            else if (s == 0x76u)
                u.read(vfS, 0xFu);
            else
                u.read(vfS, fsfLane);
            break;
        }
        case 0x7B:
            if (!vu1) { u.reserved = true; break; }
            u.pipe = PipeEfu; u.waitP = true; d.lKind = LK_WAITP;
            break;
        default: u.reserved = true; break;
        }
    }

    inline void decodePair(DPair &d, uint64_t raw, bool vu1)
    {
        d = DPair{};
        d.raw = raw;
        d.valid = true;
        d.lower = static_cast<uint32_t>(raw);
        d.upper = static_cast<uint32_t>(raw >> 32);
        d.iBit = (d.upper & 0x80000000u) != 0u;
        d.eBit = (d.upper & 0x40000000u) != 0u;
        d.dBit = (d.upper & 0x10000000u) != 0u;
        d.tBit = (d.upper & 0x08000000u) != 0u;
        Usage uu, lu;
        decodeUpper(d.upper, uu, d);
        if (!d.iBit)
            decodeLower(d.lower, vu1, lu, d);
        else
            d.lKind = LK_NOP;
        d.reservedUpper = uu.reserved;
        d.reservedLower = lu.reserved;

        uint8_t suppressed = 0u;
        if (uu.writeReg != 0u && (lu.lanesRead(uu.writeReg) != 0u || lu.writeReg == uu.writeReg))
        {
            if (lu.writeReg == uu.writeReg)
                suppressed = uu.writeReg;
        }

        // Stall reads (reg 0 is never marked busy, so its reads never stall).
        auto addRead = [&d](uint8_t reg, uint8_t lanes)
        {
            if (reg == 0u || lanes == 0u)
                return;
            for (uint32_t i = 0; i < d.nReads; ++i)
            {
                if (d.readReg[i] == reg)
                {
                    d.readLanes[i] |= lanes;
                    return;
                }
            }
            d.readReg[d.nReads] = reg;
            d.readLanes[d.nReads] = lanes;
            ++d.nReads;
        };
        for (uint32_t i = 0; i < uu.readCount; ++i)
            addRead(uu.readReg[i], uu.readLanes[i]);
        for (uint32_t i = 0; i < lu.readCount; ++i)
            addRead(lu.readReg[i], lu.readLanes[i]);
        d.viRead = static_cast<uint16_t>(uu.viRead | lu.viRead);
        d.accRead = static_cast<uint8_t>(uu.accRead | lu.accRead);
        d.lowerPipe = lu.pipe;
        d.waitQ = lu.waitQ;
        d.waitP = lu.waitP;
        d.upWReg = uu.writeReg;
        d.upWLanes = uu.writeLanes;
        if (lu.writeReg != 0u && lu.writeReg != suppressed)
        {
            d.loWReg = lu.writeReg;
            d.loWLanes = lu.writeLanes;
            d.loLat = lu.latency;
        }
        for (uint32_t reg = 1; reg < 16u; ++reg)
        {
            if (lu.viWrite & (1u << reg))
            {
                d.viWReg = static_cast<uint8_t>(reg);
                break;
            }
        }
        d.viLat = lu.viLatency != 0u ? lu.viLatency : lu.latency;
        d.delaysBranch = lu.delaysBranch;
        d.accWLanes = uu.accWrite;
    }

    // ---- float helpers ------------------------------------------------------------------------

    VU_INLINE float normalizeOperand(float value)
    {
        uint32_t bits;
        std::memcpy(&bits, &value, 4);
        const uint32_t e = (bits >> 23) & 0xFFu;
        if (e == 0u)
            bits &= 0x80000000u;
        else if (e == 0xFFu)
            bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
        std::memcpy(&value, &bits, 4);
        return value;
    }

    VU_INLINE float normalizeResult(float value)
    {
        uint32_t bits;
        std::memcpy(&bits, &value, 4);
        const uint32_t sign = bits & 0x80000000u;
        const uint32_t e = (bits >> 23) & 0xFFu;
        if ((bits & 0x7FFFFFFFu) != 0u)
        {
            if (e == 0u)
                bits = sign;
            else if (e == 0xFFu)
                bits = sign | 0x7F7FFFFFu;
        }
        std::memcpy(&value, &bits, 4);
        return value;
    }

    VU_INLINE __m128 normPs(__m128 v)
    {
        const __m128i b = _mm_castps_si128(v);
        const __m128i expMask = _mm_set1_epi32(0x7F800000);
        const __m128i signMask = _mm_set1_epi32(static_cast<int>(0x80000000u));
        const __m128i e = _mm_and_si128(b, expMask);
        const __m128i s = _mm_and_si128(b, signMask);
        const __m128i z = _mm_cmpeq_epi32(e, _mm_setzero_si128());
        const __m128i m = _mm_cmpeq_epi32(e, expMask);
        __m128i r = _mm_or_si128(_mm_andnot_si128(z, b), _mm_and_si128(z, s));
        const __m128i maxv = _mm_or_si128(s, _mm_set1_epi32(0x7F7FFFFF));
        r = _mm_or_si128(_mm_andnot_si128(m, r), _mm_and_si128(m, maxv));
        return _mm_castsi128_ps(r);
    }

    // Per-lane flags of an exact (double) result, as normalizeFmacExactResult computes them.
    struct ExactFlags
    {
        uint32_t zero = 0, sign = 0, under = 0, over = 0; // component bit masks (bit c = component c)
    };

    inline ExactFlags exactFlags(__m128d lo, __m128d hi)
    {
        const __m128d zero = _mm_setzero_pd();
        const __m128d absMask = _mm_castsi128_pd(_mm_set1_epi64x(0x7FFFFFFFFFFFFFFFll));
        const __m128d fmax = _mm_set1_pd(static_cast<double>(std::numeric_limits<float>::max()));
        const __m128d fmin = _mm_set1_pd(static_cast<double>(std::numeric_limits<float>::min()));
        const __m128d alo = _mm_and_pd(lo, absMask), ahi = _mm_and_pd(hi, absMask);
        ExactFlags f;
        f.sign = static_cast<uint32_t>(_mm_movemask_pd(lo) | (_mm_movemask_pd(hi) << 2));
        f.zero = static_cast<uint32_t>(_mm_movemask_pd(_mm_cmpeq_pd(alo, zero)) | (_mm_movemask_pd(_mm_cmpeq_pd(ahi, zero)) << 2));
        f.over = static_cast<uint32_t>(_mm_movemask_pd(_mm_cmpgt_pd(alo, fmax)) | (_mm_movemask_pd(_mm_cmpgt_pd(ahi, fmax)) << 2));
        const uint32_t lt = static_cast<uint32_t>(_mm_movemask_pd(_mm_cmplt_pd(alo, fmin)) | (_mm_movemask_pd(_mm_cmplt_pd(ahi, fmin)) << 2));
        f.under = lt & ~f.zero;
        return f;
    }

    inline uint32_t statusFromFlags(uint32_t z, uint32_t s, uint32_t u, uint32_t o)
    {
        return (z ? 1u : 0u) | (s ? 2u : 0u) | (u ? 4u : 0u) | (o ? 8u : 0u);
    }

    // Lanes in zc become +-0, lanes in oc +-FLT_MAX (component bit masks; the sign comes from `sign`). Written with
    // masks on purpose: as a loop with conditional stores, MSVC 19.44 with /arch:AVX2 turns it into vpmaskmovd and
    // drops the store that filled the array before, so the untouched lanes came out as 0 or garbage. That was the
    // "AVX2 breaks the colours" bug (2784 of 4096 mask combinations wrong; correct without AVX2).
    inline __m128 patchFmacLanes(__m128 r, uint32_t zc, uint32_t oc, uint32_t sign)
    {
        const __m128i laneBits = _mm_setr_epi32(1, 2, 4, 8);
        const auto lanes = [laneBits](uint32_t bits)
        { return _mm_cmpeq_epi32(_mm_and_si128(_mm_set1_epi32(static_cast<int>(bits)), laneBits), laneBits); };
        const __m128i z = lanes(zc);
        const __m128i o = _mm_andnot_si128(z, lanes(oc));
        const __m128i value = _mm_or_si128(_mm_slli_epi32(lanes(sign), 31), _mm_and_si128(o, _mm_set1_epi32(0x7F7FFFFF)));
        const __m128i patched = _mm_or_si128(z, o);
        return _mm_castsi128_ps(_mm_or_si128(_mm_andnot_si128(patched, _mm_castps_si128(r)), _mm_and_si128(patched, value)));
    }

    // Every DPair field, in declaration order (the AOT emitter writes them, aotFingerprint hashes them).
    // A new DPair field must be added here: the size check below fails until it is.
    template <class F>
    inline void visitDPair(const DPair &d, F &&f)
    {
        static_assert(sizeof(DPair) == 80u, "DPair changed: update visitDPair");
        f("raw", d.raw); f("lower", d.lower); f("upper", d.upper); f("valid", d.valid);
        f("iBit", d.iBit); f("eBit", d.eBit); f("dBit", d.dBit); f("tBit", d.tBit);
        f("reservedUpper", d.reservedUpper); f("reservedLower", d.reservedLower);
        f("uKind", d.uKind); f("uArith", d.uArith); f("uOp2", d.uOp2); f("uBc", d.uBc); f("uDest", d.uDest);
        f("uDestC", d.uDestC); f("uFs", d.uFs); f("uFt", d.uFt); f("uTargetReg", d.uTargetReg);
        f("uToAcc", d.uToAcc); f("uProduct", d.uProduct); f("uScale", d.uScale);
        f("lKind", d.lKind); f("lDest", d.lDest); f("lFt", d.lFt); f("lFs", d.lFs); f("lIt", d.lIt); f("lIs", d.lIs);
        f("lId", d.lId); f("lComp", d.lComp); f("lImm", d.lImm); f("lImmU", d.lImmU);
        f("nReads", d.nReads);
        f("readReg[0]", d.readReg[0]); f("readReg[1]", d.readReg[1]); f("readReg[2]", d.readReg[2]); f("readReg[3]", d.readReg[3]);
        f("readLanes[0]", d.readLanes[0]); f("readLanes[1]", d.readLanes[1]); f("readLanes[2]", d.readLanes[2]);
        f("readLanes[3]", d.readLanes[3]);
        f("viRead", d.viRead); f("accRead", d.accRead); f("lowerPipe", d.lowerPipe); f("waitQ", d.waitQ); f("waitP", d.waitP);
        f("upWReg", d.upWReg); f("upWLanes", d.upWLanes); f("loWReg", d.loWReg); f("loWLanes", d.loWLanes); f("loLat", d.loLat);
        f("viWReg", d.viWReg); f("viLat", d.viLat); f("delaysBranch", d.delaysBranch); f("accWLanes", d.accWLanes);
    }

    // Scalar long double path for platforms where long double is wider than double (the reference
    // computes its "exact" values in long double).
    inline constexpr bool kLongDoubleIsDouble = sizeof(long double) == sizeof(double);

    inline float vuEatan(float value)
    {
        constexpr float coefficients[] = {0.999999344348907f, -0.333298563957214f, 0.199465364217758f, -0.13085337519646f,
                                          0.096420042216778f, -0.055909886956215f, 0.021861229091883f, -0.004054057877511f};
        constexpr float quarterPi = 0.785398185253143f;
        const float squared = value * value;
        float polynomial = coefficients[7];
        for (int index = 6; index >= 0; --index)
            polynomial = coefficients[index] + squared * polynomial;
        return quarterPi + value * polynomial;
    }

    inline float vuEsin(float value)
    {
        constexpr float coefficients[] = {1.0f, -0.166666567325592f, 0.008333025500178f, -0.000198074136279f, 0.000002601886990f};
        const float squared = value * value;
        float polynomial = coefficients[4];
        for (int index = 3; index >= 0; --index)
            polynomial = coefficients[index] + squared * polynomial;
        return value * polynomial;
    }

    inline float vuEexp(float value)
    {
        constexpr float coefficients[] = {0.249998688697815f, 0.031257584691048f, 0.002591371303424f,
                                          0.000171562001924f, 0.000005430199963f, 0.000000690600018f};
        float polynomial = coefficients[5];
        for (int index = 4; index >= 0; --index)
            polynomial = coefficients[index] + value * polynomial;
        polynomial = 1.0f + value * polynomial;
        polynomial *= polynomial;
        polynomial *= polynomial;
        return polynomial != 0.0f ? 1.0f / polynomial : std::numeric_limits<float>::max();
    }

    inline int32_t vuFloatToInt(float value, float scale)
    {
        const double scaled = static_cast<double>(value) * static_cast<double>(scale);
        if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max()))
            return std::numeric_limits<int32_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min()))
            return std::numeric_limits<int32_t>::min();
        return static_cast<int32_t>(scaled);
    }
}
}

namespace ps2vu
{
    using namespace fastimpl;
}

// ---- engine --------------------------------------------------------------------------------------

struct ps2vu::FastVu::Impl
{
    struct FlagEntry
    {
        uint64_t ready, issue;
        uint32_t mac, status, extraSticky, clip;
        bool wMac, wStatus, wSticky, wClip;
    };
    struct VfEntry
    {
        uint64_t ready, seq;
        alignas(16) float value[4];
        uint8_t reg, lanes;
    };
    struct StoreEntry
    {
        uint64_t ready;
        uint32_t address;
        uint32_t words[4];
        uint8_t lanes;
    };
    struct Scalar
    {
        uint64_t ready = 0;
        float value = 0.0f;
        uint32_t statusDi = 0;
        bool valid = false;
    };

    explicit Impl(bool vu1Unit) : vu1(vu1Unit), kickPacket(kKickBuffer) {}

    // ---- trace engine types (see "trace engine" below) ----
    static constexpr uint16_t kNoFlag = 0xFFFFu;
    static constexpr uint16_t kNoSlot = 0xFFFFu;
    static constexpr uint32_t kMaxBlockPairs = 256u;
    static constexpr uint32_t kMaxVariants = 16u;
    static constexpr uint32_t kMaxBlocksPerPc = 8u;
    static constexpr uint32_t kKeyMax = 128u;
    static constexpr uint32_t kMaxBlockCycles = 60000u;

    enum TOpKind : uint8_t
    {
        TO_FLAG,
        TO_Q,
        TO_P,
        TO_STORE,
        TO_VF,
        TO_VF_ALL,
        TO_VI,
        TO_ACC,
        TO_KICKCHECK,
        TO_KICKFAIL, // after an XGKICK: leave if the new transfer is predicted to fail
        TO_PAIR,
        TO_END
    };
    struct TOp
    {
        uint8_t kind, reg, mask, pad;
        uint16_t slot, aux;
    };
    using ExecFn = void (*)(Impl &, const DPair &);
    // Commits run before a pair (or at the block end): flags fBegin..+fN, then Q, then commits[cBegin..]
    // as pN P, stN stores, vfN VF, viN VI, accN ACC.
    struct TGroup
    {
        uint16_t fBegin;
        uint8_t fN, pN, stN, vfN, viN, accN;
        uint16_t qSlot;
        uint32_t cBegin;
    };
    struct TCommit
    {
        uint16_t slot;
        uint8_t reg, mask;
        uint32_t aux;
    };
    enum : uint16_t
    {
        TF_CYC = 1,  // XGKICK: needs the cycle counter
        TF_PC = 2,   // branch: needs state.pc
        TF_EBIT = 4, // sets state.ebit
        TF_VI_NOW = 8,   // VI write (latency 1) goes to vi[] at issue
        TF_ACC_NOW = 16, // ACC write goes to acc at issue
        // Committed at issue because nothing can observe the difference (see compileVariant):
        TF_UPF_NOW = 32,  // the upper flag entry
        TF_LOF_NOW = 64,  // the lower flag entry (FCSET)
        TF_UPV_NOW = 128, // the upper VF write
        TF_LOV_NOW = 256, // the lower VF write
        TF_PRE = 512,     // pre group is not empty
    };
    struct TPair
    {
        ExecFn up, lo; // execUpper/execLower specialised for the pair (null: nothing to do)
        TGroup pre;
        const DPair *d;
        float *upPtr, *loPtr; // upOut/loOut
        uint32_t t;           // issue cycle, relative to the block entry
        uint32_t pc;
        uint16_t upSlot, loSlot, viSlot, stSlot, sSlot;
        uint16_t upFlag, loFlag;
        uint16_t fl; // TF_*
    };
    enum TPendCat : uint8_t
    {
        TP_FLAG,
        TP_Q,
        TP_P,
        TP_VF,
        TP_VI
    };
    struct TPend
    {
        uint8_t cat, reg, lanes, idx;
        uint16_t slot;
        uint32_t ready; // relative
        int32_t issue;  // relative (flags)
    };
    struct TBlock;
    struct TVariant;
    struct TLink
    {
        uint32_t pc;
        TBlock *block;
        TVariant *v;
    };
    struct TExit
    {
        static constexpr uint32_t kLinks = 2u;
        uint32_t cycle; // relative cycle the engine is left at
        uint32_t pc;    // state.pc there
        bool branchEnd; // after a delay slot: a taken branch overrides pc
        uint32_t pendBegin, pendEnd;
        uint32_t ghost, efuRes; // relative
        uint32_t pairs, stall;
        bool programEnd;
        uint32_t nLinks;
        TLink links[kLinks]; // blocks this exit continued into (TO_END exits)
    };
    struct TVariant
    {
        uint8_t key[kKeyMax];
        uint32_t keyLen = 0;
        std::vector<TOp> ops;
        std::vector<TPair> pairs;
        std::vector<TPend> pend;
        std::vector<TExit> exits;
        std::vector<TCommit> commits;
        TGroup endPre{};
        uint32_t lastIssue = 0;
        bool kickAtStart = false;
        bool simple = false; // ops are the pairs in order, then TO_END
        // AOT (PS2X_VU1_ENGINE=aot): the op list compiled ahead of time to C++ (ps2_vu1_aot.h), bound by
        // fingerprint when the variant is compiled. Returns the exit index, | kAotEnd for the end exit.
        AotFn aot = nullptr; // called with this variant as `variant`
        uint64_t pairsRun = 0; // profile for the AOT generator
        bool aotTried = false; // looked up (in aot mode; the cache outlives engine switches)
    };
    static constexpr uint32_t kAotEnd = 0x80000000u;
    struct TBlock
    {
        uint32_t pc = 0, codeSize = 0;
        std::vector<uint32_t> examPc; // every pair the shape depends on
        std::vector<uint64_t> examRaw;
        std::vector<DPair> dec; // the pairs of the block
        std::vector<uint32_t> pcs;
        bool programEnd = false;
        uint64_t lastUse = 0;
        std::vector<std::unique_ptr<TVariant>> variants;
    };
    struct TPcSlot
    {
        uint32_t gen = 0;
        TBlock *cur = nullptr;
        std::vector<std::unique_ptr<TBlock>> all;
    };

    const bool vu1;
    std::vector<DPair> decoded;

    // Architectural registers for the duration of run() (copied from / to VU1State).
    alignas(16) float vf[32][4]{};
    alignas(16) float acc[4]{};
    int32_t vi[16]{};
    float q = 0, p = 0, iReg = 0;
    uint32_t rReg = 0, mac = 0, clip = 0, status = 0;

    uint64_t cyc = 0;
    uint64_t nextEvent = kNever;

    // pipelines
    FlagEntry flags[kFlagCap]{};
    uint32_t flagHead = 0, flagCount = 0;
    VfEntry vfq[kVfCap]{};
    uint32_t vfHead = 0, vfCount = 0;
    uint64_t seq = 0;
    uint64_t vfLatest[32][4]{};
    uint64_t viPendReady[16]{};
    int32_t viPendValue[16]{};
    uint16_t viPendMask = 0;
    uint64_t viGhostReady = 0; // superseded VI writes still occupy the reference pipeline until then
    uint64_t accPendReady[4]{};
    float accPendValue[4]{};
    uint8_t accPendMask = 0;
    StoreEntry stores[kStoreCap]{};
    uint32_t storeHead = 0, storeCount = 0;
    Scalar fdiv{};
    Scalar efu[2]{};
    uint64_t efuResourceReady = 0;

    // scoreboard (supersets of the lanes whose ready cycle is in the future)
    uint64_t vfReady[32][4]{};
    uint8_t vfBusy[32]{};
    uint64_t viReady[16]{};
    uint16_t viBusy = 0;
    uint64_t accReady[4]{};
    uint8_t accBusy = 0;

    uint32_t workingClip = 0;
    int32_t viBackupValue = 0;
    uint8_t viBackupReg = 0;
    bool viBackupValid = false;
    bool stopRequested = false;
    bool pendingHaltD = false, pendingHaltT = false;

    // XGKICK
    std::vector<uint8_t> kickPacket;
    uint32_t kickSource = 0, kickTotal = 0, kickCopied = 0, kickTagEnd = 0, kickCredit = 0;
    bool kickActive = false, kickEop = false;

    // per run
    uint8_t *data = nullptr;
    uint32_t dataSize = 0;
    GS *gs = nullptr;
    PS2Memory *memory = nullptr;
    VU1State *st = nullptr;
    bool instantKick = false;

    void resetPipelines(uint32_t stateClip)
    {
        flagHead = flagCount = 0;
        vfHead = vfCount = 0;
        seq = 0;
        std::memset(vfLatest, 0, sizeof(vfLatest));
        viPendMask = 0;
        viGhostReady = 0;
        accPendMask = 0;
        storeHead = storeCount = 0;
        fdiv = {};
        efu[0] = {};
        efu[1] = {};
        efuResourceReady = 0;
        std::memset(vfReady, 0, sizeof(vfReady));
        std::memset(vfBusy, 0, sizeof(vfBusy));
        std::memset(viReady, 0, sizeof(viReady));
        viBusy = 0;
        std::memset(accReady, 0, sizeof(accReady));
        accBusy = 0;
        workingClip = stateClip;
        viBackupValue = 0;
        viBackupReg = 0;
        viBackupValid = false;
        stopRequested = false;
        pendingHaltD = pendingHaltT = false;
        kickSource = kickTotal = kickCopied = kickTagEnd = kickCredit = 0;
        kickActive = kickEop = false;
        nextEvent = kNever;
    }

    uint32_t pcMask() const { return vu1 ? 0x3FFFu : 0x0FFFu; }

    void reportReserved(bool upper, uint32_t instruction)
    {
        RUNTIME_ERROR("[VU" << (vu1 ? "1" : "0") << " reserved " << (upper ? "upper" : "lower") << "] cycle=" << cyc
                            << " pc=0x" << std::hex << st->pc << " instruction=0x" << instruction << std::dec << '\n');
        stopRequested = true;
    }

    void noteEvent(uint64_t ready)
    {
        if (ready < nextEvent)
            nextEvent = ready;
    }

    // ---- queues (reference: queue*) ----

    FlagEntry *pushFlag()
    {
        if (flagCount >= kFlagCap)
            return nullptr;
        FlagEntry &e = flags[(flagHead + flagCount) % kFlagCap];
        ++flagCount;
        e = {};
        e.issue = cyc;
        e.ready = cyc + kFmacLatency;
        noteEvent(e.ready);
        return &e;
    }

    // Flag entries of the current pair. In trace mode they go to the slots the block schedule assigned.
    VU_INLINE FlagEntry *upperFlag()
    {
        if (!compiled)
            return pushFlag();
        FlagEntry &e = tf[cp->upFlag];
        e = {};
        return &e;
    }

    VU_INLINE FlagEntry *lowerFlag()
    {
        if (!compiled)
            return pushFlag();
        FlagEntry &e = tf[cp->loFlag];
        e = {};
        return &e;
    }

    void queueVf(uint8_t reg, uint8_t lanes, const float value[4])
    {
        if (reg == 0u || lanes == 0u)
            return;
        if (vfCount >= kVfCap)
        {
            reportReserved(false, 0xFFFFFFF7u);
            return;
        }
        VfEntry &e = vfq[(vfHead + vfCount) % kVfCap];
        ++vfCount;
        e.ready = cyc + kFmacLatency; // every VF write has the FMAC/LSU latency of 4
        e.seq = ++seq;
        e.reg = reg;
        e.lanes = lanes;
        std::memcpy(e.value, value, 16);
        for (uint32_t c = 0; c < 4u; ++c)
            if (lanes & laneBit(c))
                vfLatest[reg][c] = e.seq;
        noteEvent(e.ready);
    }

    void queueVi(uint8_t reg, int32_t value, uint32_t latency)
    {
        if (reg == 0u)
            return;
        ++seq;
        const uint64_t ready = cyc + latency;
        if (viPendMask & (1u << reg))
            viGhostReady = std::max(viGhostReady, viPendReady[reg]);
        viPendMask = static_cast<uint16_t>(viPendMask | (1u << reg));
        viPendReady[reg] = ready;
        viPendValue[reg] = value;
        noteEvent(ready);
        if (viGhostReady > cyc)
            noteEvent(viGhostReady);
    }

    void queueAcc(uint8_t lanes, const float value[4])
    {
        if (lanes == 0u)
            return;
        ++seq;
        const uint64_t ready = cyc + kAccForwardLatency;
        for (uint32_t c = 0; c < 4u; ++c)
        {
            if (lanes & laneBit(c))
            {
                accPendReady[c] = ready;
                accPendValue[c] = value[c];
            }
        }
        accPendMask = static_cast<uint8_t>(accPendMask | kRev4[lanes]);
        noteEvent(ready);
    }

    VU_INLINE void queueStore(uint32_t address, const uint32_t words[4], uint8_t lanes)
    {
        if (compiled)
        {
            // Trace mode: the store reaches memory at t+1, before any later pair issues, so it is
            // written now, after the PATH1 transfer has been advanced to t (as at the t+1 commit).
            if (kickActive)
                catchUpKick(cyc);
            if (data && address + 16u <= dataSize)
            {
                uint32_t old[4];
                std::memcpy(old, data + address, 16);
                for (uint32_t c = 0; c < 4u; ++c)
                    if (lanes & laneBit(c))
                        old[c] = words[c];
                std::memcpy(data + address, old, 16);
            }
            return;
        }
        if (storeCount >= kStoreCap)
        {
            reportReserved(false, 0xFFFFFFFCu);
            return;
        }
        StoreEntry &e = stores[(storeHead + storeCount) % kStoreCap];
        ++storeCount;
        e.ready = cyc + 1u;
        e.address = address;
        e.lanes = lanes;
        std::memcpy(e.words, words, 16);
        noteEvent(e.ready);
    }

    VU_INLINE void queueQ(float value, uint32_t latency, uint32_t statusDi)
    {
        if (compiled)
        {
            Scalar &s = ts[cp->sSlot];
            s.value = normalizeResult(value);
            s.statusDi = statusDi & 0x30u;
            return;
        }
        fdiv.valid = true;
        fdiv.ready = cyc + latency;
        fdiv.value = normalizeResult(value);
        fdiv.statusDi = statusDi & 0x30u;
        noteEvent(fdiv.ready);
    }

    VU_INLINE void queueP(float value, uint32_t latency)
    {
        value = normalizeResult(value);
        if (compiled)
        {
            ts[cp->sSlot].value = value;
            return;
        }
        for (Scalar &e : efu)
        {
            if (!e.valid)
            {
                e.valid = true;
                e.ready = cyc + latency;
                e.value = value;
                efuResourceReady = cyc + (latency > 0u ? latency - 1u : 0u);
                noteEvent(e.ready);
                return;
            }
        }
        reportReserved(false, 0xFFFFFFF9u);
    }

    void queueFsset(uint32_t imm)
    {
        // In trace mode the queue holds no entries; the only same-cycle entry is this pair's upper one.
        if (compiled && cp->upFlag != kNoFlag)
            tf[cp->upFlag].wStatus = false;
        for (uint32_t k = 0; k < flagCount; ++k)
        {
            FlagEntry &e = flags[(flagHead + k) % kFlagCap];
            if (e.issue == cyc)
                e.wStatus = false;
        }
        FlagEntry *e = lowerFlag();
        if (!e)
        {
            reportReserved(false, 0xFFFFFFFEu);
            return;
        }
        e->status = imm & 0xFC0u;
        e->wSticky = true;
    }

    VU_INLINE void queueClip(uint32_t clipFlags)
    {
        workingClip = ((workingClip << 6) | (clipFlags & 0x3Fu)) & 0xFFFFFFu;
        FlagEntry *e = upperFlag();
        if (!e)
        {
            reportReserved(true, 0xFFFFFFFDu);
            return;
        }
        e->clip = workingClip;
        e->wClip = true;
    }

    void queueFcset(uint32_t value)
    {
        workingClip = value & 0xFFFFFFu;
        if (compiled && cp->upFlag != kNoFlag)
            tf[cp->upFlag].wClip = false;
        for (uint32_t k = 0; k < flagCount; ++k)
        {
            FlagEntry &e = flags[(flagHead + k) % kFlagCap];
            if (e.issue == cyc)
                e.wClip = false;
        }
        FlagEntry *e = lowerFlag();
        if (!e)
        {
            reportReserved(false, 0xFFFFFFFAu);
            return;
        }
        e->clip = workingClip;
        e->wClip = true;
    }

    // ---- commit (reference: commitReadyPipelines, same order) ----

    void commit()
    {
        uint64_t next = kNever;
        while (flagCount)
        {
            FlagEntry &e = flags[flagHead];
            if (e.ready > cyc)
            {
                next = std::min(next, e.ready);
                break;
            }
            if (e.wMac)
                mac = e.mac;
            if (e.wStatus)
            {
                const uint32_t current = e.status & 0xFu;
                status = (status & 0xFF0u) | current | ((current | e.extraSticky) << 6);
            }
            if (e.wSticky)
                status = (status & 0x03Fu) | (e.status & 0xFC0u);
            if (e.wClip)
                clip = e.clip;
            flagHead = (flagHead + 1u) % kFlagCap;
            --flagCount;
        }
        if (fdiv.valid)
        {
            if (fdiv.ready <= cyc)
            {
                q = fdiv.value;
                const uint32_t di = fdiv.statusDi & 0x30u;
                status = (status & 0xFCFu) | di | (di << 6);
                fdiv = {};
            }
            else
                next = std::min(next, fdiv.ready);
        }
        for (Scalar &e : efu)
        {
            if (!e.valid)
                continue;
            if (e.ready <= cyc)
            {
                p = e.value;
                e = {};
            }
            else
                next = std::min(next, e.ready);
        }
        while (storeCount)
        {
            StoreEntry &e = stores[storeHead];
            if (e.ready > cyc)
            {
                next = std::min(next, e.ready);
                break;
            }
            if (data && e.address + 16u <= dataSize)
            {
                uint32_t old[4];
                std::memcpy(old, data + e.address, 16);
                for (uint32_t c = 0; c < 4u; ++c)
                    if (e.lanes & laneBit(c))
                        old[c] = e.words[c];
                std::memcpy(data + e.address, old, 16);
            }
            storeHead = (storeHead + 1u) % kStoreCap;
            --storeCount;
        }
        while (vfCount)
        {
            VfEntry &e = vfq[vfHead];
            if (e.ready > cyc)
            {
                next = std::min(next, e.ready);
                break;
            }
            for (uint32_t c = 0; c < 4u; ++c)
                if ((e.lanes & laneBit(c)) && vfLatest[e.reg][c] == e.seq)
                    vf[e.reg][c] = e.value[c];
            vfHead = (vfHead + 1u) % kVfCap;
            --vfCount;
        }
        if (viPendMask)
        {
            uint32_t m = viPendMask;
            while (m)
            {
                const uint32_t reg = static_cast<uint32_t>(ctz32(m));
                m &= m - 1u;
                if (viPendReady[reg] <= cyc)
                {
                    vi[reg] = static_cast<int16_t>(viPendValue[reg]);
                    viPendMask = static_cast<uint16_t>(viPendMask & ~(1u << reg));
                }
                else
                    next = std::min(next, viPendReady[reg]);
            }
        }
        if (viGhostReady > cyc)
            next = std::min(next, viGhostReady);
        if (accPendMask)
        {
            for (uint32_t c = 0; c < 4u; ++c)
            {
                if (!(accPendMask & (1u << c)))
                    continue;
                if (accPendReady[c] <= cyc)
                {
                    acc[c] = accPendValue[c];
                    accPendMask = static_cast<uint8_t>(accPendMask & ~(1u << c));
                }
                else
                    next = std::min(next, accPendReady[c]);
            }
        }
        nextEvent = next;
    }

    static int ctz32(uint32_t v)
    {
#if defined(_MSC_VER) && !defined(__clang__)
        unsigned long index;
        _BitScanForward(&index, v);
        return static_cast<int>(index);
#else
        return __builtin_ctz(v);
#endif
    }

    bool pending() const
    {
        return flagCount || fdiv.valid || efu[0].valid || efu[1].valid || storeCount || vfCount || viPendMask ||
               viGhostReady > cyc || accPendMask || kickActive;
    }

    // ---- XGKICK (reference: startXgkick / progressXgkick / finishXgkick) ----

    void finishKick()
    {
        if (!kickActive)
            return;
        submitPath1Packet(gs, memory, kickPacket.data(), kickTotal);
        kickActive = false;
    }

    void progressKick()
    {
        if (!kickActive || !data || dataSize == 0u)
            return;
        ++kickCredit;
        while (kickActive && kickCredit >= 2u)
        {
            kickCredit -= 2u;
            if (kickCopied > kKickBuffer - 16u)
            {
                reportReserved(false, 0xFFFFFFFBu);
                kickActive = false;
                return;
            }
            const uint32_t off = kickCopied;
            const uint32_t src = (kickSource + off) % dataSize;
            if (src + 16u <= dataSize)
                std::memcpy(kickPacket.data() + off, data + src, 16u);
            else
                for (uint32_t i = 0; i < 16u; ++i)
                    kickPacket[off + i] = data[(kickSource + off + i) % dataSize];
            kickCopied += 16u;

            if (kickTagEnd == 0u)
            {
                uint64_t tagLo;
                std::memcpy(&tagLo, kickPacket.data() + off, 8);
                const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
                const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
                uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
                if (nreg == 0u)
                    nreg = 16u;
                uint64_t tagBytes = 16u;
                if (format == 0u)
                    tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
                else if (format == 1u)
                    tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
                else
                    tagBytes += static_cast<uint64_t>(nloop) * 16u;
                if (tagBytes > kKickBuffer - off)
                {
                    reportReserved(false, 0xFFFFFFFBu);
                    kickActive = false;
                    return;
                }
                kickTagEnd = off + static_cast<uint32_t>(tagBytes);
                kickEop = ((tagLo >> 15) & 1u) != 0u;
                if (kickEop)
                    kickTotal = kickTagEnd;
            }
            if (kickCopied >= kickTagEnd)
            {
                if (kickEop)
                    finishKick();
                else
                {
                    kickTagEnd = 0u;
                    kickEop = false;
                }
            }
        }
    }

    // The cycle at which progressKick will stop the unit on a malformed PATH1 packet (a tag larger
    // than the kick buffer), assuming VU memory does not change meanwhile; kNever if it will not.
    // `last` is the last cycle progressKick has run for. Used so a block is never entered (and is
    // left after an XGKICK) when the stop would fall inside it: the interpreter stops right there.
    uint64_t kickFailCycle(uint64_t last) const
    {
        if (!kickActive || !data || dataSize == 0u)
            return kNever;
        uint32_t off = kickCopied, tagEnd = kickTagEnd;
        bool eop = kickEop;
        uint64_t j = 0; // qwords copied from `last` on
        for (;;)
        {
            if (tagEnd != 0u)
            {
                if (eop)
                    return kNever;
                j += (tagEnd - off) / 16u;
                off = tagEnd;
                tagEnd = 0u;
            }
            if (off > kKickBuffer - 16u)
                break;
            uint64_t tagLo = 0;
            for (uint32_t i = 0; i < 8u; ++i)
                tagLo |= static_cast<uint64_t>(data[(kickSource + off + i) % dataSize]) << (8u * i);
            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;
            uint64_t tagBytes = 16u;
            if (format == 0u)
                tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
            else if (format == 1u)
                tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
            else
                tagBytes += static_cast<uint64_t>(nloop) * 16u;
            if (tagBytes > kKickBuffer - off)
                break;
            tagEnd = off + static_cast<uint32_t>(tagBytes);
            eop = ((tagLo >> 15) & 1u) != 0u;
            ++j; // the tag qword
            off += 16u;
            if (off >= tagEnd)
            {
                if (eop)
                    return kNever;
                tagEnd = 0u;
            }
        }
        // qword j is copied at cycle last + (2 - credit) + 2j
        return last + (2u - kickCredit) + 2u * j;
    }

    void startKick(uint32_t qwordAddress)
    {
        if (!vu1 || !data || dataSize < 16u)
            return;
        kickSource = (qwordAddress * 16u) % dataSize;
        kickTotal = kickCopied = kickTagEnd = 0u;
        kickEop = false;
        kickActive = true;
        kickCredit = 1u;
        kickSync = cyc;
        if (compiled)
            kickFailAt = kickFailCycle(cyc);
        if (instantKick)
        {
            // PS2X_VU1_FAST: transfer the whole packet now.
            while (kickActive)
            {
                kickCredit = 1u;
                progressKick();
            }
        }
    }

    // ---- time ----

    inline void advanceOne()
    {
        ++cyc;
        if (cyc >= nextEvent)
            commit();
        if (kickActive)
            progressKick();
    }

    void advanceTo(uint64_t target)
    {
        while (cyc < target)
        {
            if (kickActive)
            {
                advanceOne();
                continue;
            }
            uint64_t step = std::min(target, nextEvent);
            if (step <= cyc)
                step = cyc + 1u;
            cyc = step;
            if (cyc >= nextEvent)
                commit();
        }
    }

    void flush()
    {
        while (pending())
        {
            if (kickActive)
            {
                advanceOne();
                continue;
            }
            uint64_t step = nextEvent;
            if (step <= cyc)
                step = cyc + 1u;
            cyc = step;
            commit();
        }
    }

    VU_INLINE uint64_t readyCycle(const DPair &d)
    {
        uint64_t ready = cyc;
        for (uint32_t k = 0; k < d.nReads; ++k)
        {
            const uint8_t reg = d.readReg[k];
            uint8_t busy = static_cast<uint8_t>(vfBusy[reg] & d.readLanes[k]);
            while (busy)
            {
                const uint32_t c = 3u - static_cast<uint32_t>(ctz32(busy)); // lane bit -> component
                busy &= static_cast<uint8_t>(busy - 1u);
                const uint64_t r = vfReady[reg][c];
                if (r > cyc)
                    ready = std::max(ready, r);
                else
                    vfBusy[reg] = static_cast<uint8_t>(vfBusy[reg] & ~laneBit(c));
            }
        }
        uint32_t vb = viBusy & d.viRead;
        while (vb)
        {
            const uint32_t reg = static_cast<uint32_t>(ctz32(vb));
            vb &= vb - 1u;
            if (viReady[reg] > cyc)
                ready = std::max(ready, viReady[reg]);
            else
                viBusy = static_cast<uint16_t>(viBusy & ~(1u << reg));
        }
        if (accBusy & d.accRead)
        {
            for (uint32_t c = 0; c < 4u; ++c)
            {
                if (!(accBusy & d.accRead & laneBit(c)))
                    continue;
                if (accReady[c] > cyc)
                    ready = std::max(ready, accReady[c]);
                else
                    accBusy = static_cast<uint8_t>(accBusy & ~laneBit(c));
            }
        }
        switch (d.lowerPipe)
        {
        case PipeFdiv:
            if (fdiv.valid)
                ready = std::max(ready, fdiv.ready);
            break;
        case PipeEfu:
            ready = std::max(ready, efuResourceReady);
            if (d.waitP)
            {
                for (const Scalar &e : efu)
                    if (e.valid)
                        ready = std::max(ready, e.ready);
            }
            break;
        case PipeXgkick:
            if (kickActive)
                ready = std::max(ready, cyc + 1u);
            break;
        default:
            break;
        }
        return ready;
    }

    // ---- upper ----

    // Pending results of the pair, queued after the lower instruction ran on pre-pair state.
    alignas(16) float upRes[4]{};
    alignas(16) float loRes[4]{};
    float *upOut = upRes; // where the results go (trace slots in trace mode)
    float *loOut = loRes;
    int32_t viNew = 0;

    template <int UK = -1, int AR = -1, int O2 = -1>
    VU_INLINE void execUpper(const DPair &d)
    {
        const uint8_t arith = AR >= 0 ? static_cast<uint8_t>(AR) : d.uArith;
        const uint8_t op2 = O2 >= 0 ? static_cast<uint8_t>(O2) : d.uOp2;
        switch (UK >= 0 ? static_cast<uint8_t>(UK) : d.uKind)
        {
        case UK_NOP:
            return;
        case UK_FMAC:
            execFmac<AR, O2>(d);
            return;
        case UK_MAXMIN:
        {
            if (g_vuMaxMinRaw) // raw-bit compare (see ps2_vu1_detail.h)
            {
                const __m128 rs = _mm_load_ps(vf[d.uFs]);
                __m128 rt;
                if (op2 == OP2_BC)
                    rt = _mm_set1_ps(vf[d.uFt][d.uBc]);
                else if (op2 == OP2_I)
                    rt = _mm_set1_ps(iReg);
                else
                    rt = _mm_load_ps(vf[d.uFt]);
                writeUpper(d, arith == AR_MAX ? vuMaxRawPs(rs, rt) : vuMinRawPs(rs, rt));
                return;
            }
            const __m128 vs = normPs(_mm_load_ps(vf[d.uFs]));
            __m128 t;
            if (op2 == OP2_BC)
                t = _mm_set1_ps(normalizeOperand(vf[d.uFt][d.uBc]));
            else if (op2 == OP2_I)
                t = _mm_set1_ps(normalizeOperand(iReg));
            else
                t = normPs(_mm_load_ps(vf[d.uFt]));
            const __m128 r = arith == AR_MAX ? _mm_max_ps(vs, t) : _mm_min_ps(vs, t);
            writeUpper(d, r);
            return;
        }
        case UK_ITOF:
        {
            __m128 r = _mm_cvtepi32_ps(_mm_load_si128(reinterpret_cast<const __m128i *>(vf[d.uFs])));
            if (d.uScale)
                r = _mm_div_ps(r, _mm_set1_ps(static_cast<float>(1u << d.uScale)));
            writeUpper(d, r);
            return;
        }
        case UK_FTOI:
        {
            alignas(16) float vs[4];
            _mm_store_ps(vs, normPs(_mm_load_ps(vf[d.uFs])));
            const float scale = static_cast<float>(1u << d.uScale);
            alignas(16) int32_t out[4];
            for (uint32_t c = 0; c < 4u; ++c)
                out[c] = vuFloatToInt(vs[c], scale);
            writeUpper(d, _mm_castsi128_ps(_mm_load_si128(reinterpret_cast<const __m128i *>(out))));
            return;
        }
        case UK_ABS:
        {
            const __m128 r = _mm_and_ps(normPs(_mm_load_ps(vf[d.uFs])), _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)));
            writeUpper(d, r);
            return;
        }
        case UK_CLIP:
        {
            uint32_t wBits;
            std::memcpy(&wBits, &vf[d.uFt][3], 4);
            const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
            auto exceeds = [limit](float value, uint32_t signMask)
            {
                uint32_t bits;
                std::memcpy(&bits, &value, 4);
                bits ^= signMask;
                int32_t ordered;
                std::memcpy(&ordered, &bits, 4);
                return ordered > limit;
            };
            uint32_t f = 0u;
            const float *s = vf[d.uFs];
            if (exceeds(s[0], 0u)) f |= 0x01u;
            if (exceeds(s[0], 0x80000000u)) f |= 0x02u;
            if (exceeds(s[1], 0u)) f |= 0x04u;
            if (exceeds(s[1], 0x80000000u)) f |= 0x08u;
            if (exceeds(s[2], 0u)) f |= 0x10u;
            if (exceeds(s[2], 0x80000000u)) f |= 0x20u;
            queueClip(f);
            return;
        }
        default:
            return;
        }
    }

    // applyDest to fd/ft. Register 0 is written in place (the lower of the same pair can see it, and the
    // end of the pair restores it), anything else is queued after the lower instruction.
    inline void writeUpper(const DPair &d, __m128 r)
    {
        if (d.uTargetReg == 0u)
        {
            alignas(16) float tmp[4];
            _mm_store_ps(tmp, r);
            for (uint32_t c = 0; c < 4u; ++c)
                if (d.uDest & laneBit(c))
                    vf[0][c] = tmp[c];
        }
        else
            _mm_store_ps(upOut, r);
    }

    static inline __m128 shufYZXW(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1)); } // [1,2,0,3]
    static inline __m128 shufZXYW(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2)); } // [2,0,1,3]

    template <int AR = -1, int O2 = -1>
    VU_INLINE_FMAC void execFmac(const DPair &d)
    {
        execFmacBody<AR, O2>(d);
    }

    // Inline part of execFmac (the AOT code calls it directly so it is always inlined there); the rare
    // exact-flags path is out of line.
    template <int AR = -1, int O2 = -1>
    VU_INLINE void execFmacBody(const DPair &d)
    {
        const uint8_t arith = AR >= 0 ? static_cast<uint8_t>(AR) : d.uArith;
        const uint8_t op2 = O2 >= 0 ? static_cast<uint8_t>(O2) : d.uOp2;
        const __m128 vs = normPs(_mm_load_ps(vf[d.uFs]));
        __m128 t;
        switch (op2)
        {
        case OP2_BC: t = _mm_set1_ps(normalizeOperand(vf[d.uFt][d.uBc])); break;
        case OP2_Q: t = _mm_set1_ps(normalizeOperand(q)); break;
        case OP2_I: t = _mm_set1_ps(normalizeOperand(iReg)); break;
        default: t = normPs(_mm_load_ps(vf[d.uFt])); break;
        }
        __m128 a = _mm_setzero_ps();
        const bool usesAcc = arith == AR_MADD || arith == AR_MSUB || arith == AR_OPMSUB;
        if (usesAcc)
            a = normPs(_mm_load_ps(acc));

        __m128 left = vs, right = t;
        if (arith == AR_OPMSUB || arith == AR_OPMULA)
        {
            left = shufYZXW(vs);
            right = shufZXYW(t);
        }

        // Float result: one rounding per operation, as the scalar reference (no contraction).
        __m128 r;
        switch (arith)
        {
        case AR_ADD: r = _mm_add_ps(vs, t); break;
        case AR_SUB: r = _mm_sub_ps(vs, t); break;
        case AR_MUL: r = _mm_mul_ps(vs, t); break;
        case AR_MADD: r = _mm_add_ps(a, _mm_mul_ps(vs, t)); break;
        case AR_MSUB: r = _mm_sub_ps(a, _mm_mul_ps(vs, t)); break;
        case AR_OPMSUB: r = _mm_sub_ps(a, _mm_mul_ps(left, right)); break;
        default: r = _mm_mul_ps(left, right); break; // OPMULA
        }
        const bool cross = arith == AR_OPMSUB || arith == AR_OPMULA;
        if (cross)
            r = _mm_castsi128_ps(_mm_and_si128(_mm_castps_si128(r), _mm_set_epi32(0, -1, -1, -1)));

        const uint32_t destC = d.uDestC;

        // Fast path. With round-toward-zero, a float result whose biased exponent e is in [2, 253]
        // proves the exact result has the same sign, is non-zero, and is inside [FLT_MIN, FLT_MAX]:
        //  - one rounding (ADD/SUB/MUL/OPMULA x,y,z): |exact| >= |float| and < the next float up;
        //  - product-sum: additionally the float product's own rounding error (< 2^(ep-150)) must be
        //    below |result|/16, i.e. ep <= e + 19, and the product must not have overflowed (ep <= 253).
        // The product sticky flags reduce to its sign when the float product's exponent is in [2, 253].
        // Then MAC = sign bits only, and the reference's double-precision path cannot differ.
        {
            const __m128i expMask = _mm_set1_epi32(0x7F800000);
            const __m128i re = _mm_srli_epi32(_mm_and_si128(_mm_castps_si128(r), expMask), 23);
            const __m128i lo = _mm_set1_epi32(1), hi = _mm_set1_epi32(254);
            __m128i ok = _mm_and_si128(_mm_cmpgt_epi32(re, lo), _mm_cmplt_epi32(re, hi));
            __m128 prod = _mm_setzero_ps();
            if (d.uProduct)
            {
                prod = _mm_mul_ps(left, right);
                const __m128i pe = _mm_srli_epi32(_mm_and_si128(_mm_castps_si128(prod), expMask), 23);
                ok = _mm_and_si128(ok, _mm_and_si128(_mm_cmpgt_epi32(pe, lo), _mm_cmplt_epi32(pe, hi)));
                ok = _mm_andnot_si128(_mm_cmpgt_epi32(pe, _mm_add_epi32(re, _mm_set1_epi32(19))), ok);
            }
            const uint32_t okMask = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(ok)));
            if ((okMask & destC) == destC)
            {
                const uint32_t sc = static_cast<uint32_t>(_mm_movemask_ps(r)) & destC;
                if (d.uDest != 0u)
                {
                    FlagEntry *e = upperFlag();
                    if (!e)
                        reportReserved(true, 0xFFFFFFFFu);
                    else
                    {
                        e->mac = static_cast<uint32_t>(kRev4[sc]) << 4;
                        e->status = sc ? 2u : 0u;
                        e->extraSticky = (d.uProduct && (static_cast<uint32_t>(_mm_movemask_ps(prod)) & destC)) ? 2u : 0u;
                        e->wMac = true;
                        e->wStatus = true;
                    }
                }
                if (d.uToAcc)
                    _mm_store_ps(upOut, r);
                else
                    writeUpper(d, r);
                return;
            }
        }

        fmacExact<AR>(d, left, right, a, r);
    }

    template <int AR = -1>
    VU_NOINLINE void fmacExact(const DPair &d, __m128 left, __m128 right, __m128 a, __m128 r)
    {
        const uint8_t arith = AR >= 0 ? static_cast<uint8_t>(AR) : d.uArith;
        const bool cross = arith == AR_OPMSUB || arith == AR_OPMULA;
        const uint32_t destC = d.uDestC;
        ExactFlags ef{};
        uint32_t extraSticky = 0u;

        if constexpr (kLongDoubleIsDouble)
        {
            const __m128d slo = _mm_cvtps_pd(left), shi = _mm_cvtps_pd(_mm_movehl_ps(left, left));
            const __m128d tlo = _mm_cvtps_pd(right), thi = _mm_cvtps_pd(_mm_movehl_ps(right, right));
            __m128d elo, ehi;
            switch (arith)
            {
            case AR_ADD: elo = _mm_add_pd(slo, tlo); ehi = _mm_add_pd(shi, thi); break;
            case AR_SUB: elo = _mm_sub_pd(slo, tlo); ehi = _mm_sub_pd(shi, thi); break;
            case AR_MADD:
            case AR_MSUB:
            case AR_OPMSUB:
            {
                const __m128d alo = _mm_cvtps_pd(a), ahi = _mm_cvtps_pd(_mm_movehl_ps(a, a));
                const __m128d plo = _mm_mul_pd(slo, tlo), phi = _mm_mul_pd(shi, thi);
                if (arith == AR_MADD)
                {
                    elo = _mm_add_pd(alo, plo);
                    ehi = _mm_add_pd(ahi, phi);
                }
                else
                {
                    elo = _mm_sub_pd(alo, plo);
                    ehi = _mm_sub_pd(ahi, phi);
                }
                // calculateFmacProductSticky: flags of each exact product, OPMSUB's w included.
                const ExactFlags pf = exactFlags(plo, phi);
                const uint32_t z = (pf.zero | pf.under) & destC, s = pf.sign & destC, u = pf.under & destC, o = pf.over & destC;
                extraSticky = statusFromFlags(z, s, u, o);
                break;
            }
            default: elo = _mm_mul_pd(slo, tlo); ehi = _mm_mul_pd(shi, thi); break;
            }
            if (cross)
                ehi = _mm_unpacklo_pd(ehi, _mm_setzero_pd()); // w of OPMSUB/OPMULA is exactly 0
            ef = exactFlags(elo, ehi);
        }
        else
        {
            alignas(16) float l[4], rr[4], aa[4];
            _mm_store_ps(l, left);
            _mm_store_ps(rr, right);
            _mm_store_ps(aa, a);
            for (uint32_t c = 0; c < 4u; ++c)
            {
                long double e;
                const long double pl = static_cast<long double>(l[c]) * static_cast<long double>(rr[c]);
                switch (arith)
                {
                case AR_ADD: e = static_cast<long double>(l[c]) + static_cast<long double>(rr[c]); break;
                case AR_SUB: e = static_cast<long double>(l[c]) - static_cast<long double>(rr[c]); break;
                case AR_MADD: e = static_cast<long double>(aa[c]) + pl; break;
                case AR_MSUB:
                case AR_OPMSUB: e = static_cast<long double>(aa[c]) - pl; break;
                default: e = pl; break;
                }
                if (cross && c == 3u)
                    e = 0.0L;
                const long double mag = std::fabs(e);
                const uint32_t bit = 1u << c;
                if (std::signbit(e)) ef.sign |= bit;
                if (mag == 0.0L) ef.zero |= bit;
                else if (mag > static_cast<long double>(std::numeric_limits<float>::max())) ef.over |= bit;
                else if (mag < static_cast<long double>(std::numeric_limits<float>::min())) ef.under |= bit;
                if (d.uProduct && (destC & bit))
                {
                    const long double pm = std::fabs(pl);
                    uint32_t f = std::signbit(pl) ? 2u : 0u;
                    if (pm == 0.0L) f |= 1u;
                    else if (pm > static_cast<long double>(std::numeric_limits<float>::max())) f |= 8u;
                    else if (pm < static_cast<long double>(std::numeric_limits<float>::min())) f |= 5u;
                    extraSticky |= f;
                }
            }
        }

        const uint32_t zc = (ef.zero | ef.under) & destC;
        const uint32_t sc = ef.sign & destC;
        const uint32_t uc = ef.under & destC;
        const uint32_t oc = ef.over & destC;
        if ((zc | oc) != 0u)
            r = patchFmacLanes(r, zc, oc, ef.sign);

        if (d.uDest != 0u)
        {
            FlagEntry *e = upperFlag();
            if (!e)
                reportReserved(true, 0xFFFFFFFFu);
            else
            {
                e->mac = kRev4[zc] | (static_cast<uint32_t>(kRev4[sc]) << 4) | (static_cast<uint32_t>(kRev4[uc]) << 8) |
                         (static_cast<uint32_t>(kRev4[oc]) << 12);
                e->status = statusFromFlags(zc, sc, uc, oc);
                e->extraSticky = extraSticky;
                e->wMac = true;
                e->wStatus = true;
            }
        }

        if (d.uToAcc)
            _mm_store_ps(upOut, r);
        else
            writeUpper(d, r);
    }

    // ---- lower ----

    int32_t readBranchVi(uint8_t reg) const
    {
        if (reg == 0u)
            return 0;
        if (viBackupValid && viBackupReg == reg)
            return viBackupValue;
        return vi[reg];
    }

    inline uint32_t qaddr(int32_t qword) const { return (static_cast<uint32_t>(qword) * 16u) & (dataSize - 1u); }

    void branch(uint32_t target)
    {
        st->branchPending = true;
        st->branchTarget = target;
        st->branchDelay = 1;
    }

    VU_INLINE void storeVf(uint32_t addr, uint8_t reg, uint8_t lanes)
    {
        if (addr + 16u <= dataSize)
        {
            uint32_t words[4];
            std::memcpy(words, vf[reg], 16);
            queueStore(addr, words, lanes);
        }
    }

    VU_INLINE void storeVi(uint32_t addr, int32_t value, uint8_t lanes)
    {
        if (addr + 16u <= dataSize)
        {
            const uint32_t v = static_cast<uint32_t>(static_cast<uint16_t>(value & 0xFFFF));
            const uint32_t words[4] = {v, v, v, v};
            queueStore(addr, words, lanes);
        }
    }

    VU_INLINE void loadVf(uint32_t addr)
    {
        if (addr + 16u <= dataSize)
            std::memcpy(loOut, data + addr, 16);
    }

    VU_INLINE void splat(uint32_t bits)
    {
        float f;
        std::memcpy(&f, &bits, 4);
        loOut[0] = loOut[1] = loOut[2] = loOut[3] = f;
    }

    template <int LK = -1>
    VU_INLINE void execLower(const DPair &d)
    {
        const uint32_t pc = st->pc;
        const uint32_t mask = pcMask();
        switch (LK >= 0 ? static_cast<uint8_t>(LK) : d.lKind)
        {
        case LK_NOP: return;
        case LK_LQ: loadVf(qaddr(vi[d.lIs] + d.lImm)); return;
        case LK_SQ: storeVf(qaddr(vi[d.lIt] + d.lImm), d.lFs, d.lDest); return;
        case LK_ILW:
        {
            const uint32_t addr = qaddr(vi[d.lIs] + d.lImm);
            if (addr + 16u <= dataSize)
            {
                uint32_t v;
                std::memcpy(&v, data + addr + d.lComp * 4u, 4);
                viNew = static_cast<int16_t>(v & 0xFFFFu);
            }
            return;
        }
        case LK_ISW: storeVi(qaddr(vi[d.lIs] + d.lImm), vi[d.lIt], d.lDest); return;
        case LK_IADDIU: viNew = static_cast<int16_t>(vi[d.lIs] + d.lImm); return;
        case LK_ISUBIU: viNew = static_cast<int16_t>(vi[d.lIs] - d.lImm); return;
        case LK_FCEQ: viNew = ((clip & 0xFFFFFFu) == d.lImmU) ? 1 : 0; return;
        case LK_FCSET: queueFcset(d.lImmU); return;
        case LK_FCAND: viNew = ((clip & d.lImmU) != 0u) ? 1 : 0; return;
        case LK_FCOR: viNew = ((clip | d.lImmU) == 0xFFFFFFu) ? 1 : 0; return;
        case LK_FSEQ: viNew = ((status & 0xFFFu) == d.lImmU) ? 1 : 0; return;
        case LK_FSSET: queueFsset(d.lImmU); return;
        case LK_FSAND: viNew = static_cast<int32_t>((status & 0xFFFu) & d.lImmU); return;
        case LK_FSOR: viNew = static_cast<int32_t>((status & 0xFFFu) | d.lImmU); return;
        case LK_FMEQ: viNew = ((mac & 0xFFFFu) == static_cast<uint32_t>(static_cast<uint16_t>(vi[d.lIs]))) ? 1 : 0; return;
        case LK_FMAND: viNew = static_cast<int32_t>(mac & static_cast<uint32_t>(static_cast<uint16_t>(vi[d.lIs]))); return;
        case LK_FMOR: viNew = static_cast<int32_t>(mac | static_cast<uint32_t>(static_cast<uint16_t>(vi[d.lIs]))); return;
        case LK_FCGET: viNew = static_cast<int32_t>(clip & 0x0FFFu); return;
        case LK_B: branch((pc + 8u + static_cast<uint32_t>(d.lImm * 8)) & mask); return;
        case LK_BAL:
            viNew = static_cast<int32_t>((pc + 16u) / 8u);
            branch((pc + 8u + static_cast<uint32_t>(d.lImm * 8)) & mask);
            return;
        case LK_JR: branch((static_cast<uint32_t>(static_cast<uint16_t>(readBranchVi(d.lIs))) * 8u) & mask); return;
        case LK_JALR:
        {
            const uint32_t target = (static_cast<uint32_t>(static_cast<uint16_t>(readBranchVi(d.lIs))) * 8u) & mask;
            viNew = static_cast<int32_t>((pc + 16u) / 8u);
            branch(target);
            return;
        }
        case LK_IBEQ:
        case LK_IBNE:
        case LK_IBLTZ:
        case LK_IBGTZ:
        case LK_IBLEZ:
        case LK_IBGEZ:
        {
            const int16_t s = static_cast<int16_t>(readBranchVi(d.lIs));
            bool take = false;
            switch (d.lKind)
            {
            case LK_IBEQ: take = s == static_cast<int16_t>(readBranchVi(d.lIt)); break;
            case LK_IBNE: take = s != static_cast<int16_t>(readBranchVi(d.lIt)); break;
            case LK_IBLTZ: take = s < 0; break;
            case LK_IBGTZ: take = s > 0; break;
            case LK_IBLEZ: take = s <= 0; break;
            default: take = s >= 0; break;
            }
            if (take)
                branch((pc + 8u + static_cast<uint32_t>(d.lImm * 8)) & mask);
            return;
        }
        case LK_IADD: viNew = static_cast<int16_t>(vi[d.lIs] + vi[d.lIt]); return;
        case LK_ISUB: viNew = static_cast<int16_t>(vi[d.lIs] - vi[d.lIt]); return;
        case LK_IADDI: viNew = static_cast<int16_t>(vi[d.lIs] + d.lImm); return;
        case LK_IAND: viNew = vi[d.lIs] & vi[d.lIt]; return;
        case LK_IOR: viNew = vi[d.lIs] | vi[d.lIt]; return;
        case LK_MOVE: std::memcpy(loOut, vf[d.lFs], 16); return;
        case LK_MR32:
            loOut[0] = vf[d.lFs][1];
            loOut[1] = vf[d.lFs][2];
            loOut[2] = vf[d.lFs][3];
            loOut[3] = vf[d.lFs][0];
            return;
        case LK_LQI:
            loadVf(qaddr(static_cast<uint16_t>(vi[d.lIs])));
            if (d.lIs)
                viNew = static_cast<int16_t>(vi[d.lIs] + 1);
            return;
        case LK_SQI:
            storeVf(qaddr(static_cast<uint16_t>(vi[d.lIt])), d.lFs, d.lDest);
            if (d.lIt)
                viNew = static_cast<int16_t>(vi[d.lIt] + 1);
            return;
        case LK_LQD:
        {
            int32_t v = vi[d.lIs];
            if (d.lIs)
            {
                v = static_cast<int16_t>(v - 1);
                viNew = v;
            }
            loadVf(qaddr(static_cast<uint16_t>(v)));
            return;
        }
        case LK_SQD:
        {
            int32_t v = vi[d.lIt];
            if (d.lIt)
            {
                v = static_cast<int16_t>(v - 1);
                viNew = v;
            }
            storeVf(qaddr(static_cast<uint16_t>(v)), d.lFs, d.lDest);
            return;
        }
        case LK_DIV:
        {
            const float num = normalizeOperand(vf[d.lFs][(d.lower >> 21) & 3u]);
            const float den = normalizeOperand(vf[d.lFt][(d.lower >> 23) & 3u]);
            uint32_t di = 0u;
            float result;
            if (den == 0.0f)
            {
                di = num == 0.0f ? 0x10u : 0x20u;
                result = std::signbit(num) != std::signbit(den) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            }
            else
                result = num / den;
            queueQ(normalizeResult(result), 7u, di);
            return;
        }
        case LK_SQRT:
        {
            const float val = normalizeOperand(vf[d.lFt][(d.lower >> 23) & 3u]);
            queueQ(std::sqrt(std::fabs(val)), 7u, val < 0.0f ? 0x10u : 0u);
            return;
        }
        case LK_RSQRT:
        {
            const float num = normalizeOperand(vf[d.lFs][(d.lower >> 21) & 3u]);
            const float rad = normalizeOperand(vf[d.lFt][(d.lower >> 23) & 3u]);
            const float den = std::sqrt(std::fabs(rad));
            uint32_t di = rad < 0.0f ? 0x10u : 0u;
            float result;
            if (den != 0.0f)
                result = num / den;
            else
            {
                di = num == 0.0f ? 0x10u : 0x20u;
                result = std::signbit(num) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            }
            queueQ(normalizeResult(result), 13u, di);
            return;
        }
        case LK_WAITQ: return;
        case LK_MTIR:
        {
            uint32_t bits;
            std::memcpy(&bits, &vf[d.lFs][d.lComp], 4);
            viNew = static_cast<int16_t>(bits & 0xFFFFu);
            return;
        }
        case LK_MFIR: splat(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(vi[d.lIs] & 0xFFFF)))); return;
        case LK_ILWR:
        {
            const uint32_t addr = qaddr(static_cast<uint16_t>(vi[d.lIs]));
            if (addr + 16u <= dataSize)
            {
                uint32_t v;
                std::memcpy(&v, data + addr + d.lComp * 4u, 4);
                viNew = static_cast<int16_t>(v & 0xFFFFu);
            }
            return;
        }
        case LK_ISWR: storeVi(qaddr(static_cast<uint16_t>(vi[d.lIs])), vi[d.lIt], d.lDest); return;
        case LK_RNEXT:
        {
            const uint32_t x = (rReg >> 4) & 1u, y = (rReg >> 22) & 1u;
            rReg = ((rReg << 1) ^ x ^ y) & 0x007FFFFFu;
            rReg |= 0x3F800000u;
            splat(rReg);
            return;
        }
        case LK_RGET: splat(rReg); return;
        case LK_RINIT:
        case LK_RXOR:
        {
            uint32_t bits;
            std::memcpy(&bits, &vf[d.lFs][d.lComp], 4);
            rReg = d.lKind == LK_RINIT ? (0x3F800000u | (bits & 0x007FFFFFu)) : (0x3F800000u | ((rReg ^ bits) & 0x007FFFFFu));
            return;
        }
        case LK_MFP:
            loOut[0] = loOut[1] = loOut[2] = loOut[3] = p;
            return;
        case LK_XTOP: viNew = static_cast<int32_t>(st->top & 0x3FFu); return;
        case LK_XITOP: viNew = static_cast<int32_t>(st->itop & 0x3FFu); return;
        case LK_XGKICK: startKick(static_cast<uint32_t>(static_cast<uint16_t>(vi[d.lIs]))); return;
        case LK_ESADD:
        case LK_ERSADD:
        case LK_ELENG:
        case LK_ERLENG:
        {
            const float x = normalizeOperand(vf[d.lFs][0]);
            const float y = normalizeOperand(vf[d.lFs][1]);
            const float z = normalizeOperand(vf[d.lFs][2]);
            const float sum = x * x + y * y + z * z;
            switch (d.lKind)
            {
            case LK_ESADD: queueP(sum, 11u); break;
            case LK_ERSADD: queueP(sum != 0.0f ? 1.0f / sum : sum, 18u); break;
            case LK_ELENG: queueP(std::sqrt(sum), 18u); break;
            default:
            {
                const float len = std::sqrt(sum);
                queueP(len != 0.0f ? 1.0f / len : len, 24u);
                break;
            }
            }
            return;
        }
        case LK_EATANXY:
        case LK_EATANXZ:
        {
            const float x = normalizeOperand(vf[d.lFs][0]);
            const float o = normalizeOperand(vf[d.lFs][d.lKind == LK_EATANXY ? 1 : 2]);
            queueP(x != 0.0f ? vuEatan(o / x) : 0.0f, 54u);
            return;
        }
        case LK_ESUM:
        {
            float sum = 0.0f;
            for (uint32_t c = 0; c < 4u; ++c)
                sum += normalizeOperand(vf[d.lFs][c]);
            queueP(sum, 12u);
            return;
        }
        case LK_ERSQRT:
        {
            float r = normalizeOperand(vf[d.lFs][d.lComp]);
            if (r >= 0.0f)
            {
                r = std::sqrt(r);
                if (r != 0.0f)
                    r = 1.0f / r;
            }
            queueP(r, 18u);
            return;
        }
        case LK_ESQRT:
        {
            const float v = normalizeOperand(vf[d.lFs][d.lComp]);
            queueP(v >= 0.0f ? std::sqrt(v) : v, 12u);
            return;
        }
        case LK_ESIN: queueP(vuEsin(normalizeOperand(vf[d.lFs][d.lComp])), 29u); return;
        case LK_ERCPR:
        {
            const float v = normalizeOperand(vf[d.lFs][d.lComp]);
            queueP(v != 0.0f ? 1.0f / v : v, 12u);
            return;
        }
        case LK_WAITP: return;
        case LK_EATAN: queueP(vuEatan(normalizeOperand(vf[d.lFs][d.lComp])), 54u); return;
        case LK_EEXP: queueP(vuEexp(normalizeOperand(vf[d.lFs][d.lComp])), 44u); return;
        default: return;
        }
    }

    // ---- trace engine ------------------------------------------------------------------------
    //
    // The pipeline timing of a straight-line run of pairs depends only on the code and on the timing
    // of what is still in flight when the run starts (ready cycles of queued flag/VF/VI/Q/P writes),
    // never on data, with one exception: an XGKICK stalls while the previous PATH1 transfer is still
    // going, and that transfer's length is read from the packet. So, per block (straight-line code up
    // to a branch and its delay slot, or to an E-bit and the pair after it) and per "key" (the in-flight
    // timing at entry, relative to the current cycle), the trace engine runs the interpreter's timing
    // model once at compile time and records the result as a flat op list:
    //   - TO_PAIR: execute one pair (the same execUpper/execLower as the interpreter), its results go
    //     to per-block slots instead of the pipeline queues;
    //   - TO_FLAG/Q/P/STORE/VF/VI/ACC: commit one slot, at the place in the sequence where the
    //     interpreter's commitReadyPipelines would (same cycle, same order, VF lanes already filtered
    //     by "latest write wins");
    //   - TO_KICKCHECK: before a pair whose XGKICK could stall on a running transfer: catch the transfer
    //     up and, if it is still running, leave the block there and let the interpreter stall;
    //   - TO_END: put whatever is still in flight back into the interpreter's queues.
    // PATH1 progress (one qword per two cycles) is applied lazily, before any store reaches VU memory
    // and whenever the block is left, so the packet reads the same memory as in the interpreter.
    // The block is not entered when its cycle count would cross the budget, when the key has
    // pending stores/ACC writes, on unaligned PCs, inside a delay slot, or after an E-bit; the
    // interpreter then runs one pair. Blocks are checked against the code words they were built from
    // once per run(), so microcode uploads need no explicit invalidation.

    bool compiled = false;
    const TPair *cp = nullptr;
    uint64_t kickSync = 0; // last cycle the PATH1 transfer has been advanced to (trace mode)
    uint64_t kickFailAt = kNever; // kickFailCycle() of the transfer the last XGKICK started (trace mode)
    uint32_t runGen = 0;
    uint64_t useCounter = 0;
    uint32_t curCodeSize = 0;
    const uint8_t *curCode = nullptr;
    uint64_t curBudgetEnd = 0;
    TExit *lastExit = nullptr; // the TO_END exit the engine just left through (links the next block)
    std::vector<TPcSlot> tcache;
    bool aotMode = false;                    // PS2X_VU1_ENGINE=aot for the current run()
    uint64_t aotPairs = 0, tracePairs = 0;   // pairs run by AOT code / by trace op lists (this run())
    uint32_t aotBound = 0, aotMissed = 0;    // variants compiled this run(): with / without AOT code

    static constexpr uint32_t kVSlots = kMaxBlockPairs * 2u + kVfCap;
    alignas(16) float tv[kVSlots][4]{};
    FlagEntry tf[kMaxBlockPairs * 2u + kFlagCap]{};
    int32_t ti[kMaxBlockPairs + 16u]{};
    StoreEntry tst[kMaxBlockPairs]{};
    Scalar ts[kMaxBlockPairs + 3u]{};

    // ---- execUpper/execLower specialised per instruction (one indirect call each per pair) ----

    template <int UK, int AR, int O2>
    static void upFn(Impl &im, const DPair &d) { im.execUpper<UK, AR, O2>(d); }
    template <int LK>
    static void loFn(Impl &im, const DPair &d) { im.execLower<LK>(d); }
    static void loImm(Impl &im, const DPair &d)
    {
        float imm;
        std::memcpy(&imm, &d.lower, 4);
        im.iReg = normalizeOperand(imm);
    }

    template <int UK, int AR>
    static ExecFn upFnOp2(uint8_t op2)
    {
        switch (op2)
        {
        case OP2_BC: return &upFn<UK, AR, OP2_BC>;
        case OP2_Q: return &upFn<UK, AR, OP2_Q>;
        case OP2_I: return &upFn<UK, AR, OP2_I>;
        default: return &upFn<UK, AR, OP2_VEC>;
        }
    }

    static ExecFn upperFnFor(const DPair &d)
    {
        switch (d.uKind)
        {
        case UK_FMAC:
            switch (d.uArith)
            {
            case AR_ADD: return upFnOp2<UK_FMAC, AR_ADD>(d.uOp2);
            case AR_SUB: return upFnOp2<UK_FMAC, AR_SUB>(d.uOp2);
            case AR_MUL: return upFnOp2<UK_FMAC, AR_MUL>(d.uOp2);
            case AR_MADD: return upFnOp2<UK_FMAC, AR_MADD>(d.uOp2);
            case AR_MSUB: return upFnOp2<UK_FMAC, AR_MSUB>(d.uOp2);
            case AR_OPMSUB: return upFnOp2<UK_FMAC, AR_OPMSUB>(d.uOp2);
            case AR_OPMULA: return upFnOp2<UK_FMAC, AR_OPMULA>(d.uOp2);
            default: return &upFn<-1, -1, -1>;
            }
        case UK_MAXMIN:
            return d.uArith == AR_MAX ? upFnOp2<UK_MAXMIN, AR_MAX>(d.uOp2) : upFnOp2<UK_MAXMIN, AR_MIN>(d.uOp2);
        case UK_NOP: return &upFn<UK_NOP, -1, -1>;
        case UK_ITOF: return &upFn<UK_ITOF, -1, -1>;
        case UK_FTOI: return &upFn<UK_FTOI, -1, -1>;
        case UK_ABS: return &upFn<UK_ABS, -1, -1>;
        case UK_CLIP: return &upFn<UK_CLIP, -1, -1>;
        default: return &upFn<-1, -1, -1>;
        }
    }

    template <size_t... I>
    static ExecFn lowerFnFor(uint8_t kind, std::index_sequence<I...>)
    {
        static const ExecFn table[] = {&loFn<static_cast<int>(I)>...};
        return kind < sizeof...(I) ? table[kind] : &loFn<-1>;
    }

    VU_INLINE void applyFlag(const FlagEntry &e)
    {
        if (e.wMac)
            mac = e.mac;
        if (e.wStatus)
        {
            const uint32_t current = e.status & 0xFu;
            status = (status & 0xFF0u) | current | ((current | e.extraSticky) << 6);
        }
        if (e.wSticky)
            status = (status & 0x03Fu) | (e.status & 0xFC0u);
        if (e.wClip)
            clip = e.clip;
    }

    VU_INLINE void runGroup(const TVariant &v, const TGroup &g, uint64_t base)
    {
        for (uint32_t i = 0; i < g.fN; ++i)
            applyFlag(tf[g.fBegin + i]);
        if (g.qSlot != kNoSlot)
        {
            const Scalar &e = ts[g.qSlot];
            q = e.value;
            const uint32_t di = e.statusDi & 0x30u;
            status = (status & 0xFCFu) | di | (di << 6);
        }
        const TCommit *c = v.commits.data() + g.cBegin;
        for (uint32_t i = 0; i < g.pN; ++i, ++c)
            p = ts[c->slot].value;
        for (uint32_t i = 0; i < g.stN; ++i, ++c)
        {
            const StoreEntry &e = tst[c->slot];
            if (!e.ready)
                continue;
            if (kickActive)
                catchUpKick(base + c->aux - 1u);
            if (data && e.address + 16u <= dataSize)
            {
                uint32_t old[4];
                std::memcpy(old, data + e.address, 16);
                for (uint32_t k = 0; k < 4u; ++k)
                    if (e.lanes & laneBit(k))
                        old[k] = e.words[k];
                std::memcpy(data + e.address, old, 16);
            }
        }
        for (uint32_t i = 0; i < g.vfN; ++i, ++c)
        {
            const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[c->mask]));
            const __m128 nv = _mm_load_ps(tv[c->slot]);
            const __m128 ov = _mm_load_ps(vf[c->reg]);
            _mm_store_ps(vf[c->reg], _mm_or_ps(_mm_and_ps(m, nv), _mm_andnot_ps(m, ov)));
        }
        for (uint32_t i = 0; i < g.viN; ++i, ++c)
            vi[c->reg] = static_cast<int16_t>(ti[c->slot]);
        for (uint32_t i = 0; i < g.accN; ++i, ++c)
        {
            const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[c->mask]));
            const __m128 nv = _mm_load_ps(tv[c->slot]);
            const __m128 ov = _mm_load_ps(acc);
            _mm_store_ps(acc, _mm_or_ps(_mm_and_ps(m, nv), _mm_andnot_ps(m, ov)));
        }
    }

    static uint32_t nextPcOf(uint32_t pc, uint32_t codeSize)
    {
        const uint32_t n = pc + 8u;
        return n >= codeSize ? 0u : n;
    }

    static bool isStoreKind(uint8_t k)
    {
        return k == LK_SQ || k == LK_ISW || k == LK_SQI || k == LK_SQD || k == LK_ISWR;
    }

    static uint32_t efuLatency(uint8_t k)
    {
        switch (k)
        {
        case LK_ESADD: return 11u;
        case LK_ERSADD: return 18u;
        case LK_ELENG: return 18u;
        case LK_ERLENG: return 24u;
        case LK_EATANXY:
        case LK_EATANXZ: return 54u;
        case LK_ESUM: return 12u;
        case LK_ERSQRT: return 18u;
        case LK_ESQRT: return 12u;
        case LK_ESIN: return 29u;
        case LK_ERCPR: return 12u;
        case LK_EATAN: return 54u;
        case LK_EEXP: return 44u;
        default: return 0u;
        }
    }

    std::unique_ptr<TBlock> buildBlock(const uint8_t *code, uint32_t codeSize, uint32_t pc)
    {
        auto b = std::make_unique<TBlock>();
        b->pc = pc;
        b->codeSize = codeSize;
        b->dec.reserve(kMaxBlockPairs);
        auto examine = [&](uint32_t at, DPair &d)
        {
            uint64_t raw;
            std::memcpy(&raw, code + at, 8);
            b->examPc.push_back(at);
            b->examRaw.push_back(raw);
            decodePair(d, raw, vu1);
        };
        auto usable = [](const DPair &d) { return !d.reservedUpper && !d.reservedLower && !d.dBit && !d.tBit; };
        uint32_t at = pc;
        while (b->dec.size() + 2u <= kMaxBlockPairs)
        {
            DPair d;
            examine(at, d);
            if (!usable(d))
                break;
            const bool isBranch = d.lowerPipe == PipeBranch;
            if (isBranch || d.eBit)
            {
                // The block ends after the delay slot / the pair after the E-bit. That pair must be
                // ordinary: no branch, and no E-bit in the delay slot of a branch without one (the
                // program would then end after the branch target's first pair).
                DPair dd;
                examine(nextPcOf(at, codeSize), dd);
                if (!usable(dd) || dd.lowerPipe == PipeBranch || (isBranch && !d.eBit && dd.eBit))
                    break;
                b->dec.push_back(d);
                b->dec.push_back(dd);
                b->pcs.push_back(at);
                b->pcs.push_back(nextPcOf(at, codeSize));
                b->programEnd = d.eBit;
                break;
            }
            b->dec.push_back(d);
            b->pcs.push_back(at);
            at = nextPcOf(at, codeSize);
        }
        return b;
    }

    bool blockMatches(const TBlock &b, const uint8_t *code, uint32_t codeSize) const
    {
        if (b.codeSize != codeSize)
            return false;
        for (size_t i = 0; i < b.examPc.size(); ++i)
        {
            uint64_t raw;
            std::memcpy(&raw, code + b.examPc[i], 8);
            if (raw != b.examRaw[i])
                return false;
        }
        return true;
    }

    TBlock *findBlock(const uint8_t *code, uint32_t codeSize, uint32_t pc)
    {
        TPcSlot &s = tcache[pc >> 3];
        if (s.gen == runGen)
            return s.cur;
        s.gen = runGen;
        TBlock *found = nullptr;
        for (auto &b : s.all)
        {
            if (blockMatches(*b, code, codeSize))
            {
                found = b.get();
                break;
            }
        }
        if (!found)
        {
            // Blocks are never freed while the engine lives (exits link to them), so the number of
            // code versions per PC is capped; past it that PC is interpreted.
            if (s.all.size() >= kMaxBlocksPerPc)
            {
                s.cur = nullptr;
                return nullptr;
            }
            s.all.push_back(buildBlock(code, codeSize, pc));
            found = s.all.back().get();
        }
        found->lastUse = ++useCounter;
        s.cur = found->dec.empty() ? nullptr : found;
        return s.cur;
    }

    // The in-flight timing at the current cycle, relative to it. 0 when a block cannot be entered.
    uint32_t traceKey(uint8_t *k) const
    {
        uint32_t n = 0;
        auto rel = [this](uint64_t ready) -> uint32_t
        {
            if (ready <= cyc)
                return 0u;
            const uint64_t r = ready - cyc;
            return r > 255u ? 256u : static_cast<uint32_t>(r);
        };
        k[n++] = static_cast<uint8_t>(flagCount);
        for (uint32_t i = 0; i < flagCount; ++i)
        {
            const uint32_t r = rel(flags[(flagHead + i) % kFlagCap].ready);
            if (r == 0u || r > 255u)
                return 0u;
            k[n++] = static_cast<uint8_t>(r);
        }
        if (fdiv.valid)
        {
            const uint32_t r = rel(fdiv.ready);
            if (r == 0u || r > 255u)
                return 0u;
            k[n++] = static_cast<uint8_t>(r);
        }
        else
            k[n++] = 0u;
        for (const Scalar &e : efu)
        {
            if (e.valid)
            {
                const uint32_t r = rel(e.ready);
                if (r == 0u || r > 255u)
                    return 0u;
                k[n++] = static_cast<uint8_t>(r);
            }
            else
                k[n++] = 0u;
        }
        {
            const uint32_t r = rel(efuResourceReady);
            if (r > 255u)
                return 0u;
            k[n++] = static_cast<uint8_t>(r);
        }
        k[n++] = static_cast<uint8_t>(vfCount);
        for (uint32_t i = 0; i < vfCount; ++i)
        {
            const VfEntry &e = vfq[(vfHead + i) % kVfCap];
            const uint32_t r = rel(e.ready);
            if (r == 0u || r > 255u)
                return 0u;
            uint8_t eff = 0u;
            for (uint32_t c = 0; c < 4u; ++c)
                if ((e.lanes & laneBit(c)) && vfLatest[e.reg][c] == e.seq)
                    eff = static_cast<uint8_t>(eff | laneBit(c));
            k[n++] = static_cast<uint8_t>(r);
            k[n++] = e.reg;
            k[n++] = e.lanes;
            k[n++] = eff;
        }
        k[n++] = static_cast<uint8_t>(viPendMask & 0xFFu);
        k[n++] = static_cast<uint8_t>(viPendMask >> 8);
        for (uint32_t m = viPendMask; m; m &= m - 1u)
        {
            const uint32_t r = rel(viPendReady[ctz32(m)]);
            if (r == 0u || r > 255u)
                return 0u;
            k[n++] = static_cast<uint8_t>(r);
        }
        {
            const uint32_t r = rel(viGhostReady);
            if (r > 255u)
                return 0u;
            k[n++] = static_cast<uint8_t>(r);
        }
        return n;
    }

    // What the first compile pass records to decide which writes can be committed at issue.
    struct TRecEnt
    {
        uint32_t issue, ready;
        uint16_t slot;
        uint8_t reg, lanes;
        bool noEarly;
    };
    struct TRec
    {
        std::vector<TRecEnt> f, vfe; // flag entries in FIFO order, new VF writes
        std::vector<uint32_t> pairT; // issue cycle of each pair
        std::vector<uint32_t> kickX; // cycles of the mid-block KICKCHECK exits
        uint32_t endCur = 0;
    };
    struct TEarly
    {
        std::vector<uint8_t> f, v; // by flag slot, by VF slot
    };

    // ---- AOT (ps2_vu1_aot.h) ----

    // Hash of everything the AOT emitter (ps2_vu1_aot.cpp) reads from a compiled variant: the decoded
    // pairs, the per-pair schedule (cycle, PC, slots, flags, commit group), the op list, the commits,
    // the end group and the exit cycles. Equal fingerprints mean the generated code is this op list.
    uint64_t aotFingerprint(const TBlock &b, const TVariant &v) const
    {
        uint64_t h = 0x243F6A8885A308D3ull;
        auto mix = [&h](uint64_t x)
        {
            h = (h ^ x) * 0x9E3779B97F4A7C15ull;
            h ^= h >> 29;
        };
        auto group = [&mix](const TGroup &g)
        {
            mix(g.fBegin | (uint64_t(g.fN) << 16) | (uint64_t(g.pN) << 24) | (uint64_t(g.stN) << 32) |
                (uint64_t(g.vfN) << 40) | (uint64_t(g.viN) << 48) | (uint64_t(g.accN) << 56));
            mix(g.qSlot | (uint64_t(g.cBegin) << 16));
        };
        mix(kAotAbi);
        mix(vu1 ? 1u : 0u);
        mix(v.ops.size());
        for (const TOp &o : v.ops)
            mix(o.kind | (uint64_t(o.reg) << 8) | (uint64_t(o.mask) << 16) | (uint64_t(o.slot) << 32) | (uint64_t(o.aux) << 48));
        mix(v.pairs.size());
        for (size_t k = 0; k < v.pairs.size(); ++k)
        {
            const TPair &tp = v.pairs[k];
            visitDPair(*tp.d, [&mix](const char *, auto x) { mix(static_cast<uint64_t>(x)); });
            mix(tp.t | (uint64_t(tp.pc) << 32));
            mix(tp.upSlot | (uint64_t(tp.loSlot) << 16) | (uint64_t(tp.viSlot) << 32) | (uint64_t(tp.stSlot) << 48));
            mix(tp.sSlot | (uint64_t(tp.upFlag) << 16) | (uint64_t(tp.loFlag) << 32) | (uint64_t(tp.fl) << 48));
            group(tp.pre);
            mix(tp.up != nullptr);
            mix(tp.lo != nullptr);
        }
        mix(v.commits.size());
        for (const TCommit &c : v.commits)
            mix(c.slot | (uint64_t(c.reg) << 16) | (uint64_t(c.mask) << 24) | (uint64_t(c.aux) << 32));
        group(v.endPre);
        mix(v.exits.size());
        for (const TExit &x : v.exits)
            mix(x.cycle);
        (void)b;
        return h;
    }

    void bindAot(const TBlock &b, TVariant &v)
    {
        v.aotTried = true;
        v.aot = aotLookup(aotFingerprint(b, v));
        ++(v.aot ? aotBound : aotMissed);
    }

    static bool readsFlags(const DPair &d)
    {
        if (d.iBit)
            return false;
        switch (d.lKind)
        {
        case LK_FCEQ: case LK_FCAND: case LK_FCOR: case LK_FCGET:
        case LK_FSEQ: case LK_FSAND: case LK_FSOR:
        case LK_FMEQ: case LK_FMAND: case LK_FMOR:
            return true;
        default:
            return false;
        }
    }

    // Runs compilePass twice: the first pass finds the flag and VF writes nothing can observe before
    // they commit, the second commits those at issue (TF_*_NOW) instead of through a slot. A write
    // qualifies when it commits inside the block (not pending at the end exit), no KICKCHECK exit
    // falls between its issue and commit, and no pair issued in between reads it:
    //   - flags: no flag-reading lower op (FM*/FS*/FC*) in between; every earlier flag entry has
    //     committed or also qualifies (the FIFO commits in order); not FSSET (it replaces the D/I
    //     sticky bits the Q commit sets, so its order against Q matters);
    //   - VF: no pair in between reads any written lane (any such read would stall to the commit;
    //     the read sets are the stall sets, so this holds by construction). A later write to the same
    //     lanes still wins: the interpreter commits only the newest write's lanes.
    bool compileVariant(const TBlock &b, TVariant &v)
    {
        TRec rec;
        if (!compilePass(b, v, nullptr, &rec))
            return false;
        TEarly early;
        early.f.assign(kMaxBlockPairs * 2u + kFlagCap + 1u, 0u);
        early.v.assign(kVSlots + 1u, 0u);
        auto quiet = [&](uint32_t issue, uint32_t ready) -> bool
        {
            if (ready > rec.endCur)
                return false;
            for (uint32_t x : rec.kickX)
                if (x > issue && x < ready)
                    return false;
            return true;
        };
        uint32_t blockedUntil = 0; // latest commit of a flag entry that does not qualify
        for (const TRecEnt &e : rec.f)
        {
            bool ok = !e.noEarly && blockedUntil <= e.issue && quiet(e.issue, e.ready);
            for (size_t k = 0; ok && k < b.dec.size(); ++k)
                if (rec.pairT[k] > e.issue && rec.pairT[k] < e.ready && readsFlags(b.dec[k]))
                    ok = false;
            if (ok)
                early.f[e.slot] = 1u;
            else
                blockedUntil = std::max(blockedUntil, e.ready);
        }
        for (const TRecEnt &e : rec.vfe)
        {
            bool ok = quiet(e.issue, e.ready);
            for (size_t k = 0; ok && k < b.dec.size(); ++k)
            {
                if (rec.pairT[k] <= e.issue || rec.pairT[k] >= e.ready)
                    continue;
                const DPair &d = b.dec[k];
                for (uint32_t r = 0; r < d.nReads; ++r)
                    if (d.readReg[r] == e.reg && (d.readLanes[r] & e.lanes))
                        ok = false;
            }
            if (ok)
                early.v[e.slot] = 1u;
        }
        v.ops.clear();
        v.pairs.clear();
        v.pend.clear();
        v.exits.clear();
        v.commits.clear();
        v.endPre = {};
        v.lastIssue = 0;
        v.kickAtStart = false;
        v.simple = false;
        return compilePass(b, v, &early, nullptr);
    }

    // Runs the interpreter's timing model over the block from the current in-flight state (which
    // traceKey describes) and records the op list. false: the block cannot be scheduled statically.
    bool compilePass(const TBlock &b, TVariant &v, const TEarly *early, TRec *rec)
    {
        struct SF { uint32_t ready; int32_t issue; uint16_t slot; };
        struct SV { uint32_t ready; uint8_t reg, lanes; uint16_t slot; uint32_t seq; };
        struct SS { bool valid; uint32_t ready; uint16_t slot; };
        std::vector<SF> fq;
        std::vector<SV> vq;
        std::vector<std::pair<uint32_t, uint16_t>> sq;
        size_t fh = 0, vh = 0, sh = 0;
        SS fd{}, ef[2]{};
        uint32_t efuRes = 0, ghost = 0, seqc = 0;
        uint32_t latest[32][4]{};
        uint32_t vfR[32][4]{};
        uint16_t viMask = 0;
        uint32_t viR[16]{}, viPR[16]{};
        uint16_t viPS[16]{};
        uint8_t accMask = 0; // component bits
        uint32_t accR[4]{}, accPR[4]{};
        uint16_t accPS[4]{};
        uint32_t nV = 0, nF = 0, nI = 0, nSt = 0, nS = 0;
        auto rel = [this](uint64_t ready) { return ready > cyc ? static_cast<uint32_t>(ready - cyc) : 0u; };

        // Entry state, in the order runVariant moves it into the slots.
        for (uint32_t i = 0; i < flagCount; ++i)
        {
            fq.push_back({rel(flags[(flagHead + i) % kFlagCap].ready), -1, static_cast<uint16_t>(nF++)});
            if (rec)
                rec->f.push_back({0u, fq.back().ready, fq.back().slot, 0u, 0u, true});
        }
        if (fdiv.valid)
            fd = {true, rel(fdiv.ready), static_cast<uint16_t>(nS++)};
        for (uint32_t i = 0; i < 2u; ++i)
            if (efu[i].valid)
                ef[i] = {true, rel(efu[i].ready), static_cast<uint16_t>(nS++)};
        efuRes = rel(efuResourceReady);
        for (uint32_t i = 0; i < vfCount; ++i)
        {
            const VfEntry &e = vfq[(vfHead + i) % kVfCap];
            const SV s{rel(e.ready), e.reg, e.lanes, static_cast<uint16_t>(nV++), ++seqc};
            for (uint32_t c = 0; c < 4u; ++c)
            {
                if (!(e.lanes & laneBit(c)))
                    continue;
                if (vfLatest[e.reg][c] == e.seq)
                    latest[e.reg][c] = s.seq;
                vfR[e.reg][c] = std::max(vfR[e.reg][c], s.ready);
            }
            vq.push_back(s);
        }
        for (uint32_t m = viPendMask; m; m &= m - 1u)
        {
            const uint32_t reg = static_cast<uint32_t>(ctz32(m));
            viMask = static_cast<uint16_t>(viMask | (1u << reg));
            viPR[reg] = viR[reg] = rel(viPendReady[reg]);
            viPS[reg] = static_cast<uint16_t>(nI++);
        }
        ghost = rel(viGhostReady);

        auto emit = [&v](uint8_t kind, uint8_t reg, uint8_t mask, uint32_t slot, uint32_t aux)
        { v.ops.push_back({kind, reg, mask, 0u, static_cast<uint16_t>(slot), static_cast<uint16_t>(aux)}); };

        // Commits between two pairs are collected in a window and attached to the next pair (or to the
        // block end) as a group run in a fixed category order. Categories touch disjoint state except
        // flags and Q (both write the status flag), so a window is merged only if no flag commit in
        // it comes after its Q commit; otherwise it stays a sequence of single ops.
        struct W
        {
            uint8_t kind, reg, mask;
            uint32_t slot, aux, cycle;
        };
        std::vector<W> win;
        auto flushWindow = [&]()
        {
            for (const W &w : win)
                emit(w.kind, w.reg, w.mask, w.slot, w.aux);
            win.clear();
        };
        auto attachWindow = [&](TGroup &g) -> bool
        {
            g = {};
            g.qSlot = kNoSlot;
            bool hasQ = false;
            uint32_t qCycle = 0, nf = 0, f0 = 0;
            for (const W &w : win)
            {
                if (w.kind == TO_Q)
                {
                    if (hasQ)
                        return false;
                    hasQ = true;
                    qCycle = w.cycle;
                    g.qSlot = static_cast<uint16_t>(w.slot);
                }
                else if (w.kind == TO_FLAG)
                {
                    if (nf == 0u)
                        f0 = w.slot;
                    else if (w.slot != f0 + nf)
                        return false;
                    ++nf;
                }
            }
            if (nf > 255u || win.size() > 255u)
                return false;
            if (hasQ)
                for (const W &w : win)
                    if (w.kind == TO_FLAG && w.cycle > qCycle)
                        return false;
            g.fBegin = static_cast<uint16_t>(f0);
            g.fN = static_cast<uint8_t>(nf);
            g.cBegin = static_cast<uint32_t>(v.commits.size());
            auto take = [&](uint8_t kind, uint8_t kind2, uint8_t &count)
            {
                for (const W &w : win)
                {
                    if (w.kind == kind || w.kind == kind2)
                    {
                        v.commits.push_back({static_cast<uint16_t>(w.slot), w.reg, w.mask, w.aux});
                        ++count;
                    }
                }
            };
            take(TO_P, TO_P, g.pN);
            take(TO_STORE, TO_STORE, g.stN);
            take(TO_VF, TO_VF_ALL, g.vfN);
            take(TO_VI, TO_VI, g.viN);
            take(TO_ACC, TO_ACC, g.accN);
            win.clear();
            return true;
        };

        // commitReadyPipelines at cycle c.
        auto commitAt = [&](uint32_t c)
        {
            while (fh < fq.size() && fq[fh].ready <= c)
            {
                const uint16_t s = fq[fh++].slot;
                if (!early || !early->f[s])
                    win.push_back({TO_FLAG, 0, 0, s, 0, c});
            }
            if (fd.valid && fd.ready <= c)
            {
                win.push_back({TO_Q, 0, 0, fd.slot, 0, c});
                fd.valid = false;
            }
            for (SS &e : ef)
            {
                if (e.valid && e.ready <= c)
                {
                    win.push_back({TO_P, 0, 0, e.slot, 0, c});
                    e.valid = false;
                }
            }
            while (sh < sq.size() && sq[sh].first <= c)
                win.push_back({TO_STORE, 0, 0, sq[sh++].second, c, c});
            while (vh < vq.size() && vq[vh].ready <= c)
            {
                const SV &e = vq[vh++];
                if (early && early->v[e.slot])
                    continue;
                uint8_t comps = 0u;
                for (uint32_t k = 0; k < 4u; ++k)
                    if ((e.lanes & laneBit(k)) && latest[e.reg][k] == e.seq)
                        comps = static_cast<uint8_t>(comps | (1u << k));
                if (comps == 0xFu)
                    win.push_back({TO_VF_ALL, e.reg, comps, e.slot, 0, c});
                else if (comps)
                    win.push_back({TO_VF, e.reg, comps, e.slot, 0, c});
            }
            for (uint32_t reg = 1; reg < 16u; ++reg)
            {
                if ((viMask & (1u << reg)) && viPR[reg] <= c)
                {
                    win.push_back({TO_VI, static_cast<uint8_t>(reg), 0, viPS[reg], 0, c});
                    viMask = static_cast<uint16_t>(viMask & ~(1u << reg));
                }
            }
            for (uint32_t k = 0; k < 4u; ++k)
            {
                if (!(accMask & (1u << k)) || accPR[k] > c)
                    continue;
                // lanes of the same write commit together
                uint8_t comps = 0u;
                for (uint32_t j = k; j < 4u; ++j)
                {
                    if ((accMask & (1u << j)) && accPR[j] <= c && accPS[j] == accPS[k])
                    {
                        comps = static_cast<uint8_t>(comps | (1u << j));
                        accMask = static_cast<uint8_t>(accMask & ~(1u << j));
                    }
                }
                win.push_back({TO_ACC, 0, comps, accPS[k], 0, c});
            }
        };

        auto makeExit = [&](uint32_t at, uint32_t pairsDone, uint32_t stallSoFar, bool programEnd, uint32_t exitPc,
                            bool branchEnd) -> int
        {
            if (sh < sq.size() || accMask)
                return -1; // cannot happen (both commit one cycle after issue)
            TExit x{};
            x.cycle = at;
            x.pc = exitPc;
            x.branchEnd = branchEnd;
            x.pendBegin = static_cast<uint32_t>(v.pend.size());
            for (size_t i = fh; i < fq.size(); ++i)
                v.pend.push_back({TP_FLAG, 0, 0, 0, fq[i].slot, fq[i].ready, fq[i].issue});
            if (fd.valid)
                v.pend.push_back({TP_Q, 0, 0, 0, fd.slot, fd.ready, 0});
            for (uint8_t i = 0; i < 2u; ++i)
                if (ef[i].valid)
                    v.pend.push_back({TP_P, 0, 0, i, ef[i].slot, ef[i].ready, 0});
            for (size_t i = vh; i < vq.size(); ++i)
                v.pend.push_back({TP_VF, vq[i].reg, vq[i].lanes, 0, vq[i].slot, vq[i].ready, 0});
            for (uint32_t reg = 1; reg < 16u; ++reg)
                if (viMask & (1u << reg))
                    v.pend.push_back({TP_VI, static_cast<uint8_t>(reg), 0, 0, viPS[reg], viPR[reg], 0});
            x.pendEnd = static_cast<uint32_t>(v.pend.size());
            x.ghost = ghost;
            x.efuRes = efuRes;
            x.pairs = pairsDone;
            x.stall = stallSoFar;
            x.programEnd = programEnd;
            v.exits.push_back(x);
            return static_cast<int>(v.exits.size() - 1u);
        };

        auto isKick = [](const DPair &d) { return !d.iBit && d.lKind == LK_XGKICK; };

        const size_t n = b.dec.size();
        v.pairs.resize(n);
        uint32_t cur = 0, stall = 0, lastIssue = 0;
        for (size_t k = 0; k < n; ++k)
        {
            const DPair &d = b.dec[k];
            const bool inDelaySlot = k > 0u && b.dec[k - 1u].lowerPipe == PipeBranch;
            const bool kickCheck = (isKick(d) && !inDelaySlot) ||
                                   (d.lowerPipe == PipeBranch && k + 1u < n && isKick(b.dec[k + 1u]));
            if (kickCheck)
            {
                if (k == 0u)
                    v.kickAtStart = true;
                else
                {
                    const int x = makeExit(cur, static_cast<uint32_t>(k), stall, false, b.pcs[k], false);
                    if (x < 0)
                        return false;
                    flushWindow();
                    emit(TO_KICKCHECK, 0, 0, 0, static_cast<uint32_t>(x));
                    if (rec)
                        rec->kickX.push_back(cur);
                }
            }

            // readyCycle
            uint32_t ready = cur;
            for (uint32_t r = 0; r < d.nReads; ++r)
            {
                const uint8_t reg = d.readReg[r];
                for (uint32_t c = 0; c < 4u; ++c)
                    if ((d.readLanes[r] & laneBit(c)) && vfR[reg][c] > cur)
                        ready = std::max(ready, vfR[reg][c]);
            }
            for (uint32_t reg = 1; reg < 16u; ++reg)
                if ((d.viRead & (1u << reg)) && viR[reg] > cur)
                    ready = std::max(ready, viR[reg]);
            for (uint32_t c = 0; c < 4u; ++c)
                if ((d.accRead & laneBit(c)) && accR[c] > cur)
                    ready = std::max(ready, accR[c]);
            if (d.lowerPipe == PipeFdiv && fd.valid)
                ready = std::max(ready, fd.ready);
            if (d.lowerPipe == PipeEfu)
            {
                ready = std::max(ready, efuRes);
                if (d.waitP)
                    for (const SS &e : ef)
                        if (e.valid)
                            ready = std::max(ready, e.ready);
            }
            const uint32_t t = ready;
            if (t > kMaxBlockCycles)
                return false;
            for (uint32_t c = cur + 1u; c <= t; ++c)
                commitAt(c);
            stall += t - cur;

            TPair &tp = v.pairs[k];
            tp = {};
            tp.d = &d;
            tp.t = t;
            tp.pc = b.pcs[k];
            tp.upSlot = tp.loSlot = tp.viSlot = tp.stSlot = tp.sSlot = kNoSlot;
            tp.upFlag = tp.loFlag = kNoFlag;
            tp.fl = 0u;
            if (d.eBit && k + 1u < n)
                tp.fl |= TF_EBIT;
            if (!d.iBit && d.lKind == LK_XGKICK)
                tp.fl |= TF_CYC;
            if (d.lowerPipe == PipeBranch)
                tp.fl |= TF_PC;

            auto pushFlagSim = [&](uint16_t &slot, bool noEarly) -> bool
            {
                if (fq.size() - fh >= kFlagCap)
                    return false;
                slot = static_cast<uint16_t>(nF++);
                fq.push_back({t + kFmacLatency, static_cast<int32_t>(t), slot});
                if (rec)
                    rec->f.push_back({t, t + kFmacLatency, slot, 0u, 0u, noEarly});
                return true;
            };
            if ((d.uKind == UK_FMAC && d.uDest != 0u) || d.uKind == UK_CLIP)
                if (!pushFlagSim(tp.upFlag, false))
                    return false;
            if (!d.iBit)
            {
                const uint8_t lk = d.lKind;
                if (lk == LK_FCSET || lk == LK_FSSET)
                {
                    if (!pushFlagSim(tp.loFlag, lk == LK_FSSET))
                        return false;
                }
                else if (lk == LK_DIV || lk == LK_SQRT || lk == LK_RSQRT)
                {
                    tp.sSlot = static_cast<uint16_t>(nS++);
                    fd = {true, t + (lk == LK_RSQRT ? 13u : 7u), tp.sSlot};
                }
                else if (d.lowerPipe == PipeEfu && !d.waitP)
                {
                    const uint32_t lat = efuLatency(lk);
                    const int idx = !ef[0].valid ? 0 : !ef[1].valid ? 1 : -1;
                    if (idx < 0 || lat == 0u)
                        return false;
                    tp.sSlot = static_cast<uint16_t>(nS++);
                    ef[idx] = {true, t + lat, tp.sSlot};
                    efuRes = t + lat - 1u;
                }
                else if (isStoreKind(lk))
                    tp.fl |= TF_CYC; // stores commit at t+1, before any later pair: written at issue
            }
            auto pushVf = [&](uint8_t reg, uint8_t lanes, uint32_t scoreLat, uint16_t &slot) -> bool
            {
                if (vq.size() - vh >= kVfCap)
                    return false;
                slot = static_cast<uint16_t>(nV++);
                const SV s{t + kFmacLatency, reg, lanes, slot, ++seqc};
                for (uint32_t c = 0; c < 4u; ++c)
                {
                    if (lanes & laneBit(c))
                    {
                        latest[reg][c] = s.seq;
                        vfR[reg][c] = t + scoreLat;
                    }
                }
                vq.push_back(s);
                if (rec)
                    rec->vfe.push_back({t, t + kFmacLatency, slot, reg, lanes, false});
                return true;
            };
            if (d.upWReg)
            {
                if (!pushVf(d.upWReg, d.upWLanes, kFmacLatency, tp.upSlot))
                    return false;
            }
            else if (d.accWLanes)
            {
                // ACC commits at t+1, before any later pair issues: written at issue (TF_ACC_NOW).
                tp.fl |= TF_ACC_NOW;
                for (uint32_t c = 0; c < 4u; ++c)
                    if (d.accWLanes & laneBit(c))
                        accR[c] = t + kAccForwardLatency;
            }
            if (d.loWReg)
                if (!pushVf(d.loWReg, d.loWLanes, d.loLat, tp.loSlot))
                    return false;
            if (d.viWReg)
            {
                const uint32_t reg = d.viWReg;
                if (viMask & (1u << reg))
                    ghost = std::max(ghost, viPR[reg]);
                if (d.viLat == 1u)
                {
                    // Commits at t+1, before any later pair issues: written at issue (TF_VI_NOW).
                    tp.fl |= TF_VI_NOW;
                    viMask = static_cast<uint16_t>(viMask & ~(1u << reg));
                    viR[reg] = t + 1u;
                }
                else
                {
                    tp.viSlot = static_cast<uint16_t>(nI++);
                    viMask = static_cast<uint16_t>(viMask | (1u << reg));
                    viPR[reg] = viR[reg] = t + d.viLat;
                    viPS[reg] = tp.viSlot;
                }
            }
            if (nV > kVSlots || nF > kMaxBlockPairs * 2u + kFlagCap || nI > kMaxBlockPairs + 16u ||
                nSt > kMaxBlockPairs || nS > kMaxBlockPairs + 3u)
                return false;

            if (!attachWindow(tp.pre))
            {
                flushWindow();
                tp.pre = {};
                tp.pre.qSlot = kNoSlot;
            }
            if (tp.pre.fN || tp.pre.pN || tp.pre.stN || tp.pre.vfN || tp.pre.viN || tp.pre.accN ||
                tp.pre.qSlot != kNoSlot)
                tp.fl |= TF_PRE;
            if (early)
            {
                if (tp.upFlag != kNoFlag && early->f[tp.upFlag])
                    tp.fl |= TF_UPF_NOW;
                if (tp.loFlag != kNoFlag && early->f[tp.loFlag])
                    tp.fl |= TF_LOF_NOW;
                if (tp.upSlot != kNoSlot && early->v[tp.upSlot])
                    tp.fl |= TF_UPV_NOW;
                if (tp.loSlot != kNoSlot && early->v[tp.loSlot])
                    tp.fl |= TF_LOV_NOW;
            }
            if (rec)
                rec->pairT.push_back(t);
            tp.up = d.uKind == UK_NOP ? nullptr : upperFnFor(d);
            tp.lo = d.iBit ? &loImm : d.lKind == LK_NOP ? nullptr : lowerFnFor(d.lKind, std::make_index_sequence<LK_EEXP + 1>{});
            tp.upPtr = tp.upSlot != kNoSlot ? tv[tp.upSlot] : upRes;
            tp.loPtr = tp.loSlot != kNoSlot ? tv[tp.loSlot] : loRes;
            emit(TO_PAIR, 0, 0, static_cast<uint32_t>(k), 0);
            lastIssue = t;
            cur = t + 1u;
            commitAt(cur);
            if (isKick(d) && k + 1u < n)
            {
                const int x = makeExit(cur, static_cast<uint32_t>(k + 1u), stall, false, b.pcs[k + 1u], false);
                if (x < 0)
                    return false;
                flushWindow();
                emit(TO_KICKFAIL, 0, 0, 0, static_cast<uint32_t>(x));
                if (rec)
                    rec->kickX.push_back(cur);
            }
        }
        if (rec)
            rec->endCur = cur;
        const bool branchEnd = n >= 2u && b.dec[n - 2u].lowerPipe == PipeBranch;
        const int x = makeExit(cur, static_cast<uint32_t>(n), stall, b.programEnd, nextPcOf(b.pcs[n - 1u], b.codeSize), branchEnd);
        if (x < 0)
            return false;
        if (!attachWindow(v.endPre))
        {
            flushWindow();
            v.endPre = {};
            v.endPre.qSlot = kNoSlot;
        }
        emit(TO_END, 0, 0, 0, static_cast<uint32_t>(x));
        v.lastIssue = lastIssue;
        v.simple = v.ops.size() == n + 1u;
        for (size_t k = 0; v.simple && k < n; ++k)
            v.simple = v.ops[k].kind == TO_PAIR && v.ops[k].slot == k;
        return true;
    }

    void catchUpKick(uint64_t target)
    {
        // One progressKick per cycle, batched: VU memory does not change between kickSync and target
        // (stores catch the transfer up first), so copying the due qwords in one call reads the same
        // bytes in the same order. Credit left after the transfer ends is reset by the next XGKICK.
        if (!kickActive || kickSync >= target)
            return;
        if (!data || dataSize == 0u)
        {
            kickSync = target;
            return;
        }
        kickCredit += static_cast<uint32_t>(target - kickSync - 1u);
        kickSync = target;
        progressKick();
    }

    VU_INLINE void execPairTraced(const TPair &tp, VU1State &state, uint64_t base)
    {
        const DPair &d = *tp.d;
        cp = &tp;
        if (tp.fl & TF_CYC)
            cyc = base + tp.t; // XGKICK reads the cycle
        if (tp.fl & TF_PC)
            state.pc = tp.pc; // branches read the PC (it is static elsewhere and set at the exits)
        const int32_t oldVi = d.viWReg ? vi[d.viWReg] : 0;
        viNew = oldVi;
        upOut = tp.upPtr;
        loOut = tp.loPtr;
        if (d.loWReg)
            std::memcpy(loOut, vf[d.loWReg], 16);
        if (tp.stSlot != kNoSlot)
            tst[tp.stSlot].ready = 0u;

        if (tp.up)
            tp.up(*this, d);
        if (tp.lo)
            tp.lo(*this, d);

        if (tp.fl & (TF_UPF_NOW | TF_LOF_NOW | TF_UPV_NOW | TF_LOV_NOW))
        {
            // In FIFO order: upper before lower.
            if (tp.fl & TF_UPF_NOW)
                applyFlag(tf[tp.upFlag]);
            if (tp.fl & TF_LOF_NOW)
                applyFlag(tf[tp.loFlag]);
            if (tp.fl & TF_UPV_NOW)
            {
                const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[kRev4[d.upWLanes]]));
                float *r = vf[d.upWReg];
                _mm_store_ps(r, _mm_or_ps(_mm_and_ps(m, _mm_load_ps(tp.upPtr)), _mm_andnot_ps(m, _mm_load_ps(r))));
            }
            if (tp.fl & TF_LOV_NOW)
            {
                const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[kRev4[d.loWLanes]]));
                float *r = vf[d.loWReg];
                _mm_store_ps(r, _mm_or_ps(_mm_and_ps(m, _mm_load_ps(tp.loPtr)), _mm_andnot_ps(m, _mm_load_ps(r))));
            }
        }
        if (tp.fl & TF_ACC_NOW)
        {
            const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[kRev4[d.accWLanes]]));
            _mm_store_ps(acc, _mm_or_ps(_mm_and_ps(m, _mm_load_ps(upOut)), _mm_andnot_ps(m, _mm_load_ps(acc))));
        }
        viBackupValid = false;
        if (d.viWReg)
        {
            if (tp.fl & TF_VI_NOW)
                vi[d.viWReg] = static_cast<int16_t>(viNew);
            else
                ti[tp.viSlot] = viNew;
            if (d.delaysBranch)
            {
                viBackupValue = oldVi;
                viBackupReg = d.viWReg;
                viBackupValid = true;
            }
        }

        _mm_store_ps(vf[0], _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f));
        vi[0] = 0;
        if (tp.fl & TF_EBIT)
            state.ebit = true;
    }

    // The PC after the pairs an exit has run (the per-pair PC logic of run(), folded).
    void setExitPc(const TExit &x, VU1State &state)
    {
        state.pc = x.pc;
        if (x.branchEnd && state.branchPending)
        {
            // Set by the branch two pairs back; its delay slot has run.
            state.pc = state.branchTarget & pcMask();
            state.branchPending = false;
            state.branchDelay = 0;
        }
    }

    // Puts what the exit leaves in flight back into the interpreter's queues and scoreboard.
    void leaveTrace(const TVariant &v, const TExit &x, uint64_t base)
    {
        const uint64_t at = base + x.cycle;
        uint64_t next = kNever;
        for (uint32_t i = x.pendBegin; i < x.pendEnd; ++i)
        {
            const TPend &pd = v.pend[i];
            const uint64_t r = base + pd.ready;
            next = std::min(next, r);
            switch (pd.cat)
            {
            case TP_FLAG:
            {
                FlagEntry &e = flags[(flagHead + flagCount) % kFlagCap];
                ++flagCount;
                e = tf[pd.slot];
                e.ready = r;
                e.issue = static_cast<uint64_t>(static_cast<int64_t>(base) + pd.issue);
                break;
            }
            case TP_Q:
                fdiv = ts[pd.slot];
                fdiv.valid = true;
                fdiv.ready = r;
                break;
            case TP_P:
                efu[pd.idx] = ts[pd.slot];
                efu[pd.idx].valid = true;
                efu[pd.idx].ready = r;
                break;
            case TP_VF:
            {
                VfEntry &e = vfq[(vfHead + vfCount) % kVfCap];
                ++vfCount;
                e.ready = r;
                e.seq = ++seq;
                e.reg = pd.reg;
                e.lanes = pd.lanes;
                std::memcpy(e.value, tv[pd.slot], 16);
                for (uint32_t c = 0; c < 4u; ++c)
                {
                    if (pd.lanes & laneBit(c))
                    {
                        vfLatest[pd.reg][c] = e.seq;
                        vfReady[pd.reg][c] = r;
                    }
                }
                vfBusy[pd.reg] = static_cast<uint8_t>(vfBusy[pd.reg] | pd.lanes);
                break;
            }
            default: // TP_VI
            {
                const uint32_t bit = 1u << pd.reg;
                viPendMask = static_cast<uint16_t>(viPendMask | bit);
                viPendReady[pd.reg] = r;
                viPendValue[pd.reg] = ti[pd.slot];
                viReady[pd.reg] = r;
                viBusy = static_cast<uint16_t>(viBusy | bit);
                break;
            }
            }
        }
        viGhostReady = base + x.ghost;
        if (viGhostReady > at)
            next = std::min(next, viGhostReady);
        efuResourceReady = base + x.efuRes;
        cyc = at;
        nextEvent = next;
        catchUpKick(at);
    }

    // Moves the slots an exit leaves in flight to the entry slots of the next block (the order
    // runVariant's entry and compileVariant use: flags FIFO, Q, P by unit, VF FIFO, VI by register).
    // Flags and VF move down in place (a pending item's slot is never below its rank).
    void chainSlots(const TVariant &v, const TExit &x)
    {
        uint32_t rf = 0, rv = 0, ni = 0, ns = 0;
        int32_t tmpI[16];
        Scalar tmpS[3];
        for (uint32_t i = x.pendBegin; i < x.pendEnd; ++i)
        {
            const TPend &pd = v.pend[i];
            switch (pd.cat)
            {
            case TP_FLAG:
                if (pd.slot != rf)
                    tf[rf] = tf[pd.slot];
                ++rf;
                break;
            case TP_VF:
                if (pd.slot != rv)
                    _mm_store_ps(tv[rv], _mm_load_ps(tv[pd.slot]));
                ++rv;
                break;
            case TP_VI:
                tmpI[ni++] = ti[pd.slot];
                break;
            default: // TP_Q, TP_P
                tmpS[ns++] = ts[pd.slot];
                break;
            }
        }
        for (uint32_t i = 0; i < ni; ++i)
            ti[i] = tmpI[i];
        for (uint32_t i = 0; i < ns; ++i)
            ts[i] = tmpS[i];
    }

    // The block a TO_END exit continues into, if it was seen before and can run now.
    TVariant *chainTarget(TExit &x, VU1State &state, uint64_t at)
    {
        const uint32_t pc = state.pc;
        for (uint32_t i = 0; i < x.nLinks; ++i)
        {
            const TLink &l = x.links[i];
            if (l.pc != pc)
                continue;
            TPcSlot &s = tcache[pc >> 3];
            if (s.gen != runGen)
                findBlock(curCode, curCodeSize, pc);
            if (s.cur != l.block || stopRequested)
                return nullptr;
            if (aotMode && !l.v->aotTried)
                bindAot(*l.block, *l.v);
            if (at + l.v->lastIssue >= curBudgetEnd)
                return nullptr;
            if (kickActive)
            {
                catchUpKick(at);
                if (stopRequested || (kickActive && (l.v->kickAtStart || kickFailCycle(at) <= at + l.v->lastIssue + 1u)))
                    return nullptr;
            }
            return l.v;
        }
        return nullptr;
    }

    void runVariant(TVariant *v, VU1State &state, uint64_t &pairs, uint64_t &stall, bool &programEnded)
    {
        uint64_t base = cyc;
        // Move the in-flight state into the slots (the order compileVariant assigned them in).
        uint32_t n = 0;
        while (flagCount)
        {
            tf[n++] = flags[flagHead];
            flagHead = (flagHead + 1u) % kFlagCap;
            --flagCount;
        }
        n = 0;
        if (fdiv.valid)
        {
            ts[n++] = fdiv;
            fdiv = {};
        }
        for (Scalar &e : efu)
        {
            if (e.valid)
            {
                ts[n++] = e;
                e = {};
            }
        }
        n = 0;
        while (vfCount)
        {
            std::memcpy(tv[n++], vfq[vfHead].value, 16);
            vfHead = (vfHead + 1u) % kVfCap;
            --vfCount;
        }
        n = 0;
        for (uint32_t m = viPendMask; m; m &= m - 1u)
            ti[n++] = viPendValue[ctz32(m)];
        viPendMask = 0;
        kickSync = base;
        compiled = true;

        TExit *exit = nullptr;
        bool endExit = false;
        const TOp *op = v->ops.data();
        // TO_END after its commit group: chain into the next block (true) or leave.
        auto atEnd = [&](TExit &x) -> bool
        {
            setExitPc(x, state);
            if (!x.programEnd)
            {
                const uint64_t at = base + x.cycle;
                if (TVariant *next = chainTarget(x, state, at))
                {
                    chainSlots(*v, x);
                    pairs += x.pairs;
                    stall += x.stall;
                    v->pairsRun += x.pairs;
                    (v->aot && aotMode ? aotPairs : tracePairs) += x.pairs;
                    base = at;
                    cyc = at;
                    v = next;
                    op = v->ops.data();
                    return true;
                }
            }
            exit = &x;
            endExit = true;
            return false;
        };
        while (!exit)
        {
            if (op == v->ops.data() && v->aot && aotMode)
            {
                const uint32_t r = v->aot(*this, v, state, base);
                TExit &x = v->exits[r & ~kAotEnd];
                if (r & kAotEnd)
                {
                    atEnd(x);
                    continue;
                }
                setExitPc(x, state);
                exit = &x;
                break;
            }
            if (op == v->ops.data() && v->simple)
            {
                // Only pairs and the end exit: run the pairs without the op dispatch.
                for (const TPair &tp : v->pairs)
                {
                    if (tp.fl & TF_PRE)
                        runGroup(*v, tp.pre, base);
                    execPairTraced(tp, state, base);
                }
                op = &v->ops.back();
            }
            switch (op->kind)
            {
            case TO_FLAG:
            {
                const FlagEntry &e = tf[op->slot];
                if (e.wMac)
                    mac = e.mac;
                if (e.wStatus)
                {
                    const uint32_t current = e.status & 0xFu;
                    status = (status & 0xFF0u) | current | ((current | e.extraSticky) << 6);
                }
                if (e.wSticky)
                    status = (status & 0x03Fu) | (e.status & 0xFC0u);
                if (e.wClip)
                    clip = e.clip;
                break;
            }
            case TO_Q:
            {
                const Scalar &e = ts[op->slot];
                q = e.value;
                const uint32_t di = e.statusDi & 0x30u;
                status = (status & 0xFCFu) | di | (di << 6);
                break;
            }
            case TO_P:
                p = ts[op->slot].value;
                break;
            case TO_STORE:
            {
                const StoreEntry &e = tst[op->slot];
                if (!e.ready)
                    break;
                if (kickActive)
                    catchUpKick(base + op->aux - 1u);
                if (data && e.address + 16u <= dataSize)
                {
                    uint32_t old[4];
                    std::memcpy(old, data + e.address, 16);
                    for (uint32_t c = 0; c < 4u; ++c)
                        if (e.lanes & laneBit(c))
                            old[c] = e.words[c];
                    std::memcpy(data + e.address, old, 16);
                }
                break;
            }
            case TO_VF:
            {
                const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[op->mask]));
                const __m128 nv = _mm_load_ps(tv[op->slot]);
                const __m128 ov = _mm_load_ps(vf[op->reg]);
                _mm_store_ps(vf[op->reg], _mm_or_ps(_mm_and_ps(m, nv), _mm_andnot_ps(m, ov)));
                break;
            }
            case TO_VF_ALL:
                _mm_store_ps(vf[op->reg], _mm_load_ps(tv[op->slot]));
                break;
            case TO_VI:
                vi[op->reg] = static_cast<int16_t>(ti[op->slot]);
                break;
            case TO_ACC:
                for (uint32_t c = 0; c < 4u; ++c)
                    if (op->mask & (1u << c))
                        acc[c] = tv[op->slot][c];
                break;
            case TO_KICKCHECK:
            {
                TExit &x = v->exits[op->aux];
                catchUpKick(base + x.cycle);
                if (kickActive)
                {
                    exit = &x;
                    setExitPc(x, state);
                }
                break;
            }
            case TO_KICKFAIL:
                if (kickFailAt != kNever)
                {
                    exit = &v->exits[op->aux];
                    setExitPc(*exit, state);
                }
                break;
            case TO_PAIR:
            {
                const TPair &tp = v->pairs[op->slot];
                if (tp.fl & TF_PRE)
                    runGroup(*v, tp.pre, base);
                execPairTraced(tp, state, base);
                break;
            }
            default: // TO_END
            {
                runGroup(*v, v->endPre, base);
                if (atEnd(v->exits[op->aux]))
                    continue;
                break;
            }
            }
            ++op;
        }
        compiled = false;
        cp = nullptr;
        upOut = upRes;
        loOut = loRes;
        leaveTrace(*v, *exit, base);
        pairs += exit->pairs;
        stall += exit->stall;
        v->pairsRun += exit->pairs;
        (v->aot && aotMode ? aotPairs : tracePairs) += exit->pairs;
        programEnded = exit->programEnd;
        // A block left at its end can be linked to the block the next tryTrace finds.
        lastExit = (exit->programEnd || !endExit) ? nullptr : exit;
    }

    // One block from state.pc. false: the caller interprets one pair instead.
    bool tryTrace(VU1State &state, const uint8_t *code, uint32_t codeSize, uint64_t &pairs, uint64_t &stall,
                  bool &programEnded)
    {
        TExit *from = lastExit;
        lastExit = nullptr;
        if (storeCount || accPendMask)
            return false;
        TBlock *b = findBlock(code, codeSize, state.pc);
        if (!b)
        {
            return false;
        }
        uint8_t key[kKeyMax];
        const uint32_t keyLen = traceKey(key);
        if (!keyLen)
        {
            return false;
        }
        TVariant *v = nullptr;
        for (auto &c : b->variants)
        {
            if (c->keyLen == keyLen && std::memcmp(c->key, key, keyLen) == 0)
            {
                v = c.get();
                break;
            }
        }
        if (!v)
        {
            if (b->variants.size() >= kMaxVariants)
            {
                return false;
            }
            auto nv = std::make_unique<TVariant>();
            std::memcpy(nv->key, key, keyLen);
            nv->keyLen = keyLen;
            if (!compileVariant(*b, *nv))
            {
                nv->ops.clear(); // remembered as "not schedulable"
                nv->pairs.clear();
                nv->pend.clear();
                nv->exits.clear();
            }
            b->variants.push_back(std::move(nv));
            v = b->variants.back().get();
        }
        if (v->ops.empty())
        {
            return false;
        }
        if (aotMode && !v->aotTried)
            bindAot(*b, *v);
        // The exit just left put exactly this key in flight (the state an exit leaves is static), so
        // the next time it can continue into this variant without going through the queues.
        if (from)
        {
            uint32_t i = 0;
            while (i < from->nLinks && from->links[i].pc != state.pc)
                ++i;
            if (i == from->nLinks)
            {
                if (from->nLinks < TExit::kLinks)
                    ++from->nLinks;
                else
                    i = static_cast<uint32_t>(useCounter++ % TExit::kLinks);
            }
            from->links[i] = {state.pc, b, v};
        }
        if (cyc + v->lastIssue >= curBudgetEnd)
        {
            return false;
        }
        if (v->kickAtStart && kickActive)
            return false;
        if (kickActive && kickFailCycle(cyc) <= cyc + v->lastIssue + 1u)
            return false; // the transfer stops the unit inside the block: interpret up to it
        runVariant(v, state, pairs, stall, programEnded);
        return true;
    }

    // ---- run (reference: VU1Interpreter::run) ----

    DPair unaligned{};

    VU_INLINE const DPair &fetch(const uint8_t *code, uint32_t pc)
    {
        uint64_t raw;
        std::memcpy(&raw, code + pc, 8);
        if (pc & 7u)
        {
            decodePair(unaligned, raw, vu1);
            return unaligned;
        }
        DPair &d = decoded[pc >> 3];
        if (!d.valid || d.raw != raw)
            decodePair(d, raw, vu1);
        return d;
    }

    void loadState(const VU1State &s)
    {
        std::memcpy(vf, s.vf, sizeof(vf));
        std::memcpy(acc, s.acc, sizeof(acc));
        std::memcpy(vi, s.vi, sizeof(vi));
        q = s.q;
        p = s.p;
        iReg = s.i;
        rReg = s.r;
        mac = s.mac;
        clip = s.clip;
        status = s.status;
    }

    void storeState(VU1State &s) const
    {
        std::memcpy(s.vf, vf, sizeof(vf));
        std::memcpy(s.acc, acc, sizeof(acc));
        std::memcpy(s.vi, vi, sizeof(vi));
        s.q = q;
        s.p = p;
        s.i = iReg;
        s.r = rReg;
        s.mac = mac;
        s.clip = clip;
        s.status = status;
        s.cycles = cyc;
    }

    void run(VU1State &state, uint8_t *code, uint32_t codeSize, uint8_t *vuData, uint32_t vuDataSize, GS &gsRef,
             PS2Memory *mem, uint32_t maxCycles, bool collectStats, RunCounters &out)
    {
        st = &state;
        data = vuData;
        dataSize = vuDataSize;
        gs = &gsRef;
        memory = mem;
        instantKick = instantXgkickSelected();
        if (decoded.size() < codeSize / 8u)
            decoded.resize(codeSize / 8u);
        loadState(state);
        curCodeSize = codeSize;
        const bool trace = traceEngineSelected();
        aotMode = aotEngineSelected();
        if (trace)
        {
            if (++runGen == 0u)
                runGen = 1u;
            if (tcache.size() < codeSize / 8u)
                tcache.resize(codeSize / 8u);
        }

        const uint64_t startCycle = cyc;
        uint64_t pairs = 0u, stall = 0u;
        const int previousRounding = std::fegetround();
        const bool vuRounding = std::fesetround(FE_TOWARDZERO) == 0;
        const uint64_t budgetEnd = cyc + maxCycles;
        curBudgetEnd = budgetEnd;
        curCode = code;
        lastExit = nullptr;
        bool programEnded = false;

        if (cyc < budgetEnd && !stopRequested)
            commit();
        while (cyc < budgetEnd && !stopRequested)
        {
            if (state.pc + 8u > codeSize)
                break;
            if (trace && (state.pc & 7u) == 0u && !state.branchPending && !state.ebit && !state.haltAfterDelaySlot &&
                tryTrace(state, code, codeSize, pairs, stall, programEnded))
            {
                if (programEnded)
                    break;
                continue;
            }
            lastExit = nullptr;
            const DPair &d = fetch(code, state.pc);
            if (d.reservedUpper || d.reservedLower)
            {
                reportReserved(d.reservedUpper, d.reservedUpper ? d.upper : d.lower);
                break;
            }

            uint64_t ready = readyCycle(d);
            if (collectStats && ready > cyc)
                stall += std::min(ready, budgetEnd) - cyc;
            while (ready > cyc)
            {
                if (ready >= budgetEnd)
                {
                    advanceTo(budgetEnd);
                    break;
                }
                advanceTo(ready);
                ready = readyCycle(d);
            }
            if (cyc >= budgetEnd)
                break;

            const int32_t oldVi = d.viWReg ? vi[d.viWReg] : 0;
            viNew = oldVi;
            if (d.loWReg)
                std::memcpy(loRes, vf[d.loWReg], 16);

            execUpper(d);
            if (d.iBit)
            {
                float imm;
                std::memcpy(&imm, &d.lower, 4);
                iReg = normalizeOperand(imm);
            }
            else
                execLower(d);

            viBackupValid = false;

            if (d.upWReg)
                queueVf(d.upWReg, d.upWLanes, upRes);
            if (d.loWReg)
                queueVf(d.loWReg, d.loWLanes, loRes);
            if (d.accWLanes)
                queueAcc(d.accWLanes, upRes);
            if (d.viWReg)
                queueVi(d.viWReg, viNew, d.viLat);

            // markPairWrites
            if (d.loWReg)
            {
                const uint64_t r = cyc + d.loLat;
                for (uint32_t c = 0; c < 4u; ++c)
                    if (d.loWLanes & laneBit(c))
                        vfReady[d.loWReg][c] = r;
                vfBusy[d.loWReg] = static_cast<uint8_t>(vfBusy[d.loWReg] | d.loWLanes);
            }
            if (d.upWReg)
            {
                const uint64_t r = cyc + kFmacLatency;
                for (uint32_t c = 0; c < 4u; ++c)
                    if (d.upWLanes & laneBit(c))
                        vfReady[d.upWReg][c] = r;
                vfBusy[d.upWReg] = static_cast<uint8_t>(vfBusy[d.upWReg] | d.upWLanes);
            }
            if (d.viWReg)
            {
                viReady[d.viWReg] = cyc + d.viLat;
                viBusy = static_cast<uint16_t>(viBusy | (1u << d.viWReg));
                if (d.delaysBranch)
                {
                    viBackupValue = oldVi;
                    viBackupReg = d.viWReg;
                    viBackupValid = true;
                }
            }
            if (d.accWLanes)
            {
                for (uint32_t c = 0; c < 4u; ++c)
                    if (d.accWLanes & laneBit(c))
                        accReady[c] = cyc + kAccForwardLatency;
                accBusy = static_cast<uint8_t>(accBusy | d.accWLanes);
            }

            vf[0][0] = 0.0f;
            vf[0][1] = 0.0f;
            vf[0][2] = 0.0f;
            vf[0][3] = 1.0f;
            vi[0] = 0;

            uint32_t nextPc = state.pc + 8u;
            if (nextPc >= codeSize)
                nextPc = 0u;
            state.pc = nextPc;
            if (state.branchPending)
            {
                if (state.branchDelay == 0u)
                {
                    state.pc = state.branchTarget & pcMask();
                    state.branchPending = false;
                }
                else
                    --state.branchDelay;
            }

            const bool dHalt = d.dBit && state.dBitEnabled;
            const bool tHalt = d.tBit && state.tBitEnabled;
            const bool haltBit = dHalt || tHalt;
            const bool haltBranch = haltBit && d.lowerPipe == PipeBranch;
            if (state.haltAfterDelaySlot)
            {
                state.stoppedByD = pendingHaltD;
                state.stoppedByT = pendingHaltT;
                programEnded = true;
            }
            else if (state.ebit)
                programEnded = true;
            else if (haltBit && !haltBranch)
            {
                state.stoppedByD = dHalt;
                state.stoppedByT = tHalt;
                programEnded = true;
            }
            else if (d.eBit)
                state.ebit = true;
            else if (haltBranch)
            {
                state.haltAfterDelaySlot = true;
                pendingHaltD = dHalt;
                pendingHaltT = tHalt;
            }

            advanceOne();
            ++pairs;
            if (programEnded)
                break;
        }

        const uint64_t flushStart = cyc;
        bool budgetHit = false;
        if (programEnded)
        {
            flush();
            state.ebit = false;
            state.haltAfterDelaySlot = false;
            pendingHaltD = pendingHaltT = false;
        }
        else if (!stopRequested && cyc >= budgetEnd)
        {
            budgetHit = true;
            static std::atomic<uint32_t> s_budgetLogs[2] = {};
            const uint32_t n = s_budgetLogs[vu1 ? 1 : 0].fetch_add(1u, std::memory_order_relaxed);
            if (n < 8u || (n & 0x3FFu) == 0u)
            {
                RUNTIME_ERROR("[VU" << (vu1 ? "1" : "0") << " budget] microprogram cut off after " << maxCycles
                                    << " cycles at pc=0x" << std::hex << state.pc << std::dec << " (occurrence " << (n + 1u)
                                    << ")\n");
            }
        }
        storeState(state);
        if (vuRounding && previousRounding != -1)
            std::fesetround(previousRounding);

        if (trace)
        {
            aotAddStats(pairs, aotPairs, tracePairs, aotBound, aotMissed);
            aotPairs = tracePairs = 0;
            aotBound = aotMissed = 0;
        }
        out.pairs = pairs;
        out.stallCycles = stall;
        out.flushCycles = cyc - flushStart;
        out.cycles = cyc - startCycle;
        out.budgetHit = budgetHit;
        out.programEnded = programEnded;
    }
};

namespace ps2vu
{
    // Live engines, for the AOT generator (ps2_vu1_aot.cpp).
    void aotTrackEngine(FastVu::Impl *impl, bool alive);
}

#endif
