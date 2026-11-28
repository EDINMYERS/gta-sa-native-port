#include "iop_ioman.h"

#include "../core/iop_cpu.h"
#include "../core/iop_memory.h"
#include "../services/iop_rpc.h"
#include "ps2x/iop/iop_host.h"
#include "ps2x/iop/ps2_path.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <system_error>

namespace ps2x::iop::detail
{
    namespace
    {
        // ioman reports failures as negated errno values.
        constexpr int32_t kEnoent = -2;
        constexpr int32_t kEio = -5;
        constexpr int32_t kEbadf = -9;
        constexpr int32_t kEfault = -14;
        constexpr int32_t kEnodev = -19;
        constexpr int32_t kEinval = -22;
        constexpr int32_t kEmfile = -24;
        constexpr int32_t kErofs = -30;

        // SCE open flags (ioman, not the EE newlib values).
        constexpr uint32_t kOpenWriteOnly = 0x0002u;
        constexpr uint32_t kOpenAppend = 0x0100u;
        constexpr uint32_t kOpenCreate = 0x0200u;
        constexpr uint32_t kOpenTruncate = 0x0400u;

        // fd 0..2 belong to the tty that stdio opens at boot.
        constexpr int32_t kFirstFileDescriptor = 3;
        constexpr size_t kMaxOpenFiles = 32u;
        constexpr size_t kMaxPathLength = 1024u;
        constexpr size_t kReadChunk = 64u * 1024u;

        // io_stat_t: mode, attr, size, ctime[8], atime[8], mtime[8], hisize.
        constexpr size_t kStatSize = 40u;
        constexpr uint32_t kStatModeRegular = 0x0010u;
        constexpr uint32_t kStatModeDirectory = 0x0020u;
        constexpr uint32_t kStatModeReadable = 0x0004u;

        bool isReadOnlyDevice(const std::string &guestPath)
        {
            const Ps2PathDevice device = parsePs2Path(guestPath).device;
            return device == Ps2PathDevice::Cdrom || device == Ps2PathDevice::Rom0;
        }

        // The host bridge only opens files for reading, so every write-type request fails.
        int32_t writeError(const std::string &guestPath)
        {
            return isReadOnlyDevice(guestPath) ? kErofs : kEio;
        }
    }

    IopIoman::IopIoman(IopMemory &memory) noexcept
        : m_memory(memory)
    {
    }

    IopIoman::IopIoman(IopHost &host, IopMemory &memory) noexcept
        : m_host(&host), m_memory(memory)
    {
    }

    void IopIoman::reset()
    {
        m_devices.clear();
        closeAllFiles();
    }

    void IopIoman::closeAllFiles()
    {
        if (m_host)
        {
            for (const auto &[fd, file] : m_files)
            {
                (void)fd;
                m_host->closeHostFile(file.handle);
            }
        }
        m_files.clear();
    }

    uint64_t IopIoman::openHostFile(const std::string &guestPath, uint64_t &size)
    {
        size = 0u;
        if (!m_host)
            return 0u;

        // Same cdrom0:/host0:/mc0: mapping (";1" stripped, '\\' folded) the IRX loader uses.
        const std::string translated = m_host->translateGuestPath(guestPath);
        if (translated.empty())
            return 0u;

        const uint64_t handle = m_host->openHostFile(translated);
        if (handle == 0u)
            return 0u;
        if (!m_host->hostFileSize(handle, size))
        {
            m_host->closeHostFile(handle);
            return 0u;
        }
        return handle;
    }

    int32_t IopIoman::openFile(uint32_t nameAddress, uint32_t flags)
    {
        if (nameAddress == 0u)
            return kEinval;
        const std::string name = m_memory.readString(nameAddress, kMaxPathLength);
        if (name.empty())
            return kEnoent;
        if (!m_host)
            return kEnodev;
        if ((flags & (kOpenWriteOnly | kOpenAppend | kOpenCreate | kOpenTruncate)) != 0u)
            return writeError(name);
        if (m_files.size() >= kMaxOpenFiles)
            return kEmfile;

        uint64_t size = 0u;
        const uint64_t handle = openHostFile(name, size);
        if (handle == 0u)
            return kEnoent;

        int32_t fd = kFirstFileDescriptor;
        while (m_files.count(fd) != 0u)
            ++fd;
        m_files[fd] = {handle, size, 0u};
        return fd;
    }

