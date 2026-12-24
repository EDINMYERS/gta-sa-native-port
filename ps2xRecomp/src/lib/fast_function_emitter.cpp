#include "ps2recomp/Emitters/fast_function_emitter.h"

#include "ps2recomp/control_flow_utils.h"
#include "ps2recomp/gif_dma_kick_analyzer.h"
#include "ps2recomp/instructions.h"
#include "ps2recomp/r5900_decoder.h"
#include "runtime/ps2_address.h"

#include <algorithm>
#include <fmt/format.h>
#include <sstream>

namespace ps2recomp
{
    namespace
    {
        constexpr std::string_view kIndent = "    ";
        constexpr std::string_view kDeeper = "        ";

        enum class Condition
        {
            Always,
            Never,
            Depends,
        };

        struct BranchInfo
        {
            Condition condition = Condition::Depends;
            std::string expression;
            bool likely = false;
            bool link = false;
        };

        BranchInfo describeBranch(const Instruction &inst)
        {
            BranchInfo info;
            const auto compareZero = [&](const char *op, bool zeroResult)
            {
                if (inst.rs == 0u)
                    info.condition = zeroResult ? Condition::Always : Condition::Never;
                info.expression = fmt::format("GPR_S64(ctx, {}) {} 0", inst.rs, op);
            };
            switch (inst.opcode)
            {
            case OPCODE_BEQL:
            case OPCODE_BNEL:
                info.likely = true;
                [[fallthrough]];
            case OPCODE_BEQ:
            case OPCODE_BNE:
            {
                const bool equal = inst.opcode == OPCODE_BEQ || inst.opcode == OPCODE_BEQL;
                if (inst.rs == inst.rt)
                    info.condition = equal ? Condition::Always : Condition::Never;
                info.expression = fmt::format("GPR_U64(ctx, {}) {} GPR_U64(ctx, {})", inst.rs, equal ? "==" : "!=", inst.rt);
                break;
            }
            case OPCODE_BLEZL:
            case OPCODE_BLEZ:
                info.likely = inst.opcode == OPCODE_BLEZL;
                compareZero("<=", true);
                break;
            case OPCODE_BGTZL:
            case OPCODE_BGTZ:
                info.likely = inst.opcode == OPCODE_BGTZL;
                compareZero(">", false);
                break;
            case OPCODE_REGIMM:
                switch (inst.rt)
                {
                case REGIMM_BLTZ:
                case REGIMM_BLTZL:
                case REGIMM_BLTZAL:
                case REGIMM_BLTZALL:
                    compareZero("<", false);
                    break;
                case REGIMM_BGEZ:
                case REGIMM_BGEZL:
                case REGIMM_BGEZAL:
                case REGIMM_BGEZALL:
                    compareZero(">=", true);
                    break;
                default:
                    info.condition = Condition::Never;
                    break;
                }
                info.likely = inst.rt == REGIMM_BLTZL || inst.rt == REGIMM_BGEZL || inst.rt == REGIMM_BLTZALL || inst.rt == REGIMM_BGEZALL;
                info.link = inst.rt == REGIMM_BLTZAL || inst.rt == REGIMM_BGEZAL || inst.rt == REGIMM_BLTZALL || inst.rt == REGIMM_BGEZALL;
                break;
            case OPCODE_COP1:
                info.likely = inst.rt == COP1_BC_BCFL || inst.rt == COP1_BC_BCTL;
                info.expression = inst.rt == COP1_BC_BCF || inst.rt == COP1_BC_BCFL ? "!(ctx->fcr31 & 0x800000)" : "(ctx->fcr31 & 0x800000)";
                if (inst.rs != COP1_BC)
                    info.condition = Condition::Never;
                break;
            case OPCODE_COP2:
                info.likely = inst.rt == COP2_BC_BCFL || inst.rt == COP2_BC_BCTL;
                info.expression = inst.rt == COP2_BC_BCF || inst.rt == COP2_BC_BCFL ? "!(ctx->vu0_status & 0x1)" : "(ctx->vu0_status & 0x1)";
                if (inst.rs != COP2_BC)
                    info.condition = Condition::Never;
                break;
            default:
                info.condition = Condition::Never;
                break;
            }
            return info;
        }

