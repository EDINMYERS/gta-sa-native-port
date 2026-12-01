#pragma once

#include <cstdint>
#include <memory>
#include <optional>

namespace ps2x::iop
{
    class IopHost;
}

namespace ps2x::iop::detail
{
    struct IopCpuState;
    class IopKernel;
    class IopMemory;

    class IopCdvd
    {
    public:
        struct CompletionCallback
        {
            uint32_t address = 0u;
            uint32_t gp = 0u;
            uint32_t reason = 0u;
            // IOP cycles from the import until the command completes; 0 unless PS2X_CD_TIMING=1.
            uint64_t delayCycles = 0u;
        };

        IopCdvd(IopHost &host, IopMemory &memory, IopKernel &kernel);
        ~IopCdvd();

        IopCdvd(const IopCdvd &) = delete;
        IopCdvd &operator=(const IopCdvd &) = delete;

        void reset() noexcept;

        // Without a clock, reads complete instantly even when PS2X_CD_TIMING=1.
        [[nodiscard]] bool dispatchImport(uint16_t ordinal, IopCpuState &cpu);
        [[nodiscard]] bool dispatchImport(uint16_t ordinal, IopCpuState &cpu, uint64_t currentCycle);
        [[nodiscard]] std::optional<CompletionCallback> takeCompletionCallback() noexcept;

        // Tests: force PS2X_CD_TIMING on/off after reset(), and shrink the virtual-ISO extent limit
        // (normally 4 GiB - 2 KiB) so that multi-extent files can be tested with small files.
        void setTimingEnabledForTesting(bool enabled) noexcept;
        void setMaxExtentBytesForTesting(uint64_t bytes) noexcept;

    private:
        class Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