    int32_t IopIoman::readFile(int32_t fd, uint32_t buffer, uint32_t size)
    {
        const auto found = m_files.find(fd);
        if (found == m_files.end() || !m_host)
            return kEbadf;
        if (size == 0u)
            return 0;
        if (buffer == 0u)
            return kEfault;

        OpenFile &file = found->second;
        const uint64_t available = file.position < file.size ? file.size - file.position : 0u;
        const uint64_t wanted = std::min<uint64_t>({available, size,
                                                    static_cast<uint64_t>(std::numeric_limits<int32_t>::max())});
        std::vector<uint8_t> chunk(static_cast<size_t>(std::min<uint64_t>(wanted, kReadChunk)));
        uint64_t done = 0u;
        while (done < wanted)
        {
            const size_t request = static_cast<size_t>(std::min<uint64_t>(wanted - done, chunk.size()));
            size_t bytesRead = 0u;
            if (!m_host->readHostFile(file.handle, file.position, chunk.data(), request, bytesRead))
                return done != 0u ? static_cast<int32_t>(done) : kEio;
            if (bytesRead == 0u)
                break;
            if (!m_memory.writeRam(buffer + static_cast<uint32_t>(done), chunk.data(), bytesRead))
                return done != 0u ? static_cast<int32_t>(done) : kEfault;
            done += bytesRead;
            file.position += bytesRead;
            if (bytesRead < request)
                break;
        }
        return static_cast<int32_t>(done);
    }

    int32_t IopIoman::writeFile(int32_t fd, uint32_t buffer, uint32_t size)
    {
        // Every file this bridge opens is read-only; stdout/stderr text goes to the host log.
        if (m_files.count(fd) != 0u)
            return kEbadf;
        if ((fd == 1 || fd == 2) && m_host)
        {
            std::string text;
            const uint32_t length = std::min<uint32_t>(size, 4096u);
            text.reserve(length);
            for (uint32_t i = 0u; i < length; ++i)
                text.push_back(static_cast<char>(m_memory.read8(buffer + i)));
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
                text.pop_back();
            if (!text.empty())
                m_host->log(LogLevel::Info, "[IOP ioman] " + text);
            return static_cast<int32_t>(size);
        }
        return kEbadf;
    }

    int32_t IopIoman::seekFile(int32_t fd, int32_t offset, uint32_t whence)
    {
        const auto found = m_files.find(fd);
        if (found == m_files.end())
            return kEbadf;

        OpenFile &file = found->second;
        int64_t base = 0;
        switch (whence)
        {
        case 0u: // SEEK_SET
            base = 0;
            break;
        case 1u: // SEEK_CUR
            base = static_cast<int64_t>(file.position);
            break;
        case 2u: // SEEK_END
            base = static_cast<int64_t>(file.size);
            break;
        default:
            return kEinval;
        }

        const int64_t position = base + offset;
        if (position < 0 || position > std::numeric_limits<int32_t>::max())
            return kEinval;
        file.position = static_cast<uint64_t>(position);
        return static_cast<int32_t>(position);
    }

    int32_t IopIoman::getStat(uint32_t nameAddress, uint32_t statAddress)
    {
        if (nameAddress == 0u || statAddress == 0u)
            return kEinval;
        const std::string name = m_memory.readString(nameAddress, kMaxPathLength);
        if (!m_host)
            return kEnodev;

        uint32_t mode = 0u;
        uint64_t size = 0u;
        const uint64_t handle = openHostFile(name, size);
        if (handle != 0u)
        {
            m_host->closeHostFile(handle);
            mode = kStatModeRegular | kStatModeReadable;
        }
        else
        {
            const std::string translated = m_host->translateGuestPath(name);
            std::error_code error;
            if (translated.empty() || !std::filesystem::is_directory(std::filesystem::path(translated), error))
                return kEnoent;
            mode = kStatModeDirectory | kStatModeReadable;
        }

        if (!m_memory.zeroRam(statAddress, kStatSize))
            return kEfault;
        m_memory.write32(statAddress, mode);
        m_memory.write32(statAddress + 8u, static_cast<uint32_t>(size));
        m_memory.write32(statAddress + 36u, static_cast<uint32_t>(size >> 32u));
        return 0;
    }