        // A write of these may not happen: an overflow keeps the old value.
        bool writesConditionally(const Instruction &inst)
        {
            if (inst.opcode == OPCODE_ADDI || inst.opcode == OPCODE_DADDI)
                return true;
            if (inst.opcode != OPCODE_SPECIAL)
                return false;
            switch (inst.function)
            {
            case SPECIAL_ADD:
            case SPECIAL_SUB:
            case SPECIAL_DADD:
            case SPECIAL_DSUB:
            case SPECIAL_MOVZ:
            case SPECIAL_MOVN:
                return true;
            default:
                return false;
            }
        }

        // The vector translators select the written fields with a blend by a mask of constants. The immediate form needs no mask
        // register, and a write of all four fields needs no old value.
        std::string immediateBlends(std::string code)
        {
            constexpr std::string_view kSet = "_mm_set_epi32(";
            const size_t set = code.find(kSet);
            if (set == std::string::npos || code.find(kSet, set + 1) != std::string::npos)
                return code;
            unsigned fields = 0;
            size_t pos = set + kSet.size();
            for (int bit = 3; bit >= 0; --bit)
            {
                if (code.compare(pos, 2, "-1") == 0)
                {
                    fields |= 1u << bit;
                    pos += 2;
                }
                else if (code[pos] == '0')
                    ++pos;
                else
                    return code;
                const std::string_view next = bit ? ", " : ")";
                if (code.compare(pos, next.size(), next) != 0)
                    return code;
                pos += next.size();
            }
            const std::string maskText = "_mm_castsi128_ps(" + code.substr(set, pos - set) + ")";
            constexpr std::string_view kDeclaration = "__m128i mask = ";
            std::string useText = "_mm_castsi128_ps(mask)";
            if (set >= kDeclaration.size() && code.compare(set - kDeclaration.size(), kDeclaration.size(), kDeclaration) == 0)
            {
                size_t after = code.find_first_not_of(' ', pos + 1); // behind the semicolon
                code.erase(set - kDeclaration.size(), after - (set - kDeclaration.size()));
            }
            else
                useText = maskText;
            const size_t use = code.find(useText);
            if (use == std::string::npos || code.find(useText, use + 1) != std::string::npos)
                return code;
            size_t call = code.rfind("_mm_blendv_ps(", use);
            size_t callLength = std::string_view("_mm_blendv_ps(").size();
            if (call == std::string::npos)
            {
                call = code.rfind("PS2_VBLEND(", use);
                callLength = std::string_view("PS2_VBLEND(").size();
            }
            if (call == std::string::npos)
                return code;
            const std::string arguments = code.substr(call + callLength, use - (call + callLength)); // "old, new, "
            const size_t firstEnd = arguments.find(", ");
            const std::string rest = arguments.substr(firstEnd + 2);
            const std::string value = fields == 15u ? "(" + rest.substr(0, rest.rfind(", ")) + ")"
                                                    : fmt::format("_mm_blend_ps({}{})", arguments, fields);
            code.replace(call, use + useText.size() + 1 - call, value);
            return code;
        }
    }

    FastFunctionEmitter::FastFunctionEmitter(CodeGenerator &codeGenerator, const Function &function,
                                             const std::vector<Instruction> &instructions,
                                             const CodeGenerator::AnalysisResult &analysisResult)
        : m_gen(codeGenerator), m_function(function), m_instructions(instructions), m_analysis(analysisResult)
    {
    }

    bool FastFunctionEmitter::isLabel(uint32_t address) const
    {
        return m_analysis.entryPoints.contains(address);
    }

    // The code in front of such a label asks ctx->pc which way it was reached: every jump to it must store the pc.
    bool FastFunctionEmitter::isDelaySlotLabel(uint32_t address) const
    {
        const auto branch = std::lower_bound(m_instructions.begin(), m_instructions.end(), address - 4u,
                                             [](const Instruction &inst, uint32_t value)
                                             { return inst.address < value; });
        return branch != m_instructions.end() && branch->address == address - 4u && branch->hasDelaySlot;
    }

