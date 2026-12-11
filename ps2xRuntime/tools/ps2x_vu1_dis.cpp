// ps2x_vu1_dis: VU1 micro memory disassembler (analysis aid for the VU1 HLE work).
//
//   ps2x_vu1_dis <code_<hash>.bin> [startPc [endPc]]
//
// Prints one instruction pair per line: pc, flags (I/E/D/T), upper, lower. Uses the fast engine's
// decoder (ps2_vu1_fast_impl.h), so what is printed is what the engines execute.

#include "ps2_runtime.h"
#include "vu/ps2_vu1_fast_impl.h"
#include "vu/ps2_vu1_capture.h"
#include "vu/ps2_vu1_hle.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

// ps2_runtime expects the generated function table; this tool has none.
extern const uint32_t g_ps2RecompiledFunctionTableBase = 0x00000000u;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = PS2_RAM_SIZE;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = (g_ps2RecompiledFunctionTableEnd - g_ps2RecompiledFunctionTableBase) >> 2;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[g_ps2RecompiledFunctionTableSlotCount] = {};

using namespace ps2vu::fastimpl;

namespace
{
    std::string destStr(uint32_t dest)
    {
        std::string s;
        if (dest & 8u) s += 'x';
        if (dest & 4u) s += 'y';
        if (dest & 2u) s += 'z';
        if (dest & 1u) s += 'w';
        return s;
    }
    const char kBc[4] = {'x', 'y', 'z', 'w'};
    const unsigned kScale[4] = {0, 4, 12, 15};

    std::string upperStr(uint32_t upper)
    {
        const uint32_t op = upper & 0x3Fu;
        const uint32_t dest = DEST(upper), fs = FS(upper), ft = FT(upper), fd = FD(upper);
        char buf[96];
        const std::string d = destStr(dest);
        if (op <= 0x2Fu)
        {
            static const char *bcNames[7] = {"add", "sub", "madd", "msub", "max", "mini", "mul"};
            if (op <= 0x1Bu)
            {
                std::snprintf(buf, sizeof(buf), "%s%c.%s vf%02u, vf%02u, vf%02u%c", bcNames[op >> 2], kBc[op & 3u], d.c_str(), fd, fs,
                              ft, kBc[op & 3u]);
                return buf;
            }
            static const char *names[20] = {"mulq", "maxi", "muli", "minii", "addq", "maddq", "addi", "maddi", "subq", "msubq",
                                            "subi", "msubi", "add", "madd", "mul", "max", "sub", "msub", "opmsub", "mini"};
            const char *n = names[op - 0x1Cu];
            if (op >= 0x28u)
                std::snprintf(buf, sizeof(buf), "%s.%s vf%02u, vf%02u, vf%02u", n, d.c_str(), fd, fs, ft);
            else
                std::snprintf(buf, sizeof(buf), "%s.%s vf%02u, vf%02u", n, d.c_str(), fd, fs);
            return buf;
        }
        if (op >= 0x3Cu)
        {
            const uint32_t s = (upper & 3u) | ((upper >> 4) & 0x7Cu);
            static const char *bcA[4] = {"adda", "suba", "madda", "msuba"};
            if (s <= 0x0Fu)
                std::snprintf(buf, sizeof(buf), "%s%c.%s ACC, vf%02u, vf%02u%c", bcA[s >> 2], kBc[s & 3u], d.c_str(), fs, ft, kBc[s & 3u]);
            else if (s <= 0x13u)
                std::snprintf(buf, sizeof(buf), "itof%u.%s vf%02u, vf%02u", kScale[s & 3u], d.c_str(), ft, fs);
            else if (s <= 0x17u)
                std::snprintf(buf, sizeof(buf), "ftoi%u.%s vf%02u, vf%02u", kScale[s & 3u], d.c_str(), ft, fs);
            else if (s <= 0x1Bu)
                std::snprintf(buf, sizeof(buf), "mula%c.%s ACC, vf%02u, vf%02u%c", kBc[s & 3u], d.c_str(), fs, ft, kBc[s & 3u]);
            else if (s == 0x1Du)
                std::snprintf(buf, sizeof(buf), "abs.%s vf%02u, vf%02u", d.c_str(), ft, fs);
            else if (s == 0x1Fu)
                std::snprintf(buf, sizeof(buf), "clipw.xyz vf%02u, vf%02uw", fs, ft);
            else if (s == 0x2Fu || s == 0x30u)
                return "nop";
            else
            {
                static const char *n2[19] = {"mulaq", "?", "mulai", "?", "addaq", "maddaq", "addai", "maddai", "subaq", "msubaq",
                                             "subai", "msubai", "adda", "madda", "mula", "?", "suba", "msuba", "opmula"};
                if (s >= 0x1Cu && s <= 0x2Eu)
                {
                    if (s >= 0x28u)
                        std::snprintf(buf, sizeof(buf), "%s.%s ACC, vf%02u, vf%02u", n2[s - 0x1Cu], d.c_str(), fs, ft);
                    else
                        std::snprintf(buf, sizeof(buf), "%s.%s ACC, vf%02u", n2[s - 0x1Cu], d.c_str(), fs);
                }
                else
                    std::snprintf(buf, sizeof(buf), "upper? %08x", upper);
            }
            return buf;
        }
        std::snprintf(buf, sizeof(buf), "upper? %08x", upper);
        return buf;
    }

