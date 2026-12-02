// Fast VU micro-mode engine. See ps2_vu1_fast.h for what it keeps from the reference interpreter
// (ps2_vu1_core.cpp / _upper.cpp / _lower.cpp) and what it does differently. Every behaviour here is
// a transcription of the reference; comments name the reference function when the rule is subtle.

#include "ps2_vu1_fast.h"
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

namespace ps2vu
{
    namespace
    {
        std::atomic<int> g_engineOverride{static_cast<int>(Engine::Default)};
        std::atomic<int> g_instantOverride{-1};

        bool envFastEngine()
        {
            static const bool fast = []()
            {
                const char *v = std::getenv("PS2X_VU1_ENGINE");
                if (!v || !*v)
                    return true;
                return !(v[0] == 'r' || v[0] == 'R' || v[0] == '0');
            }();
            return fast;
        }

        bool envInstantXgkick()
        {
            static const bool instant = []()
            {
                const char *v = std::getenv("PS2X_VU1_FAST");
                return v && *v && v[0] != '0';
            }();
            return instant;
        }
    }

    void setEngineOverride(Engine engine) { g_engineOverride.store(static_cast<int>(engine), std::memory_order_relaxed); }

    bool fastEngineSelected()
    {
        const int o = g_engineOverride.load(std::memory_order_relaxed);
        if (o >= 0)
            return o == static_cast<int>(Engine::Fast);
        return envFastEngine();
    }

    void setInstantXgkickOverride(int value) { g_instantOverride.store(value, std::memory_order_relaxed); }

    bool instantXgkickSelected()
    {
        const int o = g_instantOverride.load(std::memory_order_relaxed);
        if (o >= 0)
            return o != 0;
        return envInstantXgkick();
    }
}

namespace
{
    using namespace ps2vu;

    constexpr uint32_t kFmacLatency = 4u;
    constexpr uint32_t kAccForwardLatency = 1u;
    constexpr uint32_t kFlagCap = 8u;
    constexpr uint32_t kVfCap = 16u;
    constexpr uint32_t kStoreCap = 8u;
    constexpr uint32_t kKickBuffer = 0x10000u;
    constexpr uint64_t kNever = ~0ull;

    constexpr uint8_t laneBit(uint32_t c) { return static_cast<uint8_t>(8u >> c); }

    // 4-bit reverse: lane bits (x=8..w=1) <-> component bits (x=1..w=8).
    constexpr uint8_t kRev4[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};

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

    void decodeUpper(uint32_t upper, Usage &u, DPair &d)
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

    void decodeLower(uint32_t lower, bool vu1, Usage &u, DPair &d)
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

    void decodePair(DPair &d, uint64_t raw, bool vu1)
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

    inline float normalizeOperand(float value)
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

    inline float normalizeResult(float value)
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

    inline __m128 normPs(__m128 v)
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

    // Scalar long double path for platforms where long double is wider than double (the reference
    // computes its "exact" values in long double).
    constexpr bool kLongDoubleIsDouble = sizeof(long double) == sizeof(double);

    float vuEatan(float value)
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

    float vuEsin(float value)
    {
        constexpr float coefficients[] = {1.0f, -0.166666567325592f, 0.008333025500178f, -0.000198074136279f, 0.000002601886990f};
        const float squared = value * value;
        float polynomial = coefficients[4];
        for (int index = 3; index >= 0; --index)
            polynomial = coefficients[index] + squared * polynomial;
        return value * polynomial;
    }

    float vuEexp(float value)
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