    void FastFunctionEmitter::openRegion()
    {
        m_cache.reset();
        m_out += "    {\n";
        m_open = true;
        m_reachable = true;
    }

    void FastFunctionEmitter::closeRegion()
    {
        if (!m_open)
            return;
        if (m_reachable)
            m_out += m_cache.flush(kIndent);
        m_out += "    }\n";
        m_open = false;
        m_reachable = false;
    }

    void FastFunctionEmitter::comment(const Instruction &inst, std::string_view indent, bool delaySlot)
    {
        if (!m_gen.m_emitInstructionComments)
            return;
        m_out += fmt::format("{}// 0x{:x}: 0x{:x}", indent, inst.address, inst.raw);
        const std::string disassembly = R5900Decoder::disassembleInstruction(inst);
        if (!disassembly.empty())
            m_out += "  " + disassembly;
        m_out += delaySlot ? " (Delay Slot)\n" : "\n";
    }

    void FastFunctionEmitter::emitOpaque(const std::string &code, uint32_t pc, bool delaySlot, std::string_view indent)
    {
        m_out += m_cache.flush(indent);
        m_out += fmt::format("{}ctx->pc = 0x{:x}u;\n", indent, pc);
        if (delaySlot)
            m_out += fmt::format("{0}ctx->in_delay_slot = true;\n{0}ctx->branch_pc = 0x{1:x}u;\n", indent, pc - 4u);
        std::istringstream lines(code);
        for (std::string line; std::getline(lines, line);)
        {
            if (!line.empty())
                m_out += std::string(indent) + line + "\n";
        }
        if (delaySlot)
            m_out += fmt::format("{}ctx->in_delay_slot = false;\n", indent);
        m_cache.forget();
    }

    void FastFunctionEmitter::emitCode(const std::string &code, uint32_t pc, bool delaySlot, bool conditionalWrite, std::string_view indent)
    {
        if (code.empty() || (code.starts_with("//") && code.find('\n') == std::string::npos))
            return;
        if (!m_cache.rewrite(code, delaySlot ? pc | 1u : pc, conditionalWrite, indent, m_out))
            emitOpaque(code, pc, delaySlot, indent);
    }

