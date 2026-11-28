#pragma once

#include <cstdint>
#include <map>
#include <set>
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
        ~IopIoman();
        IopIoman(const IopIoman &) = delete;
        IopIoman &operator=(const IopIoman &) = delete;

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
            bool readOnlyDevice = false;
        };

        // A descriptor served by a driver an IRX registered with AddDrv; file is its iop_file_t in IOP RAM.
        struct GuestFile
        {
            uint32_t device = 0u;
            uint32_t gp = 0u;
            uint32_t file = 0u;
        };

        [[nodiscard]] const Device *findGuestDevice(const std::string &path, uint32_t &unit, size_t &colon) const;
        [[nodiscard]] uint32_t deviceOperation(uint32_t deviceAddress, uint32_t offset) const;
        // Runs a path operation (open/remove/mkdir/rmdir/dopen/getstat/chstat/format) on a guest driver.
        // Returns false when the path's device was not registered with AddDrv.
        [[nodiscard]] bool guestPathOperation(uint16_t ordinal, uint32_t nameAddress, uint32_t a1, uint32_t a2,
                                              IopGuestExecutor &executor, int32_t &result);
        // Runs a descriptor operation on a guest driver. Returns false when fd is not a guest descriptor.
        [[nodiscard]] bool guestFileOperation(int32_t fd, uint32_t offset, uint32_t a1, uint32_t a2,
                                              IopGuestExecutor &executor, int32_t &result);
        [[nodiscard]] int32_t nextDescriptor() const;
        void logPathFailure(const char *operation, const std::string &guestPath, int32_t error);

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
        std::map<int32_t, GuestFile> m_guestFiles;
        std::set<std::string> m_loggedFailures;
    };
}
