#include "iop_ioman.h"

#include "../core/iop_cpu.h"
#include "../core/iop_memory.h"
#include "../services/iop_rpc.h"
#include "ps2x/iop/iop_host.h"
#include "ps2x/iop/ps2_path.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>

namespace ps2x::iop::detail
{
    namespace
    {
        // ioman reports failures as negated errno values.
        constexpr int32_t kEnoent = -2;
        constexpr int32_t kEio = -5;
        constexpr int32_t kEbadf = -9;
        constexpr int32_t kEnomem = -12;
        constexpr int32_t kEfault = -14;
        constexpr int32_t kEnodev = -19;
        constexpr int32_t kEinval = -22;
        constexpr int32_t kEmfile = -24;
        constexpr int32_t kErofs = -30;

        // SCE open flags (ioman, not the EE newlib values).
        constexpr uint32_t kOpenAccessMask = 0x0003u; // RDONLY 1, WRONLY 2, RDWR 3
        constexpr uint32_t kOpenWriteOnly = 0x0002u;
        constexpr uint32_t kOpenDirectory = 0x0008u;
        constexpr uint32_t kOpenAppend = 0x0100u;
        constexpr uint32_t kOpenCreate = 0x0200u;
        constexpr uint32_t kOpenTruncate = 0x0400u;

        // iop_device_t: name, type, version, desc, ops (+16).
        constexpr uint32_t kDeviceOpsOffset = 16u;
        // iop_device_ops_t (old ioman / iomanX share the first 17 slots).
        constexpr uint32_t kOpFormat = 8u;
        constexpr uint32_t kOpOpen = 12u;
        constexpr uint32_t kOpClose = 16u;
        constexpr uint32_t kOpRead = 20u;
        constexpr uint32_t kOpWrite = 24u;
        constexpr uint32_t kOpLseek = 28u;
        constexpr uint32_t kOpIoctl = 32u;
        constexpr uint32_t kOpRemove = 36u;
        constexpr uint32_t kOpMkdir = 40u;
        constexpr uint32_t kOpRmdir = 44u;
        constexpr uint32_t kOpDopen = 48u;
        constexpr uint32_t kOpDclose = 52u;
        constexpr uint32_t kOpDread = 56u;
        constexpr uint32_t kOpGetstat = 60u;
        constexpr uint32_t kOpChstat = 64u;
        // iop_file_t: mode, unit, device, privdata (16 bytes); padded for iomanX's extra fields.
        constexpr uint32_t kFileStructSize = 32u;

        constexpr size_t kMaxFailureLogs = 64u;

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

    IopIoman::~IopIoman()
    {
        closeAllFiles();
    }

    void IopIoman::reset()
    {
        m_devices.clear();
        closeAllFiles();
    }

    const IopIoman::Device *IopIoman::findGuestDevice(const std::string &path, uint32_t &unit, size_t &colon) const
    {
        unit = 0u;
        colon = path.find(':');
        if (colon == std::string::npos || colon == 0u || m_devices.empty())
            return nullptr;

        // "mc0:" -> device "mc", unit 0; ioman strips the trailing unit digits.
        size_t nameEnd = colon;
        while (nameEnd > 0u && path[nameEnd - 1u] >= '0' && path[nameEnd - 1u] <= '9')
            --nameEnd;
        if (nameEnd == 0u)
            return nullptr;
        for (size_t i = nameEnd; i < colon; ++i)
            unit = unit * 10u + static_cast<uint32_t>(path[i] - '0');

        const std::string deviceName = path.substr(0u, nameEnd);
        const auto device = std::find_if(
            m_devices.begin(), m_devices.end(),
            [&](const Device &candidate)
            { return candidate.name == deviceName; });
        return device != m_devices.end() ? &*device : nullptr;
    }

    uint32_t IopIoman::deviceOperation(uint32_t deviceAddress, uint32_t offset) const
    {
        const uint32_t operations = m_memory.read32(deviceAddress + kDeviceOpsOffset);
        return operations != 0u ? m_memory.read32(operations + offset) : 0u;
    }