    bool IopIoman::dispatchImport(uint16_t ordinal, IopCpuState &cpu, IopGuestExecutor &executor)
    {
        constexpr size_t kMaxDevices = 16u;
        const uint32_t a0 = cpu.gpr[4];
        const uint32_t a1 = cpu.gpr[5];
        const uint32_t a2 = cpu.gpr[6];
        const auto setV0 = [&](uint32_t value)
        {
            cpu.gpr[2] = value;
        };
        const auto setResult = [&](int32_t value)
        {
            cpu.gpr[2] = static_cast<uint32_t>(value);
        };
        const auto pathWriteError = [&](uint32_t nameAddress)
        {
            setResult(nameAddress != 0u ? writeError(m_memory.readString(nameAddress, kMaxPathLength)) : kEinval);
        };

        switch (ordinal)
        {
        case 4: // open(name, flags, mode)
            setResult(openFile(a0, a1));
            return true;
        case 5: // close(fd)
        {
            const auto found = m_files.find(static_cast<int32_t>(a0));
            if (found == m_files.end())
            {
                setResult(kEbadf);
                return true;
            }
            if (m_host)
                m_host->closeHostFile(found->second.handle);
            m_files.erase(found);
            setResult(0);
            return true;
        }
        case 6: // read(fd, buffer, size)
            setResult(readFile(static_cast<int32_t>(a0), a1, a2));
            return true;
        case 7: // write(fd, buffer, size)
            setResult(writeFile(static_cast<int32_t>(a0), a1, a2));
            return true;
        case 8: // lseek(fd, offset, whence)
            setResult(seekFile(static_cast<int32_t>(a0), static_cast<int32_t>(a1), a2));
            return true;
        case 9: // ioctl(fd, command, argument)
            setResult(m_files.count(static_cast<int32_t>(a0)) != 0u ? kEinval : kEbadf);
            return true;
        case 10: // remove(name)
        case 11: // mkdir(name)
        case 12: // rmdir(name)
        case 17: // chstat(name, stat, mask)
        case 18: // format(device)
            pathWriteError(a0);
            return true;
        case 13: // dopen(name): directory listing is not bridged
            setResult(kEnoent);
            return true;
        case 14: // dclose(fd)
        case 15: // dread(fd, dirent)
            setResult(kEbadf);
            return true;
        case 16: // getstat(name, stat)
            setResult(getStat(a0, a1));
            return true;
        case 20: // AddDrv
        {
            if (a0 == 0u || m_devices.size() >= kMaxDevices)
            {
                setV0(0xFFFFFFFFu);
                return true;
            }

            const uint32_t nameAddress = m_memory.read32(a0);
            const uint32_t operations = m_memory.read32(a0 + 16u);
            const std::string name = m_memory.readString(nameAddress, 64u);
            if (nameAddress == 0u || operations == 0u || name.empty())
            {
                setV0(0xFFFFFFFFu);
                return true;
            }

            m_devices.push_back({a0, cpu.gpr[28], name});
            const uint32_t init = m_memory.read32(operations);
            if (init != 0u)
            {
                const int32_t result = static_cast<int32_t>(
                    executor.executeGuestFunction(init, a0, 0u, 0u, 0u, cpu.gpr[28]));
                if (result < 0)
                {
                    m_devices.pop_back();
                    setV0(0xFFFFFFFFu);
                    return true;
                }
            }

            setV0(0u);
            return true;
        }
        case 21: // DelDrv
        {
            const std::string name = m_memory.readString(a0, 64u);
            const auto device = std::find_if(
                m_devices.begin(), m_devices.end(),
                [&](const Device &candidate)
                { return candidate.name == name; });
            if (device == m_devices.end())
            {
                setV0(0xFFFFFFFFu);
                return true;
            }

            const uint32_t operations = m_memory.read32(device->address + 16u);
            const uint32_t deinit = operations != 0u ? m_memory.read32(operations + 4u) : 0u;
            if (deinit != 0u)
                (void)executor.executeGuestFunction(deinit, device->address, 0u, 0u, 0u, device->gp);
            m_devices.erase(device);
            setV0(0u);
            return true;
        }
        default:
            return false;
        }
    }
}