    int32_t vuFloatToInt(float value, float scale)
    {
        const double scaled = static_cast<double>(value) * static_cast<double>(scale);
        if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max()))
            return std::numeric_limits<int32_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min()))
            return std::numeric_limits<int32_t>::min();
        return static_cast<int32_t>(scaled);
    }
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

    void queueStore(uint32_t address, const uint32_t words[4], uint8_t lanes)
    {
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

    void queueQ(float value, uint32_t latency, uint32_t statusDi)
    {
        fdiv.valid = true;
        fdiv.ready = cyc + latency;
        fdiv.value = normalizeResult(value);
        fdiv.statusDi = statusDi & 0x30u;
        noteEvent(fdiv.ready);
    }

    void queueP(float value, uint32_t latency)
    {
        value = normalizeResult(value);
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
        for (uint32_t k = 0; k < flagCount; ++k)
        {
            FlagEntry &e = flags[(flagHead + k) % kFlagCap];
            if (e.issue == cyc)
                e.wStatus = false;
        }
        FlagEntry *e = pushFlag();
        if (!e)
        {
            reportReserved(false, 0xFFFFFFFEu);
            return;
        }
        e->status = imm & 0xFC0u;
        e->wSticky = true;
    }

    void queueClip(uint32_t clipFlags)
    {
        workingClip = ((workingClip << 6) | (clipFlags & 0x3Fu)) & 0xFFFFFFu;
        FlagEntry *e = pushFlag();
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
        for (uint32_t k = 0; k < flagCount; ++k)
        {
            FlagEntry &e = flags[(flagHead + k) % kFlagCap];
            if (e.issue == cyc)
                e.wClip = false;
        }
        FlagEntry *e = pushFlag();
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

    void startKick(uint32_t qwordAddress)
    {
        if (!vu1 || !data || dataSize < 16u)
            return;
        kickSource = (qwordAddress * 16u) % dataSize;
        kickTotal = kickCopied = kickTagEnd = 0u;
        kickEop = false;
        kickActive = true;
        kickCredit = 1u;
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
    int32_t viNew = 0;

    VU_INLINE void execUpper(const DPair &d)
    {
        switch (d.uKind)
        {
        case UK_NOP:
            return;
        case UK_FMAC:
            execFmac(d);
            return;
        case UK_MAXMIN:
        {
            const __m128 vs = normPs(_mm_load_ps(vf[d.uFs]));
            __m128 t;
            if (d.uOp2 == OP2_BC)
                t = _mm_set1_ps(normalizeOperand(vf[d.uFt][d.uBc]));
            else if (d.uOp2 == OP2_I)
                t = _mm_set1_ps(normalizeOperand(iReg));
            else
                t = normPs(_mm_load_ps(vf[d.uFt]));
            const __m128 r = d.uArith == AR_MAX ? _mm_max_ps(vs, t) : _mm_min_ps(vs, t);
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
            _mm_store_ps(upRes, r);
    }

    static inline __m128 shufYZXW(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1)); } // [1,2,0,3]
    static inline __m128 shufZXYW(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2)); } // [2,0,1,3]

    void execFmac(const DPair &d)
    {
        const __m128 vs = normPs(_mm_load_ps(vf[d.uFs]));
        __m128 t;
        switch (d.uOp2)
        {
        case OP2_BC: t = _mm_set1_ps(normalizeOperand(vf[d.uFt][d.uBc])); break;
        case OP2_Q: t = _mm_set1_ps(normalizeOperand(q)); break;
        case OP2_I: t = _mm_set1_ps(normalizeOperand(iReg)); break;
        default: t = normPs(_mm_load_ps(vf[d.uFt])); break;
        }
        __m128 a = _mm_setzero_ps();
        const bool usesAcc = d.uArith == AR_MADD || d.uArith == AR_MSUB || d.uArith == AR_OPMSUB;
        if (usesAcc)
            a = normPs(_mm_load_ps(acc));

        __m128 left = vs, right = t;
        if (d.uArith == AR_OPMSUB || d.uArith == AR_OPMULA)
        {
            left = shufYZXW(vs);
            right = shufZXYW(t);
        }

        // Float result: one rounding per operation, as the scalar reference (no contraction).
        __m128 r;
        switch (d.uArith)
        {
        case AR_ADD: r = _mm_add_ps(vs, t); break;
        case AR_SUB: r = _mm_sub_ps(vs, t); break;
        case AR_MUL: r = _mm_mul_ps(vs, t); break;
        case AR_MADD: r = _mm_add_ps(a, _mm_mul_ps(vs, t)); break;
        case AR_MSUB: r = _mm_sub_ps(a, _mm_mul_ps(vs, t)); break;
        case AR_OPMSUB: r = _mm_sub_ps(a, _mm_mul_ps(left, right)); break;
        default: r = _mm_mul_ps(left, right); break; // OPMULA
        }
        const bool cross = d.uArith == AR_OPMSUB || d.uArith == AR_OPMULA;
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
                    FlagEntry *e = pushFlag();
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
                    _mm_store_ps(upRes, r);
                else
                    writeUpper(d, r);
                return;
            }
        }

        alignas(16) float res[4];
        _mm_store_ps(res, r);
        ExactFlags ef{};
        uint32_t extraSticky = 0u;

        if constexpr (kLongDoubleIsDouble)
        {
            const __m128d slo = _mm_cvtps_pd(left), shi = _mm_cvtps_pd(_mm_movehl_ps(left, left));
            const __m128d tlo = _mm_cvtps_pd(right), thi = _mm_cvtps_pd(_mm_movehl_ps(right, right));
            __m128d elo, ehi;
            switch (d.uArith)
            {
            case AR_ADD: elo = _mm_add_pd(slo, tlo); ehi = _mm_add_pd(shi, thi); break;
            case AR_SUB: elo = _mm_sub_pd(slo, tlo); ehi = _mm_sub_pd(shi, thi); break;
            case AR_MADD:
            case AR_MSUB:
            case AR_OPMSUB:
            {
                const __m128d alo = _mm_cvtps_pd(a), ahi = _mm_cvtps_pd(_mm_movehl_ps(a, a));
                const __m128d plo = _mm_mul_pd(slo, tlo), phi = _mm_mul_pd(shi, thi);
                if (d.uArith == AR_MADD)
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
                switch (d.uArith)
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
        {
            for (uint32_t c = 0; c < 4u; ++c)
            {
                const uint32_t bit = 1u << c;
                uint32_t bits = (ef.sign & bit) ? 0x80000000u : 0u;
                if (zc & bit)
                    std::memcpy(&res[c], &bits, 4);
                else if (oc & bit)
                {
                    bits |= 0x7F7FFFFFu;
                    std::memcpy(&res[c], &bits, 4);
                }
            }
        }

        if (d.uDest != 0u)
        {
            FlagEntry *e = pushFlag();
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
            std::memcpy(upRes, res, 16);
        else
            writeUpper(d, _mm_load_ps(res));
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

    void storeVf(uint32_t addr, uint8_t reg, uint8_t lanes)
    {
        if (addr + 16u <= dataSize)
        {
            uint32_t words[4];
            std::memcpy(words, vf[reg], 16);
            queueStore(addr, words, lanes);
        }
    }

    void storeVi(uint32_t addr, int32_t value, uint8_t lanes)
    {
        if (addr + 16u <= dataSize)
        {
            const uint32_t v = static_cast<uint32_t>(static_cast<uint16_t>(value & 0xFFFF));
            const uint32_t words[4] = {v, v, v, v};
            queueStore(addr, words, lanes);
        }
    }

    void loadVf(uint32_t addr)
    {
        if (addr + 16u <= dataSize)
            std::memcpy(loRes, data + addr, 16);
    }

    void splat(uint32_t bits)
    {
        float f;
        std::memcpy(&f, &bits, 4);
        loRes[0] = loRes[1] = loRes[2] = loRes[3] = f;
    }

    VU_INLINE void execLower(const DPair &d)
    {
        const uint32_t pc = st->pc;
        const uint32_t mask = pcMask();
        switch (d.lKind)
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
        case LK_MOVE: std::memcpy(loRes, vf[d.lFs], 16); return;
        case LK_MR32:
            loRes[0] = vf[d.lFs][1];
            loRes[1] = vf[d.lFs][2];
            loRes[2] = vf[d.lFs][3];
            loRes[3] = vf[d.lFs][0];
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
            loRes[0] = loRes[1] = loRes[2] = loRes[3] = p;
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

        const uint64_t startCycle = cyc;
        uint64_t pairs = 0u, stall = 0u;
        const int previousRounding = std::fegetround();
        const bool vuRounding = std::fesetround(FE_TOWARDZERO) == 0;
        const uint64_t budgetEnd = cyc + maxCycles;
        bool programEnded = false;

        if (cyc < budgetEnd && !stopRequested)
            commit();
        while (cyc < budgetEnd && !stopRequested)
        {
            if (state.pc + 8u > codeSize)
                break;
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

        out.pairs = pairs;
        out.stallCycles = stall;
        out.flushCycles = cyc - flushStart;
        out.cycles = cyc - startCycle;
        out.budgetHit = budgetHit;
        out.programEnded = programEnded;
    }
};

ps2vu::FastVu::FastVu(bool vu1) : m_impl(std::make_unique<Impl>(vu1)) {}
ps2vu::FastVu::~FastVu() = default;

void ps2vu::FastVu::resetAll(const VU1State &state)
{
    m_impl->cyc = 0;
    m_impl->resetPipelines(state.clip);
}

void ps2vu::FastVu::resetPipelines(const VU1State &state) { m_impl->resetPipelines(state.clip); }

void ps2vu::FastVu::clearStop() { m_impl->stopRequested = false; }

uint64_t ps2vu::FastVu::cycle() const { return m_impl->cyc; }

void ps2vu::FastVu::run(VU1State &state, uint8_t *code, uint32_t codeSize, uint8_t *data, uint32_t dataSize, GS &gs,
                        PS2Memory *memory, uint32_t maxCycles, bool collectStats, RunCounters &out)
{
    m_impl->run(state, code, codeSize, data, dataSize, gs, memory, maxCycles, collectStats, out);
}