    // C++ for the instructions that can be said shorter than the plain translators do; empty: ask those.
    std::string FastFunctionEmitter::fastText(const Instruction &inst, const MemoryAccessHint &hint) const
    {
        const auto address = [&](bool quad)
        {
            if (hint.hasAddress)
                return fmt::format("0x{:X}u", quad ? hint.address & ~0xFu : hint.address);
            const std::string sum = inst.simmediate == 0u ? fmt::format("GPR_U32(ctx, {})", inst.rs)
                                                          : fmt::format("ADD32(GPR_U32(ctx, {}), {}u)", inst.rs, inst.simmediate);
            return quad ? "((" + sum + ") & ~0xFu)" : sum;
        };
        const char *const fast = hint.hasAddress && !Ps2IsSpecialAddress(hint.address) ? "FAST_" : "";
        const auto read = [&](const char *width)
        { return fmt::format("{}READ{}({})", fast, width, address(std::string_view(width) == "128")); };
        const auto write = [&](const char *width, const std::string &value)
        { return fmt::format("{}WRITE{}({}, {});", fast, width, address(std::string_view(width) == "128"), value); };

        if (!inst.isMmio)
        {
            switch (inst.opcode)
            {
            case OPCODE_LB:
                return fmt::format("SET_GPR_S32(ctx, {}, (int8_t){});", inst.rt, read("8"));
            case OPCODE_LH:
                return fmt::format("SET_GPR_S32(ctx, {}, (int16_t){});", inst.rt, read("16"));
            case OPCODE_LW:
                return fmt::format("SET_GPR_S32(ctx, {}, (int32_t){});", inst.rt, read("32"));
            case OPCODE_LBU:
                return fmt::format("SET_GPR_ZE32(ctx, {}, {});", inst.rt, read("8"));
            case OPCODE_LHU:
                return fmt::format("SET_GPR_ZE32(ctx, {}, {});", inst.rt, read("16"));
            case OPCODE_LWU:
                return fmt::format("SET_GPR_ZE32(ctx, {}, {});", inst.rt, read("32"));
            case OPCODE_LD:
                return fmt::format("SET_GPR_U64(ctx, {}, {});", inst.rt, read("64"));
            case OPCODE_LQ:
                return fmt::format("SET_GPR_VEC(ctx, {}, {});", inst.rt, read("128"));
            case OPCODE_LWC1:
                return fmt::format("ctx->f[{}] = {};", inst.rt, read("F32"));
            case OPCODE_LDC2:
                return fmt::format("ctx->vu0_vf[{}] = _mm_castsi128_ps({});", inst.rt, read("128"));
            case OPCODE_SB:
                return write("8", fmt::format("GPR_U32(ctx, {})", inst.rt));
            case OPCODE_SH:
                return write("16", fmt::format("GPR_U32(ctx, {})", inst.rt));
            case OPCODE_SW:
                return write("32", fmt::format("GPR_U32(ctx, {})", inst.rt));
            case OPCODE_SD:
                return write("64", fmt::format("GPR_U64(ctx, {})", inst.rt));
            case OPCODE_SQ:
                return write("128", fmt::format("GPR_VEC(ctx, {})", inst.rt));
            case OPCODE_SWC1:
                return write("F32", fmt::format("ctx->f[{}]", inst.rt));
            case OPCODE_SDC2:
                return write("128", fmt::format("_mm_castps_si128(ctx->vu0_vf[{}])", inst.rt));
            default:
                break;
            }
        }

        if (inst.opcode == OPCODE_SPECIAL && (inst.function == SPECIAL_MOVZ || inst.function == SPECIAL_MOVN))
        {
            // 64 bits, as on the R5900: the upper half of rd stays. (The plain translator copies all 128.)
            if (inst.rd == 0u)
                return "// NOP";
            return fmt::format("if (GPR_U64(ctx, {}) {} 0) SET_GPR_U64(ctx, {}, GPR_U64(ctx, {}));", inst.rt,
                               inst.function == SPECIAL_MOVZ ? "==" : "!=", inst.rd, inst.rs);
        }
        if (inst.opcode == OPCODE_SPECIAL && (inst.function == SPECIAL_DADDU || inst.function == SPECIAL_OR || inst.function == SPECIAL_ADDU) &&
            (inst.rs == 0u || inst.rt == 0u))
        {
            const uint32_t source = inst.rs == 0u ? inst.rt : inst.rs;
            return inst.function == SPECIAL_ADDU ? fmt::format("SET_GPR_S32(ctx, {}, GPR_U32(ctx, {}));", inst.rd, source)
                                                 : fmt::format("SET_GPR_U64(ctx, {}, GPR_U64(ctx, {}));", inst.rd, source);
        }

        if (inst.opcode == OPCODE_COP1)
        {
            const uint32_t ft = inst.rt, fs = inst.rd, fd = inst.sa;
            const auto toWord = [&](const char *op)
            { return fmt::format("ctx->f[{}] = ps2_bits_float((uint32_t)({}(ctx->f[{}])));", fd, op, fs); };
            switch (inst.rs)
            {
            case COP1_MF:
                return fmt::format("SET_GPR_U32(ctx, {}, ps2_float_bits(ctx->f[{}]));", ft, fs);
            case COP1_MT:
                return fmt::format("ctx->f[{}] = ps2_bits_float(GPR_U32(ctx, {}));", fs, ft);
            case COP1_W:
                if (inst.function == COP1_W_CVT_S)
                    return fmt::format("ctx->f[{}] = FPU_CVT_S_W((int32_t)ps2_float_bits(ctx->f[{}]));", fd, fs);
                break;
            case COP1_S:
                switch (inst.function)
                {
                case COP1_S_ROUND_W:
                    return toWord("FPU_ROUND_W_S");
                case COP1_S_TRUNC_W:
                    return toWord("FPU_TRUNC_W_S");
                case COP1_S_CEIL_W:
                    return toWord("FPU_CEIL_W_S");
                case COP1_S_FLOOR_W:
                    return toWord("FPU_FLOOR_W_S");
                case COP1_S_CVT_W:
                    return toWord("FPU_CVT_W_S");
                default:
                    break;
                }
                break;
            default:
                break;
            }
        }
        return {};
    }

