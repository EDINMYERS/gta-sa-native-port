#include "ps2recomp/code_generator.h"
#include "ps2recomp/codegen_helpers.h"
#include "ps2recomp/instructions.h"
#include "ps2recomp/types.h"
#include <fmt/format.h>
#include <sstream>
#include <cmath>

namespace ps2recomp
{
    namespace
    {
        // R5900 HI and LO are 128-bit: bits 0-63 live in ctx->hi/ctx->lo, bits 64-127 in ctx->hi1/ctx->lo1
        // (the same halves MULT1/DIV1/MFHI1 use). Word i of LO is (i < 2 ? lo : lo1) >> (32 * (i & 1)).
        const char *const kUnpackHiLoWords =
            "uint32_t mmLo[4] = {(uint32_t)ctx->lo, (uint32_t)(ctx->lo >> 32), (uint32_t)ctx->lo1, (uint32_t)(ctx->lo1 >> 32)}; \n"
            "   uint32_t mmHi[4] = {(uint32_t)ctx->hi, (uint32_t)(ctx->hi >> 32), (uint32_t)ctx->hi1, (uint32_t)(ctx->hi1 >> 32)}; \n";
        const char *const kDeclareHiLoWords = "uint32_t mmLo[4]; uint32_t mmHi[4]; \n";
        const char *const kPackHiLoWords =
            "   ctx->lo = ((uint64_t)mmLo[1] << 32) | mmLo[0]; ctx->lo1 = ((uint64_t)mmLo[3] << 32) | mmLo[2]; \n"
            "   ctx->hi = ((uint64_t)mmHi[1] << 32) | mmHi[0]; ctx->hi1 = ((uint64_t)mmHi[3] << 32) | mmHi[2]; \n";

        std::string loadLanes(const char *type, const char *name, int count, uint8_t reg)
        {
            return fmt::format("alignas(16) {} {}[{}]; _mm_store_si128((__m128i *){}, GPR_VEC(ctx, {})); \n   ",
                               type, name, count, name, reg);
        }

        enum class WordMulKind
        {
            Mult,
            Add,
            Sub
        };

        // PMULTW/PMULTUW/PMADDW/PMADDUW/PMSUBW: words 0 and 2 of rs/rt only. Each 64-bit result (or HI:LO
        // accumulator) goes to its own pipeline: word 0 -> LO/HI bits 0-63, word 2 -> bits 64-127, each half
        // sign-extended from 32 bits; rd gets the two 64-bit results.
        std::string emitWordMultiply(const Instruction &inst, bool isSigned, WordMulKind kind)
        {
            const char *cast = isSigned ? "(int64_t)" : "(uint64_t)(uint32_t)";
            std::string out = "{ " + loadLanes("int32_t", "mmS", 4, inst.rs) + loadLanes("int32_t", "mmT", 4, inst.rt);
            out += fmt::format("uint64_t mmP0 = (uint64_t)({0}mmS[0] * {0}mmT[0]); \n"
                               "   uint64_t mmP1 = (uint64_t)({0}mmS[2] * {0}mmT[2]); \n",
                               cast);
            if (kind != WordMulKind::Mult)
            {
                const char op = kind == WordMulKind::Add ? '+' : '-';
                out += fmt::format("   mmP0 = Ps2HiLoToU64(ctx->hi, ctx->lo) {0} mmP0; \n"
                                   "   mmP1 = Ps2HiLoToU64(ctx->hi1, ctx->lo1) {0} mmP1; \n",
                                   op);
            }
            out += fmt::format("   ctx->lo = Ps2SignExt32ToU64((uint32_t)mmP0); ctx->hi = Ps2SignExt32ToU64((uint32_t)(mmP0 >> 32)); \n"
                               "   ctx->lo1 = Ps2SignExt32ToU64((uint32_t)mmP1); ctx->hi1 = Ps2SignExt32ToU64((uint32_t)(mmP1 >> 32)); \n"
                               "   SET_GPR_VEC(ctx, {}, _mm_set_epi64x((long long)mmP1, (long long)mmP0)); }}",
                               inst.rd);
            return out;
        }

