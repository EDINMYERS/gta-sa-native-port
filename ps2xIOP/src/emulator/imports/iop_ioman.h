#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ps2x::iop
{
    class IopHost;
}

namespace ps2x::iop::detail
{
    struct IopCpuState;
    class IopGuestExecutor;
    class IopMemory;

    class IopIoman
    {
    public:
        explicit IopIoman(IopMemory &memory) noexcept;
        // With a host, open/close/read/lseek/getstat serve read-only files through the host's guest path mapping.
        IopIoman(IopHost &host, IopMemory &memory) noexcept;

        void reset();
        [[nodiscard]] bool dispatchImport(uint16_t ordinal, IopCpuState &cpu, IopGuestExecutor &executor);

    private:
        struct Device
        {
            uint32_t address = 0u;
            uint32_t gp = 0u;
            std::string name;
        };

        struct OpenFile
        {
            uint64_t handle = 0u;
            uint64_t size = 0u;
            uint64_t position = 0u;
        };

        [[nodiscard]] int32_t openFile(uint32_t nameAddress, uint32_t flags);
        [[nodiscard]] int32_t readFile(int32_t fd, uint32_t buffer, uint32_t size);
        [[nodiscard]] int32_t writeFile(int32_t fd, uint32_t buffer, uint32_t size);
        [[nodiscard]] int32_t seekFile(int32_t fd, int32_t offset, uint32_t whence);
        [[nodiscard]] int32_t getStat(uint32_t nameAddress, uint32_t statAddress);
        [[nodiscard]] uint64_t openHostFile(const std::string &guestPath, uint64_t &size);
        void closeAllFiles();

        IopHost *m_host = nullptr;
        IopMemory &m_memory;
        std::vector<Device> m_devices;
        std::map<int32_t, OpenFile> m_files;
    };
}