    std::string lowerStr(const DPair &p, uint32_t pc)
    {
        const uint32_t l = p.lower;
        char buf[96];
        const std::string d = destStr(p.lDest);
        const int32_t target = static_cast<int32_t>(pc) + 8 + p.lImm * 8;
        const char fsf = kBc[(l >> 21) & 3u], ftf = kBc[(l >> 23) & 3u];
        switch (p.lKind)
        {
        case LK_NOP: return "nop";
        case LK_LQ: std::snprintf(buf, sizeof(buf), "lq.%s vf%02u, %d(vi%02u)", d.c_str(), p.lFt, p.lImm, p.lIs); break;
        case LK_SQ: std::snprintf(buf, sizeof(buf), "sq.%s vf%02u, %d(vi%02u)", d.c_str(), p.lFs, p.lImm, p.lIt); break;
        case LK_ILW: std::snprintf(buf, sizeof(buf), "ilw.%s vi%02u, %d(vi%02u)", d.c_str(), p.lIt, p.lImm, p.lIs); break;
        case LK_ISW: std::snprintf(buf, sizeof(buf), "isw.%s vi%02u, %d(vi%02u)", d.c_str(), p.lIt, p.lImm, p.lIs); break;
        case LK_IADDIU: std::snprintf(buf, sizeof(buf), "iaddiu vi%02u, vi%02u, 0x%x", p.lIt, p.lIs, p.lImm); break;
        case LK_ISUBIU: std::snprintf(buf, sizeof(buf), "isubiu vi%02u, vi%02u, 0x%x", p.lIt, p.lIs, p.lImm); break;
        case LK_FCEQ: std::snprintf(buf, sizeof(buf), "fceq vi01, 0x%06x", p.lImmU); break;
        case LK_FCSET: std::snprintf(buf, sizeof(buf), "fcset 0x%06x", p.lImmU); break;
        case LK_FCAND: std::snprintf(buf, sizeof(buf), "fcand vi01, 0x%06x", p.lImmU); break;
        case LK_FCOR: std::snprintf(buf, sizeof(buf), "fcor vi01, 0x%06x", p.lImmU); break;
        case LK_FSEQ: std::snprintf(buf, sizeof(buf), "fseq vi%02u, 0x%03x", p.lIt, p.lImmU); break;
        case LK_FSSET: std::snprintf(buf, sizeof(buf), "fsset 0x%03x", p.lImmU); break;
        case LK_FSAND: std::snprintf(buf, sizeof(buf), "fsand vi%02u, 0x%03x", p.lIt, p.lImmU); break;
        case LK_FSOR: std::snprintf(buf, sizeof(buf), "fsor vi%02u, 0x%03x", p.lIt, p.lImmU); break;
        case LK_FMEQ: std::snprintf(buf, sizeof(buf), "fmeq vi%02u, vi%02u", p.lIt, p.lIs); break;
        case LK_FMAND: std::snprintf(buf, sizeof(buf), "fmand vi%02u, vi%02u", p.lIt, p.lIs); break;
        case LK_FMOR: std::snprintf(buf, sizeof(buf), "fmor vi%02u, vi%02u", p.lIt, p.lIs); break;
        case LK_FCGET: std::snprintf(buf, sizeof(buf), "fcget vi%02u", p.lIt); break;
        case LK_B: std::snprintf(buf, sizeof(buf), "b 0x%04x", target); break;
        case LK_BAL: std::snprintf(buf, sizeof(buf), "bal vi%02u, 0x%04x", p.lIt, target); break;
        case LK_JR: std::snprintf(buf, sizeof(buf), "jr vi%02u", p.lIs); break;
        case LK_JALR: std::snprintf(buf, sizeof(buf), "jalr vi%02u, vi%02u", p.lIt, p.lIs); break;
        case LK_IBEQ: std::snprintf(buf, sizeof(buf), "ibeq vi%02u, vi%02u, 0x%04x", p.lIt, p.lIs, target); break;
        case LK_IBNE: std::snprintf(buf, sizeof(buf), "ibne vi%02u, vi%02u, 0x%04x", p.lIt, p.lIs, target); break;
        case LK_IBLTZ: std::snprintf(buf, sizeof(buf), "ibltz vi%02u, 0x%04x", p.lIs, target); break;
        case LK_IBGTZ: std::snprintf(buf, sizeof(buf), "ibgtz vi%02u, 0x%04x", p.lIs, target); break;
        case LK_IBLEZ: std::snprintf(buf, sizeof(buf), "iblez vi%02u, 0x%04x", p.lIs, target); break;
        case LK_IBGEZ: std::snprintf(buf, sizeof(buf), "ibgez vi%02u, 0x%04x", p.lIs, target); break;
        case LK_IADD: std::snprintf(buf, sizeof(buf), "iadd vi%02u, vi%02u, vi%02u", p.lId, p.lIs, p.lIt); break;
        case LK_ISUB: std::snprintf(buf, sizeof(buf), "isub vi%02u, vi%02u, vi%02u", p.lId, p.lIs, p.lIt); break;
        case LK_IADDI: std::snprintf(buf, sizeof(buf), "iaddi vi%02u, vi%02u, %d", p.lIt, p.lIs, p.lImm); break;
        case LK_IAND: std::snprintf(buf, sizeof(buf), "iand vi%02u, vi%02u, vi%02u", p.lId, p.lIs, p.lIt); break;
        case LK_IOR: std::snprintf(buf, sizeof(buf), "ior vi%02u, vi%02u, vi%02u", p.lId, p.lIs, p.lIt); break;
        case LK_MOVE: std::snprintf(buf, sizeof(buf), "move.%s vf%02u, vf%02u", d.c_str(), p.lFt, p.lFs); break;
        case LK_MR32: std::snprintf(buf, sizeof(buf), "mr32.%s vf%02u, vf%02u", d.c_str(), p.lFt, p.lFs); break;
        case LK_LQI: std::snprintf(buf, sizeof(buf), "lqi.%s vf%02u, (vi%02u++)", d.c_str(), p.lFt, p.lIs); break;
        case LK_SQI: std::snprintf(buf, sizeof(buf), "sqi.%s vf%02u, (vi%02u++)", d.c_str(), p.lFs, p.lIt); break;
        case LK_LQD: std::snprintf(buf, sizeof(buf), "lqd.%s vf%02u, (--vi%02u)", d.c_str(), p.lFt, p.lIs); break;
        case LK_SQD: std::snprintf(buf, sizeof(buf), "sqd.%s vf%02u, (--vi%02u)", d.c_str(), p.lFs, p.lIt); break;
        case LK_DIV: std::snprintf(buf, sizeof(buf), "div Q, vf%02u%c, vf%02u%c", p.lFs, fsf, p.lFt, ftf); break;
        case LK_SQRT: std::snprintf(buf, sizeof(buf), "sqrt Q, vf%02u%c", p.lFt, ftf); break;
        case LK_RSQRT: std::snprintf(buf, sizeof(buf), "rsqrt Q, vf%02u%c, vf%02u%c", p.lFs, fsf, p.lFt, ftf); break;
        case LK_WAITQ: return "waitq";
        case LK_MTIR: std::snprintf(buf, sizeof(buf), "mtir vi%02u, vf%02u%c", p.lIt, p.lFs, fsf); break;
        case LK_MFIR: std::snprintf(buf, sizeof(buf), "mfir.%s vf%02u, vi%02u", d.c_str(), p.lFt, p.lIs); break;
        case LK_ILWR: std::snprintf(buf, sizeof(buf), "ilwr.%s vi%02u, (vi%02u)", d.c_str(), p.lIt, p.lIs); break;
        case LK_ISWR: std::snprintf(buf, sizeof(buf), "iswr.%s vi%02u, (vi%02u)", d.c_str(), p.lIt, p.lIs); break;
        case LK_RNEXT: std::snprintf(buf, sizeof(buf), "rnext.%s vf%02u, R", d.c_str(), p.lFt); break;
        case LK_RGET: std::snprintf(buf, sizeof(buf), "rget.%s vf%02u, R", d.c_str(), p.lFt); break;
        case LK_RINIT: std::snprintf(buf, sizeof(buf), "rinit R, vf%02u%c", p.lFs, fsf); break;
        case LK_RXOR: std::snprintf(buf, sizeof(buf), "rxor R, vf%02u%c", p.lFs, fsf); break;
        case LK_MFP: std::snprintf(buf, sizeof(buf), "mfp.%s vf%02u, P", d.c_str(), p.lFt); break;
        case LK_XTOP: std::snprintf(buf, sizeof(buf), "xtop vi%02u", p.lIt); break;
        case LK_XITOP: std::snprintf(buf, sizeof(buf), "xitop vi%02u", p.lIt); break;
        case LK_XGKICK: std::snprintf(buf, sizeof(buf), "xgkick vi%02u", p.lIs); break;
        case LK_WAITP: return "waitp";
        default:
        {
            static const char *efu[] = {"esadd", "ersadd", "eleng", "erleng", "eatanxy", "eatanxz", "esum", "ersqrt",
                                        "esqrt", "esin", "ercpr", "waitp", "eatan", "eexp"};
            if (p.lKind >= LK_ESADD && p.lKind <= LK_EEXP)
                std::snprintf(buf, sizeof(buf), "%s P, vf%02u%c", efu[p.lKind - LK_ESADD], p.lFs, fsf);
            else
                std::snprintf(buf, sizeof(buf), "lower? %08x", l);
        }
        }
        return buf;
    }
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: ps2x_vu1_dis <code.bin> [startPc [endPc]]\n");
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    std::vector<uint8_t> code((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (argc > 3 && std::string(argv[2]) == "hash")
    {
        // hash64 of the first N bytes (how ps2_vu1_hle.cpp identifies a program), then the exit liveness.
        const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(std::strtoul(argv[3], nullptr, 0)), static_cast<uint32_t>(code.size()));
        std::printf("hash64[0,%#x) = %016llx\n", n, static_cast<unsigned long long>(ps2vu::hash64(code.data(), n)));
        // [pc]: live-in at pc; [pc exit]: after a run that ended at pc (pc 0 and pc).
        const bool atPc = argc > 4;
        const bool exitAt = argc > 5 && std::string(argv[5]) == "exit";
        const uint32_t pcArg = atPc ? static_cast<uint32_t>(std::strtoul(argv[4], nullptr, 16)) : 0u;
        const uint32_t size = static_cast<uint32_t>(code.size());
        const ps2vu::hle::Liveness l = exitAt ? ps2vu::hle::exitLivenessAt(code.data(), size, pcArg)
                                       : atPc ? ps2vu::hle::livenessAt(code.data(), size, pcArg)
                                              : ps2vu::hle::exitLiveness(code.data(), size);
        std::printf(atPc ? "live in at %s:" : "live after a run:", atPc ? argv[4] : "");
        for (uint32_t r = 0; r < 32u; ++r)
            if (l.vf[r])
            {
                std::printf(" vf%02u.", r);
                for (uint32_t c = 0; c < 4u; ++c)
                    if (l.vf[r] & (1u << c))
                        std::printf("%c", "xyzw"[c]);
            }
        for (uint32_t r = 1; r < 16u; ++r)
            if (l.vi & (1u << r))
                std::printf(" vi%02u", r);
        std::printf(" acc=%x%s%s%s%s%s%s%s\n", l.acc, l.q ? " Q" : "", l.p ? " P" : "", l.i ? " I" : "", l.r ? " R" : "",
                    l.mac ? " MAC" : "", l.status ? " STATUS" : "", l.clip ? " CLIP" : "");
        return 0;
    }
    uint32_t start = argc > 2 ? static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 0)) : 0u;
    uint32_t end = argc > 3 ? static_cast<uint32_t>(std::strtoul(argv[3], nullptr, 0)) : static_cast<uint32_t>(code.size());
    end = std::min<uint32_t>(end, static_cast<uint32_t>(code.size()));
    for (uint32_t pc = start & ~7u; pc + 8u <= end; pc += 8u)
    {
        uint64_t raw;
        std::memcpy(&raw, code.data() + pc, 8);
        DPair p;
        decodePair(p, raw, true);
        std::string lo;
        if (p.iBit)
        {
            float f;
            std::memcpy(&f, &p.lower, 4);
            char b[48];
            std::snprintf(b, sizeof(b), "loi %g (0x%08x)", f, p.lower);
            lo = b;
        }
        else
            lo = lowerStr(p, pc);
        std::printf("%04x %c%c%c%c  %-36s %s\n", pc, p.iBit ? 'I' : ' ', p.eBit ? 'E' : ' ', p.dBit ? 'D' : ' ', p.tBit ? 'T' : ' ',
                    upperStr(p.upper).c_str(), lo.c_str());
    }
    return 0;
}