        // PDIVW/PDIVUW: rs.w0 / rt.w0 -> LO/HI bits 0-63, rs.w2 / rt.w2 -> bits 64-127 (sign-extended 32-bit
        // quotient and remainder). rd is not written. Division by zero and INT_MIN / -1 match DIV/DIVU.
        std::string emitWordDivide(const Instruction &inst, bool isSigned)
        {
            std::string out = "{ " + loadLanes("int32_t", "mmS", 4, inst.rs) + loadLanes("int32_t", "mmT", 4, inst.rt);
            const char *const loNames[2] = {"ctx->lo", "ctx->lo1"};
            const char *const hiNames[2] = {"ctx->hi", "ctx->hi1"};
            for (int lane = 0; lane < 2; ++lane)
            {
                const int w = lane * 2;
                if (isSigned)
                {
                    out += fmt::format(
                        "{{ int32_t n = mmS[{0}], d = mmT[{0}], q, r; \n"
                        "     if (d == 0) {{ q = (n < 0) ? 1 : -1; r = n; }} \n"
                        "     else if (d == -1 && n == INT32_MIN) {{ q = INT32_MIN; r = 0; }} \n"
                        "     else {{ q = n / d; r = n % d; }} \n"
                        "     {1} = Ps2SignExt32ToU64((uint32_t)q); {2} = Ps2SignExt32ToU64((uint32_t)r); }} \n   ",
                        w, loNames[lane], hiNames[lane]);
                }
                else
                {
                    out += fmt::format(
                        "{{ uint32_t n = (uint32_t)mmS[{0}], d = (uint32_t)mmT[{0}], q, r; \n"
                        "     if (d == 0) {{ q = 0xFFFFFFFFu; r = n; }} else {{ q = n / d; r = n % d; }} \n"
                        "     {1} = Ps2SignExt32ToU64(q); {2} = Ps2SignExt32ToU64(r); }} \n   ",
                        w, loNames[lane], hiNames[lane]);
                }
            }
            out += "}";
            return out;
        }

        enum class HalfMulKind
        {
            Mult,
            Add,
            Sub,
            HorizontalAdd,
            HorizontalSub
        };

        // Halfword multiplies: product i = rs.h[i] * rt.h[i] (signed 32-bit). Products 0,1 -> LO.w0,w1;
        // 2,3 -> HI.w0,w1; 4,5 -> LO.w2,w3; 6,7 -> HI.w2,w3. rd = {LO.w0, HI.w0, LO.w2, HI.w2}.
        // PHMADH/PHMSBH: pair k gives p[2k+1] +/- p[2k] in the even word of its LO/HI slot and rd.w[k]; the odd
        // word gets p[2k+1] (PHMADH) or ~p[2k+1] (PHMSBH), as measured on hardware (PCSX2 MMI.cpp).
        std::string emitHalfwordMultiply(const Instruction &inst, HalfMulKind kind)
        {
            std::string out = "{ " + loadLanes("int16_t", "mmS", 8, inst.rs) + loadLanes("int16_t", "mmT", 8, inst.rt);
            out += "uint32_t mmP[8]; for (int mmI = 0; mmI < 8; ++mmI) mmP[mmI] = (uint32_t)((int32_t)mmS[mmI] * (int32_t)mmT[mmI]); \n   ";
            const bool accumulate = kind == HalfMulKind::Add || kind == HalfMulKind::Sub;
            out += accumulate ? kUnpackHiLoWords : kDeclareHiLoWords;
            if (kind == HalfMulKind::HorizontalAdd || kind == HalfMulKind::HorizontalSub)
            {
                const bool add = kind == HalfMulKind::HorizontalAdd;
                for (int k = 0; k < 4; ++k)
                {
                    const char *dest = (k & 1) ? "mmHi" : "mmLo";
                    const int w = (k >> 1) * 2;
                    out += fmt::format("   {0}[{1}] = mmP[{2}] {3} mmP[{4}]; {0}[{5}] = {6}mmP[{2}]; \n",
                                       dest, w, 2 * k + 1, add ? '+' : '-', 2 * k, w + 1, add ? "" : "~");
                }
            }
            else
            {
                for (int i = 0; i < 8; ++i)
                {
                    const int g = i >> 1;
                    const char *dest = (g & 1) ? "mmHi" : "mmLo";
                    const int w = ((g >> 1) << 1) | (i & 1);
                    if (kind == HalfMulKind::Mult)
                        out += fmt::format("   {}[{}] = mmP[{}]; \n", dest, w, i);
                    else
                        out += fmt::format("   {0}[{1}] = {0}[{1}] {2} mmP[{3}]; \n", dest, w, kind == HalfMulKind::Add ? '+' : '-', i);
                }
            }
            out += kPackHiLoWords;
            out += fmt::format("   SET_GPR_VEC(ctx, {}, _mm_set_epi32((int)mmHi[2], (int)mmLo[2], (int)mmHi[0], (int)mmLo[0])); }}",
                               inst.rd);
            return out;
        }
    }

