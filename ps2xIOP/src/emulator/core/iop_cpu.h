#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace ps2x::iop::detail
{
    class IopMemory;

    struct IopCpuState
    {
        std::array<uint32_t, 32> gpr{};
        uint32_t hi = 0;
        uint32_t lo = 0;
        uint32_t pc = 0;
        std::array<uint32_t, 32> cop0{};
        uint32_t pendingLoadReg = 0;
        uint32_t pendingLoadValue = 0;
        bool pendingLoad = false;
        bool branchPending = false;
        uint32_t branchTarget = 0;
        bool stopped = false;
        bool yielded = false;
        bool exception = false;
    };

    class IopCpuCore
    {
    public:
        explicit IopCpuCore(IopMemory &memory) noexcept;

        [[nodiscard]] bool executeInstruction(IopCpuState &cpu);
        // The same with the word at cpu.pc, which the caller has read already.
        [[nodiscard]] bool executeInstruction(IopCpuState &cpu, uint32_t instruction);
        // Runs up to `budget` instructions that only touch registers and RAM and returns how many. It stops in front of
        // everything else (import stub, hardware address, exception, COP0, a pc outside RAM), which executeInstruction and its
        // caller then do; the state is the one executeInstruction would have left. Interrupts are the caller's business.
        [[nodiscard]] uint32_t runPlain(IopCpuState &cpu, uint32_t budget);
        // As runPlain, but does the same instructions with executeInstruction as well and compares. False: they differ
        // (the result of executeInstruction is kept).
        [[nodiscard]] bool runPlainChecked(IopCpuState &cpu, uint32_t budget, uint32_t &executed);
        void raiseException(IopCpuState &cpu, uint32_t code, uint32_t faultPc, bool delaySlot, std::optional<uint32_t> badAddress = std::nullopt) const;

    private:
        struct StoreRecord
        {
            uint32_t address; // physical, in RAM
            uint32_t size;
            uint32_t before;
        };
        template <bool Record>
        uint32_t runPlainImpl(IopCpuState &cpu, uint32_t budget, std::vector<StoreRecord> *stores);
        static void writeRegister(IopCpuState &cpu, uint32_t reg, uint32_t value, uint32_t &writtenReg);
        static void scheduleLoad(uint32_t reg, uint32_t value, bool &scheduled, uint32_t &scheduledReg, uint32_t &scheduledValue);

        IopMemory &m_memory;
    };
}