    void FastFunctionEmitter::emitInstruction(const Instruction &inst, const MemoryAccessHint &hint, bool delaySlot, std::string_view indent)
    {
        std::string code;
        if (!inst.conditionalAlt)
            code = fastText(inst, hint);
        if (code.empty())
        {
            code = m_gen.translateInstruction(inst, hint);
            if (inst.opcode == OPCODE_COP2 && !inst.conditionalAlt)
                code = immediateBlends(std::move(code));
        }
        emitCode(code, inst.address, delaySlot, writesConditionally(inst), indent);
    }

    void FastFunctionEmitter::emitDelaySlot(const Instruction &delaySlot, std::string_view indent)
    {
        if (isGuestNop(delaySlot))
            return;
        comment(delaySlot, indent, true);
        emitInstruction(delaySlot, {}, true, indent);
    }

    void FastFunctionEmitter::emitGoto(uint32_t target, uint32_t sourcePc, bool checkpoint, std::string_view indent)
    {
        if (checkpoint && target <= sourcePc)
            m_out += fmt::format("{0}if (runtime->eeCheckpointDue()) {{\n{0}    ctx->pc = 0x{1:X}u;\n{0}    return;\n{0}}}\n", indent, target);
        if (isDelaySlotLabel(target))
            m_out += fmt::format("{}ctx->pc = 0x{:X}u;\n", indent, target);
        m_out += fmt::format("{}goto label_{:x};\n", indent, target);
    }

    void FastFunctionEmitter::emitDispatch(const std::string &target, uint32_t sourcePc, uint32_t returnPc, std::string_view kind, std::string_view name)
    {
        // It stores the target in ctx->pc itself and returns true only with ctx->pc == returnPc.
        m_out += fmt::format("    if (!runtime->dispatchGuestBranch(rdram, ctx, {}, 0x{:X}u, 0x{:X}u, PS2Runtime::GuestBranchKind::{}, \"{}\")) return;\n",
                             target, sourcePc, returnPc, kind, name);
    }