    std::string CodeGenerator::translateMMI0Instruction(const Instruction &inst)
    {
        uint8_t subfunc = inst.sa;
        uint8_t rs = inst.rs;
        uint8_t rt = inst.rt;
        uint8_t rd = inst.rd;
        switch (subfunc)
        {
        case MMI0_PADDW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PADDW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PSUBW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PSUBW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PCGTW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PCGTW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PMAXW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMAXW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PADDH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PADDH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PSUBH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PSUBH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PCGTH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PCGTH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PMAXH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMAXH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PADDB:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PADDB(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PSUBB:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PSUBB(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PCGTB:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PCGTB(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PADDSW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PADDSW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PSUBSW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PSUBSW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PEXTLW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PEXTLW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PPACW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PPACW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PADDSH:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_adds_epi16(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PSUBSH:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_subs_epi16(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PEXTLH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PEXTLH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PPACH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PPACH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PADDSB:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_adds_epi8(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PSUBSB:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_subs_epi8(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PEXTLB:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PEXTLB(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PPACB:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PPACB(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI0_PEXT5:
            return translatePEXT5(inst);
        case MMI0_PPAC5:
            return translatePPAC5(inst);
        default:
            return emitUnhandledInstruction(inst, fmt::format("Unhandled MMI0 instruction: function 0x{:X}", subfunc));
        }
    }


    std::string CodeGenerator::translateMMI1Instruction(const Instruction &inst)
    {
        uint8_t subfunc = inst.sa;
        uint8_t rs = inst.rs;
        uint8_t rt = inst.rt;
        uint8_t rd = inst.rd;
        switch (subfunc)
        {
        case MMI1_PABSW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PABSW(GPR_VEC(ctx, {})));", rd, rt); // PABSW rd, rt
        case MMI1_PCEQW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PCEQW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PMINW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMINW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PADSBH:
            return translatePADSBH(inst);
        case MMI1_PABSH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PABSH(GPR_VEC(ctx, {})));", rd, rt); // PABSH rd, rt
        case MMI1_PCEQH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PCEQH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PMINH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMINH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PCEQB:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PCEQB(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PADDUW:
            return fmt::format(
                "SET_GPR_VEC(ctx, {}, ps2_paddu32(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PSUBUW:
            return fmt::format(
                "SET_GPR_VEC(ctx, {}, ps2_psubu32(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PEXTUW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PEXTUW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PADDUH:
            // PADDUH/PSUBUH saturate to 0..0xFFFF (unsigned), like PADDUB/PSUBUB.
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_adds_epu16(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PSUBUH:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_subs_epu16(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PEXTUH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PEXTUH(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PADDUB:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_adds_epu8(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PSUBUB:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_subs_epu8(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_PEXTUB:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PEXTUB(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI1_QFSRV:
            return translateQFSRV(inst);
        default:
            return emitUnhandledInstruction(inst, fmt::format("Unhandled MMI1 instruction: function 0x{:X}", subfunc));
        }
    }


    std::string CodeGenerator::translateMMI2Instruction(const Instruction &inst)
    {
        uint8_t subfunc = inst.sa;
        uint8_t rs = inst.rs;
        uint8_t rt = inst.rt;
        uint8_t rd = inst.rd;
        switch (subfunc)
        {
        case MMI2_PMADDW:
            return translatePMADDW(inst);
        case MMI2_PSLLVW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PSLLVW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI2_PSRLVW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PSRLVW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI2_PMSUBW:
            return translatePMSUBW(inst);
        case MMI2_PMFHI:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_set_epi64x((long long)ctx->hi1, (long long)ctx->hi));", rd); // all 128 bits of HI
        case MMI2_PMFLO:
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_set_epi64x((long long)ctx->lo1, (long long)ctx->lo));", rd); // all 128 bits of LO
        case MMI2_PINTH:
            // PINTH: rd.h[2i] = rt.h[i], rd.h[2i+1] = rs.h[4+i] (upper half of rs interleaved with lower half of rt).
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_unpacklo_epi16(GPR_VEC(ctx, {}), _mm_srli_si128(GPR_VEC(ctx, {}), 8)));", rd, rt, rs);
        case MMI2_PMULTW:
            return translatePMULTW(inst);
        case MMI2_PDIVW:
            return translatePDIVW(inst);
        case MMI2_PCPYLD:
            return translatePCPYLD(inst);
        case MMI2_PAND:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PAND(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI2_PXOR:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PXOR(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI2_PMADDH:
            return translatePMADDH(inst);
        case MMI2_PHMADH:
            return translatePHMADH(inst);
        case MMI2_PMSUBH:
            return translatePMSUBH(inst);
        case MMI2_PHMSBH:
            return translatePHMSBH(inst);
        case MMI2_PEXEH:
            return translatePEXEH(inst);
        case MMI2_PREVH:
            return translatePREVH(inst);
        case MMI2_PMULTH:
            return translatePMULTH(inst);
        case MMI2_PDIVBW:
            return translatePDIVBW(inst);
        case MMI2_PEXEW:
            return translatePEXEW(inst);
        case MMI2_PROT3W:
            return translatePROT3W(inst);
        default:
            return emitUnhandledInstruction(inst, fmt::format("Unhandled MMI2 instruction: function 0x{:X}", subfunc));
        }
    }


    std::string CodeGenerator::translateMMI3Instruction(const Instruction &inst)
    {
        uint8_t subfunc = inst.sa;
        uint8_t rs = inst.rs;
        uint8_t rt = inst.rt;
        uint8_t rd = inst.rd;
        switch (subfunc)
        {
        case MMI3_PMADDUW:
            return translatePMADDUW(inst);
        case MMI3_PSRAVW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PSRAVW(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI3_PMTHI:
            return translatePMTHI(inst);
        case MMI3_PMTLO:
            return translatePMTLO(inst);
        case MMI3_PINTEH:
            // PINTEH: rd.h[2i] = rt.h[2i], rd.h[2i+1] = rs.h[2i] (even halfwords of both, interleaved).
            return fmt::format("SET_GPR_VEC(ctx, {}, _mm_or_si128(_mm_and_si128(GPR_VEC(ctx, {}), _mm_set1_epi32(0xFFFF)), _mm_slli_epi32(GPR_VEC(ctx, {}), 16)));", rd, rt, rs);
        case MMI3_PMULTUW:
            return translatePMULTUW(inst);
        case MMI3_PDIVUW:
            return translatePDIVUW(inst);
        case MMI3_PCPYUD:
            return translatePCPYUD(inst);
        case MMI3_POR:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_POR(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI3_PNOR:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PNOR(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));", rd, rs, rt);
        case MMI3_PEXCH:
            return translatePEXCH(inst);
        case MMI3_PCPYH:
            return translatePCPYH(inst);
        case MMI3_PEXCW:
            return translatePEXCW(inst);
        default:
            return emitUnhandledInstruction(inst, fmt::format("Unhandled MMI3 instruction: function 0x{:X}", subfunc));
        }
    }


    std::string CodeGenerator::translatePMFHLInstruction(const Instruction &inst)
    {
        uint8_t subfunc = inst.sa;
        switch (subfunc)
        {
        case PMFHL_LW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMFHL_LW(ctx));", inst.rd);
        case PMFHL_UW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMFHL_UW(ctx));", inst.rd);
        case PMFHL_SLW:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMFHL_SLW(ctx));", inst.rd);
        case PMFHL_LH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMFHL_LH(ctx));", inst.rd);
        case PMFHL_SH:
            return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PMFHL_SH(ctx));", inst.rd);
        default:
            return emitUnhandledInstruction(inst, fmt::format("Unhandled PMFHL instruction: function 0x{:X}", subfunc));
        }
    }


    std::string CodeGenerator::translatePMTHLInstruction(const Instruction &inst)
    {
        uint8_t subfunc = inst.sa;
        switch (subfunc)
        {
        case PMFHL_LW:
            return fmt::format("PS2_PMTHL_LW(ctx, GPR_VEC(ctx, {}));", inst.rs);
        default:
            return emitUnhandledInstruction(inst, fmt::format("Unhandled PMTHL instruction: function 0x{:X}", subfunc));
        }
    }


    std::string CodeGenerator::translatePEXT5(const Instruction &inst)
    {
        return fmt::format(
            "{{ __m128i rt = GPR_VEC(ctx, {}); \n"
            "   __m128i m1 = _mm_set1_epi32(0x0000001F); \n"
            "   __m128i m2 = _mm_set1_epi32(0x000003E0); \n"
            "   __m128i m3 = _mm_set1_epi32(0x00007C00); \n"
            "   __m128i m4 = _mm_set1_epi32(0x00008000); \n"
            "   __m128i a1 = _mm_slli_epi32(_mm_and_si128(rt, m1), 3); \n"
            "   __m128i a2 = _mm_slli_epi32(_mm_and_si128(rt, m2), 6); \n"
            "   __m128i a3 = _mm_slli_epi32(_mm_and_si128(rt, m3), 9); \n"
            "   __m128i a4 = _mm_slli_epi32(_mm_and_si128(rt, m4), 16); \n"
            "   SET_GPR_VEC(ctx, {}, _mm_or_si128(_mm_or_si128(a1, a2), _mm_or_si128(a3, a4))); }}",
            inst.rt, inst.rd);
    }


    std::string CodeGenerator::translatePPAC5(const Instruction &inst)
    {
        return fmt::format(
            "{{ __m128i rt = GPR_VEC(ctx, {}); \n"
            "   __m128i m1 = _mm_set1_epi32(0x0000001F); \n"
            "   __m128i m2 = _mm_set1_epi32(0x000003E0); \n"
            "   __m128i m3 = _mm_set1_epi32(0x00007C00); \n"
            "   __m128i m4 = _mm_set1_epi32(0x00008000); \n"
            "   __m128i a1 = _mm_and_si128(_mm_srli_epi32(rt, 3), m1); \n"
            "   __m128i a2 = _mm_and_si128(_mm_srli_epi32(rt, 6), m2); \n"
            "   __m128i a3 = _mm_and_si128(_mm_srli_epi32(rt, 9), m3); \n"
            "   __m128i a4 = _mm_and_si128(_mm_srli_epi32(rt, 16), m4); \n"
            "   SET_GPR_VEC(ctx, {}, _mm_or_si128(_mm_or_si128(a1, a2), _mm_or_si128(a3, a4))); }}",
            inst.rt, inst.rd);
    }


    std::string CodeGenerator::translatePADSBH(const Instruction &inst)
    {
        return fmt::format(
            "{{ __m128i rs = GPR_VEC(ctx, {}); __m128i rt = GPR_VEC(ctx, {}); \n"
            "   __m128i sub = _mm_sub_epi16(rs, rt); \n"
            "   __m128i add = _mm_add_epi16(rs, rt); \n"
            "   SET_GPR_VEC(ctx, {}, _mm_unpacklo_epi64(sub, _mm_unpackhi_epi64(add, add))); }}",
            inst.rs, inst.rt, inst.rd);
    }


    std::string CodeGenerator::translatePMADDW(const Instruction &inst)
    {
        return emitWordMultiply(inst, true, WordMulKind::Add);
    }


    std::string CodeGenerator::translatePMSUBW(const Instruction &inst)
    {
        return emitWordMultiply(inst, true, WordMulKind::Sub);
    }


    std::string CodeGenerator::translatePMULTW(const Instruction &inst)
    {
        return emitWordMultiply(inst, true, WordMulKind::Mult);
    }


    std::string CodeGenerator::translatePMADDUW(const Instruction &inst)
    {
        return emitWordMultiply(inst, false, WordMulKind::Add);
    }


    std::string CodeGenerator::translatePDIVW(const Instruction &inst)
    {
        return emitWordDivide(inst, true);
    }


    std::string CodeGenerator::translatePCPYLD(const Instruction &inst)
    {
        // PCPYLD uses rs as the upper source and rt as the lower source.
        return fmt::format("SET_GPR_VEC(ctx, {}, PS2_PCPYLD(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));",
                           inst.rd, inst.rs, inst.rt);
    }


    std::string CodeGenerator::translatePMADDH(const Instruction &inst)
    {
        return emitHalfwordMultiply(inst, HalfMulKind::Add);
    }


    std::string CodeGenerator::translatePHMADH(const Instruction &inst)
    {
        return emitHalfwordMultiply(inst, HalfMulKind::HorizontalAdd);
    }


    std::string CodeGenerator::translatePMSUBH(const Instruction &inst)
    {
        return emitHalfwordMultiply(inst, HalfMulKind::Sub);
    }


    std::string CodeGenerator::translatePHMSBH(const Instruction &inst)
    {
        return emitHalfwordMultiply(inst, HalfMulKind::HorizontalSub);
    }


    std::string CodeGenerator::translatePEXEH(const Instruction &inst)
    {
        // PEXEH: in each doubleword, rd.h0 = rt.h2, rd.h2 = rt.h0 (h1, h3 unchanged).
        return fmt::format("SET_GPR_VEC(ctx, {}, _mm_shufflelo_epi16(_mm_shufflehi_epi16(GPR_VEC(ctx, {}), _MM_SHUFFLE(3,0,1,2)), _MM_SHUFFLE(3,0,1,2)));",
                           inst.rd, inst.rt);
    }


    std::string CodeGenerator::translatePREVH(const Instruction &inst)
    {
        // PREVH: reverses the four halfwords within each doubleword (rd.h0 = rt.h3 ... rd.h4 = rt.h7 ...).
        return fmt::format("SET_GPR_VEC(ctx, {}, _mm_shufflelo_epi16(_mm_shufflehi_epi16(GPR_VEC(ctx, {}), _MM_SHUFFLE(0,1,2,3)), _MM_SHUFFLE(0,1,2,3)));",
                           inst.rd, inst.rt);
    }


    std::string CodeGenerator::translatePMULTH(const Instruction &inst)
    {
        return emitHalfwordMultiply(inst, HalfMulKind::Mult);
    }


    std::string CodeGenerator::translatePDIVBW(const Instruction &inst)
    {
        // PDIVBW: rs.w[i] / (int16_t)rt.h0 for all four words; LO.w[i] = quotient, HI.w[i] = remainder
        // (sign-extended from 16 bits). rd is not written. Edge cases follow PCSX2 MMI.cpp.
        std::string out = "{ " + loadLanes("int32_t", "mmS", 4, inst.rs) + loadLanes("int32_t", "mmT", 4, inst.rt);
        out += kDeclareHiLoWords;
        out += "   const int32_t mmD = (int16_t)mmT[0]; \n"
               "   for (int mmI = 0; mmI < 4; ++mmI) { \n"
               "       const int32_t n = mmS[mmI]; \n"
               "       if (n == INT32_MIN && mmD == -1) { mmLo[mmI] = 0x80000000u; mmHi[mmI] = 0; } \n"
               "       else if (mmD != 0) { mmLo[mmI] = (uint32_t)(n / mmD); mmHi[mmI] = (uint32_t)(int32_t)(int16_t)(n % mmD); } \n"
               "       else { mmLo[mmI] = (n < 0) ? 1u : 0xFFFFFFFFu; mmHi[mmI] = (uint32_t)(int32_t)(int16_t)n; } \n"
               "   } \n";
        out += kPackHiLoWords;
        out += "}";
        return out;
    }


    std::string CodeGenerator::translatePEXEW(const Instruction &inst)
    {
        // PEXEW: rd.w0 = rt.w2, rd.w2 = rt.w0 (w1, w3 unchanged). Not PS2_PEXEW, which swaps adjacent words.
        return fmt::format("SET_GPR_VEC(ctx, {}, _mm_shuffle_epi32(GPR_VEC(ctx, {}), _MM_SHUFFLE(3,0,1,2)));",
                           inst.rd, inst.rt);
    }


    std::string CodeGenerator::translatePROT3W(const Instruction &inst)
    {
        // PROT3W: rotates the low three words, w3 unchanged: rd = [w1, w2, w0, w3] (w0 first).
        return fmt::format("SET_GPR_VEC(ctx, {}, _mm_shuffle_epi32(GPR_VEC(ctx, {}), _MM_SHUFFLE(3,0,2,1)));",
                           inst.rd, inst.rt);
    }


    std::string CodeGenerator::translatePMULTUW(const Instruction &inst)
    {
        return emitWordMultiply(inst, false, WordMulKind::Mult);
    }


    std::string CodeGenerator::translatePDIVUW(const Instruction &inst)
    {
        return emitWordDivide(inst, false);
    }


    std::string CodeGenerator::translatePCPYUD(const Instruction &inst)
    {
        // Copies upper 64 of rs to lower 64 of rd, upper 64 of rt to upper 64 of rd
        return fmt::format("SET_GPR_VEC(ctx, {}, _mm_unpackhi_epi64(GPR_VEC(ctx, {}), GPR_VEC(ctx, {})));",
                           inst.rd, inst.rs, inst.rt); // Order matters
    }


    std::string CodeGenerator::translatePEXCH(const Instruction &inst)
    {
        // PEXCH: in each doubleword, rd.h1 = rt.h2, rd.h2 = rt.h1 (h0, h3 unchanged).
        return fmt::format("SET_GPR_VEC(ctx, {}, _mm_shufflelo_epi16(_mm_shufflehi_epi16(GPR_VEC(ctx, {}), _MM_SHUFFLE(3,1,2,0)), _MM_SHUFFLE(3,1,2,0)));",
                           inst.rd, inst.rt);
    }


    std::string CodeGenerator::translatePCPYH(const Instruction &inst)
    {
        // Parallel Copy Halfword (Broadcast lower 16 bits of each 64-bit half)
        return fmt::format("{{ __m128i src = GPR_VEC(ctx, {}); uint16_t l = _mm_extract_epi16(src, 0); uint16_t h = _mm_extract_epi16(src, 4); \n"
                           "   SET_GPR_VEC(ctx, {}, _mm_set_epi16(h,h,h,h, l,l,l,l)); }}",
                           inst.rt, inst.rd);
    }


    std::string CodeGenerator::translatePEXCW(const Instruction &inst)
    {
        // PEXCW: rd.w1 = rt.w2, rd.w2 = rt.w1 (w0, w3 unchanged).
        return fmt::format("SET_GPR_VEC(ctx, {}, _mm_shuffle_epi32(GPR_VEC(ctx, {}), _MM_SHUFFLE(3,1,2,0)));",
                           inst.rd, inst.rt);
    }


    std::string CodeGenerator::translatePMTHI(const Instruction &inst)
    {
        // PMTHI writes all 128 bits of HI.
        return fmt::format("{{ alignas(16) uint64_t mmD[2]; _mm_store_si128((__m128i *)mmD, GPR_VEC(ctx, {})); ctx->hi = mmD[0]; ctx->hi1 = mmD[1]; }}", inst.rs);
    }


    std::string CodeGenerator::translatePMTLO(const Instruction &inst)
    {
        // PMTLO writes all 128 bits of LO.
        return fmt::format("{{ alignas(16) uint64_t mmD[2]; _mm_store_si128((__m128i *)mmD, GPR_VEC(ctx, {})); ctx->lo = mmD[0]; ctx->lo1 = mmD[1]; }}", inst.rs);
    }


    std::string CodeGenerator::translateQFSRV(const Instruction &inst)
    {
        uint8_t rd = inst.rd;
        uint8_t rs = inst.rs;
        uint8_t rt = inst.rt;
        // QFSRV semantics are centralized in runtime macro helpers.
        return fmt::format("SET_GPR_VEC(ctx, {}, PS2_QFSRV(GPR_VEC(ctx, {}), GPR_VEC(ctx, {}), ctx->sa & 0x7F));",
                           rd, rs, rt);
    }

}
