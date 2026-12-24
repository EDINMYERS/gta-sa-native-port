#ifndef PS2RECOMP_FAST_FUNCTION_EMITTER_H
#define PS2RECOMP_FAST_FUNCTION_EMITTER_H

#include "ps2recomp/Emitters/register_cache.h"
#include "ps2recomp/code_generator.h"
#include "ps2recomp/types.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ps2recomp
{
    // The body of a function with [general].register_cache = true (FunctionEmitter writes the rest). Same instructions, order
    // and results as the plain emitter, but registers are kept in locals between labels and calls (RegisterCache), the pc is
    // stored only where something can read it, branches on constants are resolved here and code that no label or
    // fall-through reaches is left out.
    class FastFunctionEmitter
    {
    public:
        FastFunctionEmitter(CodeGenerator &codeGenerator, const Function &function, const std::vector<Instruction> &instructions,
                            const CodeGenerator::AnalysisResult &analysisResult);

        std::string emitBody();

    private:
        void openRegion();
        void closeRegion();
        void comment(const Instruction &inst, std::string_view indent, bool delaySlot = false);
        void emitInstruction(const Instruction &inst, const MemoryAccessHint &hint, bool delaySlot, std::string_view indent);
        void emitOpaque(const std::string &code, uint32_t pc, bool delaySlot, std::string_view indent);
        void emitCode(const std::string &code, uint32_t pc, bool delaySlot, bool conditionalWrite, std::string_view indent);
        void emitBranch(const Instruction &branch, const Instruction &delaySlot);
        void emitPlainBranch(const Instruction &branch, const Instruction &delaySlot, bool decoded, const std::string *delaySlotOverride);
        void emitDelaySlot(const Instruction &delaySlot, std::string_view indent);
        void emitGoto(uint32_t target, uint32_t sourcePc, bool checkpoint, std::string_view indent);
        void emitDispatch(const std::string &target, uint32_t sourcePc, uint32_t returnPc, std::string_view kind, std::string_view name);
        std::string fastText(const Instruction &inst, const MemoryAccessHint &hint) const;
        bool isLabel(uint32_t address) const;
        bool isDelaySlotLabel(uint32_t address) const;

        CodeGenerator &m_gen;
        const Function &m_function;
        const std::vector<Instruction> &m_instructions;
        const CodeGenerator::AnalysisResult &m_analysis;
        RegisterCache m_cache;
        std::string m_out;
        bool m_open = false;      // inside the braces of a region
        bool m_reachable = false; // the next instruction can be reached without a label
    };
}

#endif // PS2RECOMP_FAST_FUNCTION_EMITTER_H