    void FastFunctionEmitter::emitBranch(const Instruction &branch, const Instruction &delaySlot)
    {
        const uint32_t pc = branch.address;
        const uint32_t returnPc = pc + 8u;

        if (branch.opcode == OPCODE_J || branch.opcode == OPCODE_JAL)
        {
            const bool isCall = branch.opcode == OPCODE_JAL;
            const uint32_t target = buildAbsoluteJumpTarget(pc, branch.target);
            if (isCall)
                emitCode(fmt::format("SET_GPR_U32(ctx, 31, 0x{:X}u);", returnPc), pc, false, false, kIndent);
            emitDelaySlot(delaySlot, kIndent);
            m_out += m_cache.flush(kIndent);
            if (isLabel(target))
            {
                emitGoto(target, pc, !isCall, kIndent);
                m_reachable = false;
                return;
            }
            const std::string name = isCall ? std::string{} : m_gen.getFunctionName(target);
            if (!name.empty())
            {
                m_out += fmt::format("    ctx->pc = 0x{:X}u;\n    {}(rdram, ctx, runtime); return;\n", target, name);
                m_reachable = false;
                return;
            }
            emitDispatch(fmt::format("0x{:X}u", target), pc, isCall ? returnPc : 0u, isCall ? "DirectCall" : "DirectJump", isCall ? "JAL" : "J");
            m_cache.forget();
            if (!isCall)
            {
                m_out += "    return;\n";
                m_reachable = false;
            }
            return;
        }

        if (branch.opcode == OPCODE_SPECIAL && (branch.function == SPECIAL_JR || branch.function == SPECIAL_JALR))
        {
            const bool isCall = branch.function == SPECIAL_JALR;
            const std::string jumpTarget = fmt::format("jump_target_0x{:x}", pc);
            const std::string value = m_cache.expression(fmt::format("GPR_U32(ctx, {})", branch.rs), kIndent, m_out);
            m_out += fmt::format("    const uint32_t {} = {};\n", jumpTarget, value);
            if (isCall && branch.rd != 0u)
                emitCode(fmt::format("SET_GPR_U32(ctx, {}, 0x{:X}u);", branch.rd, returnPc), pc, false, false, kIndent);
            emitDelaySlot(delaySlot, kIndent);
            m_out += m_cache.flush(kIndent);

            const auto table = m_analysis.jumpTableTargets.find(pc);
            if ((isCall || branch.rs != 31u) && table != m_analysis.jumpTableTargets.end() && !table->second.empty())
            {
                std::vector<uint32_t> targets = table->second;
                std::sort(targets.begin(), targets.end());
                targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
                m_out += fmt::format("    ctx->pc = {0};\n    switch ({0}) {{\n", jumpTarget);
                for (const uint32_t target : targets)
                    m_out += fmt::format("        case 0x{0:X}u: goto label_{0:x};\n", target);
                m_out += "        default: break;\n    }\n";
            }
            if (!isCall && branch.rs == 31u)
            {
                m_out += fmt::format("    ctx->pc = {};\n    return;\n", jumpTarget);
                m_reachable = false;
                return;
            }
            emitDispatch(jumpTarget, pc, isCall ? returnPc : 0u, isCall ? "IndirectCall" : "IndirectJump", isCall ? "JALR" : "JR");
            m_cache.forget();
            if (!isCall)
            {
                m_out += "    return;\n";
                m_reachable = false;
            }
            return;
        }

        // Conditional branches.
        const BranchInfo info = describeBranch(branch);
        const uint32_t target = pc + 4u + (static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(branch.simmediate))) << 2);
        const std::string link = fmt::format("SET_GPR_U32(ctx, 31, 0x{:X}u);", returnPc);
        const auto leave = [&](std::string_view indent)
        {
            m_out += m_cache.flush(indent);
            if (isLabel(target))
                emitGoto(target, pc, true, indent);
            else
                m_out += fmt::format("{0}ctx->pc = 0x{1:X}u;\n{0}return;\n", indent, target);
        };

        if (info.condition == Condition::Never)
        {
            if (!info.likely)
            {
                if (info.link)
                    emitCode(link, pc, false, false, kIndent);
                emitDelaySlot(delaySlot, kIndent);
            }
            return;
        }
        if (info.condition == Condition::Always)
        {
            if (info.link)
                emitCode(link, pc, false, false, kIndent);
            emitDelaySlot(delaySlot, kIndent);
            leave(kIndent);
            m_reachable = false;
            return;
        }

        std::string condition = m_cache.expression(info.expression, kIndent, m_out);
        if (info.likely)
        {
            m_out += fmt::format("    if ({}) {{\n", condition);
            const RegisterCache before = m_cache;
            if (info.link)
                emitCode(link, pc, false, false, kDeeper);
            emitDelaySlot(delaySlot, kDeeper);
            leave(kDeeper);
            m_out += "    }\n";
            m_cache = before;
            return;
        }
        if (info.link || !isGuestNop(delaySlot)) // they come after the test and may change what it looks at
        {
            const std::string taken = fmt::format("branch_taken_0x{:x}", pc);
            m_out += fmt::format("    const bool {} = {};\n", taken, condition);
            condition = taken;
        }
        if (info.link)
            emitCode(link, pc, false, false, kIndent);
        emitDelaySlot(delaySlot, kIndent);
        if (!m_gen.m_sinkRegisterStores)
            m_out += m_cache.flush(kIndent);
        m_out += fmt::format("    if ({}) {{\n", condition);
        const RegisterCache before = m_cache;
        leave(kDeeper);
        m_out += "    }\n";
        m_cache = before;
    }

    // Branches with something special about them (a label on the delay slot, a folded GIF DMA kick, a relocated call) come from
    // the plain emitter, between two regions.
    void FastFunctionEmitter::emitPlainBranch(const Instruction &branch, const Instruction &delaySlot, bool decoded, const std::string *delaySlotOverride)
    {
        closeRegion();
        m_out += fmt::format("    ctx->pc = 0x{:X}u;\n", branch.address);
        if (decoded && isLabel(delaySlot.address))
            m_out += fmt::format("label_{:x}:\n", delaySlot.address);
        m_out += delaySlotOverride ? m_gen.handleBranchDelaySlots(branch, delaySlot, m_function, m_analysis, *delaySlotOverride)
                                   : m_gen.handleBranchDelaySlots(branch, delaySlot, m_function, m_analysis);
        openRegion();
    }

    std::string FastFunctionEmitter::emitBody()
    {
        ConstantRegisterState constants;
        GifDmaKickPlan kickPlan{};
        uint32_t endPc = m_function.end;
        openRegion();

        for (size_t i = 0; i < m_instructions.size(); ++i)
        {
            const Instruction &inst = m_instructions[i];
            const bool decodedDelaySlot = inst.hasDelaySlot && i + 1 < m_instructions.size() && m_instructions[i + 1].address == inst.address + 4u;
            const bool delaySlotLabel = decodedDelaySlot && isLabel(inst.address + 4u);
            endPc = inst.hasDelaySlot ? inst.address + 8u : m_function.end;

            if (isLabel(inst.address))
            {
                constants.clear();
                closeRegion();
                m_out += fmt::format("label_{:x}:\n", inst.address);
                openRegion();
            }
            else if (!m_reachable && !delaySlotLabel)
            {
                if (decodedDelaySlot)
                    ++i;
                continue;
            }

            if (inst.hasDelaySlot)
            {
                comment(inst, kIndent);
                Instruction synthetic{};
                synthetic.address = inst.address + 4u;
                synthetic.opcode = OPCODE_SPECIAL;
                synthetic.function = SPECIAL_SLL;
                const Instruction &delaySlot = decodedDelaySlot ? m_instructions[i + 1] : synthetic;

                if (kickPlan.valid && kickPlan.completesInDelaySlot && kickPlan.branchIndex == i && decodedDelaySlot)
                {
                    const std::string code = gifDmaDelaySlotOverride(delaySlot, kickPlan, m_gen.m_emitInstructionComments);
                    emitPlainBranch(inst, delaySlot, decodedDelaySlot, &code);
                    kickPlan = {};
                }
                else if (delaySlotLabel || inst.conditionalAlt || m_gen.m_relocationCallNames.contains(inst.address))
                    emitPlainBranch(inst, delaySlot, decodedDelaySlot, nullptr);
                else
                    emitBranch(inst, delaySlot);

                if (decodedDelaySlot)
                    ++i;
                constants.clear();
                continue;
            }

            if (!kickPlan.valid)
                kickPlan = tryBuildGifDmaKickPlan(m_instructions, i, constants, m_analysis.entryPoints);
            if (kickPlan.suppresses(i))
            {
                std::ostringstream capture;
                emitGifDmaCapture(capture, kickPlan, kickPlan.slotFor(i), "");
                comment(inst, kIndent);
                // The captured values are declared here and used at the end of the sequence, in the same region.
                m_out += m_cache.flush(kIndent);
                if (!capture.str().empty())
                    m_out += "    " + capture.str();
                if (kickPlan.completesAt(i))
                {
                    m_out += fmt::format("    ctx->pc = 0x{:x}u;\n    {}\n", inst.address, gifDmaKickCall(kickPlan));
                    m_cache.forget();
                    kickPlan = {};
                }
                updateConstantRegisters(inst, constants);
                continue;
            }

            if (!isGuestNop(inst))
            {
                comment(inst, kIndent);
                emitInstruction(inst, resolveMemoryAccessHint(inst, constants), false, kIndent);
            }
            updateConstantRegisters(inst, constants);
            if (inst.conditionalAlt)
                constants.clear();
        }

        const bool fallsOut = m_reachable;
        closeRegion();
        if (fallsOut)
            m_out += fmt::format("    ctx->pc = 0x{:x}u;\n", endPc);
        return std::move(m_out);
    }
}