    int32_t IopIoman::nextDescriptor() const
    {
        int32_t fd = kFirstFileDescriptor;
        while (m_files.count(fd) != 0u || m_guestFiles.count(fd) != 0u)
            ++fd;
        return fd;
    }

    bool IopIoman::guestPathOperation(uint16_t ordinal, uint32_t nameAddress, uint32_t a1, uint32_t a2,
                                      IopGuestExecutor &executor, int32_t &result)
    {
        if (nameAddress == 0u || m_devices.empty())
            return false;
        const std::string name = m_memory.readString(nameAddress, kMaxPathLength);
        uint32_t unit = 0u;
        size_t colon = 0u;
        const Device *device = findGuestDevice(name, unit, colon);
        if (!device)
            return false;

        uint32_t offset = 0u;
        uint32_t mode = 0u;
        switch (ordinal)
        {
        case 4:
            offset = kOpOpen;
            mode = a1;
            break;
        case 10:
            offset = kOpRemove;
            break;
        case 11:
            offset = kOpMkdir;
            break;
        case 12:
            offset = kOpRmdir;
            break;
        case 13:
            offset = kOpDopen;
            mode = kOpenDirectory;
            break;
        case 16:
            offset = kOpGetstat;
            break;
        case 17:
            offset = kOpChstat;
            break;
        case 18:
            offset = kOpFormat;
            break;
        default:
            return false;
        }

        const uint32_t function = deviceOperation(device->address, offset);
        if (function == 0u)
        {
            result = kEnodev;
            return true;
        }
        const bool opensDescriptor = ordinal == 4 || ordinal == 13;
        if (opensDescriptor && m_files.size() + m_guestFiles.size() >= kMaxOpenFiles)
        {
            result = kEmfile;
            return true;
        }

        const uint32_t file = m_memory.allocate(kFileStructSize, 16u);
        if (file == 0u || !m_memory.zeroRam(file, kFileStructSize))
        {
            result = kEnomem;
            return true;
        }
        m_memory.write32(file + 0u, mode);
        m_memory.write32(file + 4u, unit);
        m_memory.write32(file + 8u, device->address);

        // Drivers see the path after "dev<unit>:"; format gets the full device string.
        const uint32_t subPath = nameAddress + static_cast<uint32_t>(colon) + 1u;
        const uint32_t deviceAddress = device->address;
        const uint32_t gp = device->gp;
        const uint32_t pathArgument = ordinal == 18 ? nameAddress : subPath;
        // open(file, name, flags, mode), getstat(file, name, stat), chstat(file, name, stat, mask), others (file, name).
        result = static_cast<int32_t>(executor.executeGuestFunction(function, file, pathArgument, a1, a2, gp));

        if (opensDescriptor && result >= 0)
        {
            const int32_t fd = nextDescriptor();
            m_guestFiles[fd] = {deviceAddress, gp, file};
            result = fd;
            return true;
        }
        (void)m_memory.freeAllocation(file);
        return true;
    }

    bool IopIoman::guestFileOperation(int32_t fd, uint32_t offset, uint32_t a1, uint32_t a2,
                                      IopGuestExecutor &executor, int32_t &result)
    {
        const auto found = m_guestFiles.find(fd);
        if (found == m_guestFiles.end())
            return false;

        const GuestFile file = found->second;
        const uint32_t function = deviceOperation(file.device, offset);
        result = function != 0u
                     ? static_cast<int32_t>(executor.executeGuestFunction(function, file.file, a1, a2, 0u, file.gp))
                     : kEnodev;

        if (offset == kOpClose || offset == kOpDclose)
        {
            // The descriptor is released even if the driver reports an error, as ioman does.
            m_guestFiles.erase(fd);
            (void)m_memory.freeAllocation(file.file);
        }
        return true;
    }

    void IopIoman::logPathFailure(const char *operation, const std::string &guestPath, int32_t error)
    {
        if (!m_host || m_loggedFailures.size() >= kMaxFailureLogs)
            return;
        if (!m_loggedFailures.insert(std::string(operation) + '|' + guestPath).second)
            return;
        const std::string translated = m_host->translateGuestPath(guestPath);
        // A failed open is worth a warning; getstat is often just a probe.
        const LogLevel level = std::string_view(operation) == "open" ? LogLevel::Warning : LogLevel::Info;
        m_host->log(level, "[IOP ioman] " + std::string(operation) + " failed path=" + guestPath +
                                           " host=" + (translated.empty() ? std::string("<none>") : translated) +
                                           " err=" + std::to_string(error));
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
        // Guest iop_file_t blocks live in IOP RAM, which the emulator resets on its own; drivers are not called.
        m_guestFiles.clear();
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

        const bool readOnlyDevice = isReadOnlyDevice(name);
        constexpr uint32_t kModifyFlags = kOpenAppend | kOpenCreate | kOpenTruncate;
        // cdfs ignores the write bit of RDWR, so only write-only and modifying opens fail there.
        const bool rejected = readOnlyDevice
                                  ? (flags & kModifyFlags) != 0u || (flags & kOpenAccessMask) == kOpenWriteOnly
                                  : (flags & (kOpenWriteOnly | kModifyFlags)) != 0u;
        if (rejected)
        {
            const int32_t error = writeError(name);
            logPathFailure("open", name, error);
            return error;
        }
        if (m_files.size() + m_guestFiles.size() >= kMaxOpenFiles)
            return kEmfile;

        uint64_t size = 0u;
        const uint64_t handle = openHostFile(name, size);
        if (handle == 0u)
        {
            logPathFailure("open", name, kEnoent);
            return kEnoent;
        }

        const int32_t fd = nextDescriptor();
        m_files[fd] = {handle, size, 0u, readOnlyDevice};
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
        const auto found = m_files.find(fd);
        if (found != m_files.end())
            return found->second.readOnlyDevice ? kErofs : kEbadf;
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
            {
                logPathFailure("getstat", name, kEnoent);
                return kEnoent;
            }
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

        // Paths on a device an IRX registered with AddDrv (e.g. "mc" from MCMAN) go to that driver, not the host.
        int32_t guestResult = 0;
        switch (ordinal)
        {
        case 4:
        case 10:
        case 11:
        case 12:
        case 13:
        case 16:
        case 17:
        case 18:
            if (guestPathOperation(ordinal, a0, a1, a2, executor, guestResult))
            {
                setResult(guestResult);
                return true;
            }
            break;
        case 5:
        case 6:
        case 7:
        case 8:
        case 9:
        case 14:
        case 15:
        {
            static constexpr uint32_t kDescriptorOps[] = {kOpClose, kOpRead, kOpWrite, kOpLseek, kOpIoctl,
                                                          0u, 0u, 0u, 0u, kOpDclose, kOpDread};
            // close(file), read/write(file, buf, size), lseek(file, offset, whence), ioctl(file, cmd, arg),
            // dclose(file), dread(file, dirent).
            if (guestFileOperation(static_cast<int32_t>(a0), kDescriptorOps[ordinal - 5u], a1, a2, executor,
                                   guestResult))
            {
                setResult(guestResult);
                return true;
            }
            break;
        }
        default:
            break;
        }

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
            const uint32_t deviceAddress = device->address;
            const uint32_t gp = device->gp;
            m_devices.erase(device);
            // Descriptors left open on the removed driver must not call into it again.
            for (auto file = m_guestFiles.begin(); file != m_guestFiles.end();)
            {
                if (file->second.device != deviceAddress)
                {
                    ++file;
                    continue;
                }
                (void)m_memory.freeAllocation(file->second.file);
                file = m_guestFiles.erase(file);
            }
            if (deinit != 0u)
                (void)executor.executeGuestFunction(deinit, deviceAddress, 0u, 0u, 0u, gp);
            setV0(0u);
            return true;
        }
        default:
            return false;
        }
    }
}
