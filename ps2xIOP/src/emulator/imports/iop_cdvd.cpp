#include "iop_cdvd.h"

#include "../core/iop_cpu.h"
#include "../core/iop_kernel.h"
#include "../core/iop_memory.h"
#include "../iop_emulator_const.h"
#include "ps2x/iop/cd_iso9660.h"
#include "ps2x/iop/iop_host.h"
#include "ps2x/iop/ps2_path.h"

#include <algorithm>
#include <ctime>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kSectorSize = 2048u;
        constexpr uint32_t kPrimaryVolumeDescriptorLsn = 16u;
        constexpr uint32_t kVolumeDescriptorTerminatorLsn = 17u;
        constexpr uint32_t kFirstDirectoryLsn = 20u;
        // libcdvd error codes (sceCdGetError).
        constexpr uint32_t kCdvdErrorNone = 0u;
        constexpr uint32_t kCdvdErrorRead = 0x30u;       // SCECdErREAD
        constexpr uint32_t kCdvdErrorEndOfMedia = 0x32u; // SCECdErEOM
        constexpr uint32_t kCdvdTypePs2Dvd = 0x14u;
        constexpr uint32_t kCdvdReadyComplete = 2u;      // SCECdComplete
        constexpr uint32_t kCdvdNotReady = 6u;           // SCECdNotReady
        constexpr uint32_t kCdvdStatusRead = 0x06u;      // SCECdStatRead
        constexpr uint32_t kCdvdStatusPause = 0x0Au;     // SCECdStatPause
        constexpr uint32_t kCdvdInitExit = 5u;
        constexpr uint32_t kCdvdCallbackRead = 1u;
        constexpr uint32_t kCdvdCallbackSeek = 4u;
        constexpr uint32_t kCdvdInterruptReadyBits = 0x29u;
        constexpr uint32_t kEventFlagMulti = 2u;
        constexpr uint32_t kCdvdStreamTimeout = 5000u;
        constexpr uint32_t kCdvdSyncTimeout = 15000u;
        constexpr uint32_t kCdvdmanVersion = 0x0226u;
        constexpr uint32_t kMediaModeCd = 1u; // SCECdMmodeCd
        // ISO9660 extents are 32-bit; mkisofs splits larger files into 4 GiB - 2 KiB pieces.
        constexpr uint64_t kDefaultMaxExtentBytes = 0xFFFFF800ull;
        // sceCdRMode.datapattern
        constexpr uint8_t kDataPattern2048 = 0u;
        constexpr uint8_t kDataPattern2328 = 1u;
        constexpr uint8_t kDataPattern2340 = 2u;

        bool envFlag(const char *name)
        {
            const char *value = std::getenv(name);
            return value && *value && std::strcmp(value, "0") != 0;
        }

        uint32_t alignSectors(uint64_t bytes)
        {
            return static_cast<uint32_t>(std::min<uint64_t>((bytes + kSectorSize - 1u) / kSectorSize,
                                                            std::numeric_limits<uint32_t>::max()));
        }

        uint8_t toBcd(uint32_t value)
        {
            return static_cast<uint8_t>(((value / 10u) << 4u) | (value % 10u));
        }

        void writeLe16(uint8_t *destination, uint16_t value)
        {
            destination[0] = static_cast<uint8_t>(value);
            destination[1] = static_cast<uint8_t>(value >> 8u);
        }

        void writeBe16(uint8_t *destination, uint16_t value)
        {
            destination[0] = static_cast<uint8_t>(value >> 8u);
            destination[1] = static_cast<uint8_t>(value);
        }

        void writeLe32(uint8_t *destination, uint32_t value)
        {
            for (uint32_t i = 0u; i < 4u; ++i)
                destination[i] = static_cast<uint8_t>(value >> (i * 8u));
        }

        void writeBe32(uint8_t *destination, uint32_t value)
        {
            for (uint32_t i = 0u; i < 4u; ++i)
                destination[i] = static_cast<uint8_t>(value >> ((3u - i) * 8u));
        }

        void writeBoth16(uint8_t *destination, uint16_t value)
        {
            writeLe16(destination, value);
            writeBe16(destination + 2u, value);
        }

        void writeBoth32(uint8_t *destination, uint32_t value)
        {
            writeLe32(destination, value);
            writeBe32(destination + 4u, value);
        }

        std::string lowerAscii(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(),
                           [](unsigned char ch)
                           { return static_cast<char>(std::tolower(ch)); });
            return value;
        }

        std::string isoName(const std::filesystem::path &path, bool directory)
        {
            std::string name = path.filename().string();
            for (char &character : name)
            {
                const unsigned char byte = static_cast<unsigned char>(character);
                character = byte < 0x80u ? static_cast<char>(std::toupper(byte)) : '_';
            }
            if (name.size() > 200u)
                name.resize(200u);
            if (!directory && name.find(';') == std::string::npos)
                name += ";1";
            return name;
        }

        // Files the host runtime writes into the run folder (which doubles as the CD root). They are not
        // on the disc, and because every directory is laid out before every file, a new screenshot folder
        // or memory-card save would otherwise move the LSN of every disc file from one run to the next.
        bool isHostArtifact(const std::filesystem::path &path, bool directory)
        {
            const std::string name = lowerAscii(path.filename().string());
            if (directory)
                return name == "mc0" || name == "mc1" || name == "screens" || name == "logs";
            if (name == "imgui.ini")
                return true;
            if (name.size() > 4u && name.ends_with(".log"))
                return true;
            return name.rfind("shot_", 0u) == 0u && name.ends_with(".png");
        }

        size_t directoryRecordSize(size_t identifierSize)
        {
            const size_t unpadded = 33u + identifierSize;
            return unpadded + (unpadded & 1u);
        }

        uint32_t directoryBytesFor(const std::vector<size_t> &identifierSizes)
        {
            uint64_t cursor = 0u;
            for (const size_t identifierSize : identifierSizes)
            {
                const uint64_t recordSize = directoryRecordSize(identifierSize);
                const uint64_t sectorOffset = cursor % kSectorSize;
                if (sectorOffset + recordSize > kSectorSize)
                    cursor += kSectorSize - sectorOffset;
                cursor += recordSize;
            }
            return static_cast<uint32_t>(std::max<uint64_t>(kSectorSize, alignSectors(cursor) * static_cast<uint64_t>(kSectorSize)));
        }

        size_t writeDirectoryRecord(uint8_t *destination,
                                    uint32_t lsn,
                                    uint32_t size,
                                    uint8_t flags,
                                    const uint8_t *identifier,
                                    size_t identifierSize)
        {
            const size_t recordSize = directoryRecordSize(identifierSize);
            std::memset(destination, 0, recordSize);
            destination[0] = static_cast<uint8_t>(recordSize);
            writeBoth32(destination + 2u, lsn);
            writeBoth32(destination + 10u, size);
            destination[25] = flags;
            writeBoth16(destination + 28u, 1u);
            destination[32] = static_cast<uint8_t>(identifierSize);
            std::memcpy(destination + 33u, identifier, identifierSize);
            return recordSize;
        }
    }

    class IopCdvd::Impl
    {
    public:
        struct Callback
        {
            uint32_t address = 0u;
            uint32_t gp = 0u;
        };

        struct IsoNode
        {
            std::filesystem::path hostPath;
            std::string identifier;
            size_t parent = 0u;
            bool directory = false;
            uint32_t lsn = 0u;
            uint64_t size = 0u;
            uint32_t sectors = 0u;
            uint64_t handle = 0u;
            std::vector<size_t> children;
        };

        enum class Backend
        {
            None,
            Image,       // ISO9660 image: search and read both use the image's own layout
            ImageRaw,    // image without a readable ISO9660 volume: raw reads only
            Folder,      // extracted folder: search and read both use the virtual ISO
        };

        // sceCdRMode: trycount, spindlctrl, datapattern, pad.
        struct ReadMode
        {
            uint8_t tryCount = 0u;
            uint8_t spindle = 0u;
            uint8_t dataPattern = kDataPattern2048;
            uint32_t sectorSize = kSectorSize;
        };

        Impl(IopHost &hostRef, IopMemory &memoryRef, IopKernel &kernelRef)
            : host(hostRef), memory(memoryRef), kernel(kernelRef)
        {
        }

        ~Impl()
        {
            closeFiles();
        }

        void reset()
        {
            closeFiles();
            callback = {};
            initialized = false;
            mediaMode = 0u;
            currentLsn = 0u;
            lastError = kCdvdErrorNone;
            streamFlag = 0u;
            lastReadTimeout = 0u;
            interruptEventFlagId = 0;
            discChecked = false;
            backend = Backend::None;
            iso.reset();
            virtualIsoBuilt = false;
            virtualIsoValid = false;
            volumeSectors = 0u;
            completionCallback.reset();
            nodes.clear();
            metadataSectors.clear();
            imageHandle = 0u;
            lastFileNode = std::numeric_limits<size_t>::max();
            readFailureLogs = 0u;
            searchMissLogs = 0u;
            traceLines = 0u;
            dataPatternLogs = 0u;
            includeHostArtifacts = envFlag("PS2X_CD_VIRTUAL_ALL");
            trace = envFlag("PS2X_CD_TRACE");
            timingEnabled = envFlag("PS2X_CD_TIMING");
            timingAnnounced = false;
            busyUntilCycle = 0u;
            cycle = 0u;
            hasClock = false;
            timedCommands = 0u;
            timedSeeks = 0u;
            timedCycles = 0u;
            maxTimedCycles = 0u;
        }

        bool dispatchImport(uint16_t ordinal, IopCpuState &cpu, std::optional<uint64_t> currentCycle)
        {
            hasClock = currentCycle.has_value();
            cycle = currentCycle.value_or(0u);

            const uint32_t a0 = cpu.gpr[4];
            const uint32_t a1 = cpu.gpr[5];
            const uint32_t a2 = cpu.gpr[6];
            const uint32_t a3 = cpu.gpr[7];

            switch (ordinal)
            {
            case 4: // sceCdInit
                initialized = a0 != kCdvdInitExit;
                if (initialized)
                {
                    callback = {};
                    completionCallback.reset();
                }
                lastError = kCdvdErrorNone;
                cpu.gpr[2] = 1u;
                return true;

            case 5: // sceCdStandby
                cpu.gpr[2] = 1u;
                return true;

            case 6: // sceCdRead(lsn, sectors, buffer, sceCdRMode *mode)
            {
                // Like cdvdman: 0 only when the command cannot be issued (drive still busy). A read that
                // fails is still issued: it returns 1 and the error is reported by sceCdGetError after
                // sceCdSync, so the driver's own retry/error path runs instead of a silent re-issue loop.
                if (busy())
                {
                    cpu.gpr[2] = 0u;
                    return true;
                }
                const ReadMode mode = readMode(a3);
                lastError = readSectors(a0, a1, a2, mode);
                completeCommand(kCdvdCallbackRead, commandCycles(a0, a1, mode.spindle));
                currentLsn = a0 + a1;
                cpu.gpr[2] = 1u;
                return true;
            }

            case 7: // sceCdSeek
                if (busy())
                {
                    cpu.gpr[2] = 0u;
                    return true;
                }
                lastError = kCdvdErrorNone;
                completeCommand(kCdvdCallbackSeek, commandCycles(a0, 0u, 0u));
                currentLsn = a0;
                cpu.gpr[2] = 1u;
                return true;

            case 8: // sceCdGetError
                cpu.gpr[2] = lastError;
                return true;

            case 10: // sceCdSearchFile
                cpu.gpr[2] = searchFile(a0, a1) ? 1u : 0u;
                return true;

            case 11: // sceCdSync(mode): 0 = done; bit 0 set = poll (1 while busy), clear = block.
                if (!busy())
                    cpu.gpr[2] = 0u;
                else if ((a0 & 1u) != 0u)
                    cpu.gpr[2] = 1u;
                else
                {
                    waitUntilIdle(cpu);
                    cpu.gpr[2] = 0u;
                }
                return true;

            case 12: // sceCdGetDiskType
                cpu.gpr[2] = kCdvdTypePs2Dvd;
                return true;

            case 13: // sceCdDiskReady(mode): 0 blocks until the drive is ready.
                if (busy() && a0 != 0u)
                    cpu.gpr[2] = kCdvdNotReady;
                else
                {
                    if (busy())
                        waitUntilIdle(cpu);
                    cpu.gpr[2] = kCdvdReadyComplete;
                }
                return true;

            case 14: // sceCdTrayReq(mode, u32 *traychk): the host disc never changes.
                if (a1 != 0u)
                    memory.write32(a1, 0u);
                cpu.gpr[2] = 1u;
                return true;

            case 83: // sceCdReadDvdDualInfo(int *on_dual, u32 *layer1_start)
                // The host image is one continuous LSN space: report a single-layer disc.
                if (a0 != 0u)
                    memory.write32(a0, 0u);
                if (a1 != 0u)
                    memory.write32(a1, 0u);
                cpu.gpr[2] = 1u;
                return true;

            case 84: // sceCdLayerSearchFile(sceCdlFILE *fp, const char *name, int layer)
                // Single continuous layer: same lookup as sceCdSearchFile.
                cpu.gpr[2] = searchFile(a0, a1) ? 1u : 0u;
                return true;

            case 24: // sceCdReadClock
                cpu.gpr[2] = readClock(a0) ? 1u : 0u;
                return true;

            case 28: // sceCdStatus
                cpu.gpr[2] = busy() ? kCdvdStatusRead : kCdvdStatusPause;
                return true;

            case 37: // sceCdCallback
            {
                const uint32_t previous = callback.address;
                callback = {a0, cpu.gpr[28]};
                cpu.gpr[2] = previous;
                return true;
            }

            case 50: // sceCdSC
            {
                const int32_t code = static_cast<int32_t>(a0);
                switch (code)
                {
                case -23: // Translate a logical sector for a dual-layer disc.
                    // The host image exposes one continuous LSN space, so no layer offset is required.
                    cpu.gpr[2] = a1 != 0u ? memory.read32(a1) : 0u;
                    return true;
                case -18:
                    lastReadTimeout = a1 != 0u ? memory.read32(a1) : 0u;
                    cpu.gpr[2] = 0u;
                    return true;
                case -17:
                    cpu.gpr[2] = kCdvdStreamTimeout;
                    return true;
                case -15:
                    cpu.gpr[2] = kCdvdSyncTimeout;
                    return true;
                case -11:
                    cpu.gpr[2] = static_cast<uint32_t>(ensureInterruptEventFlag());
                    return true;
                case -9:
                    cpu.gpr[2] = kCdvdmanVersion;
                    return true;
                case -2:
                    lastError = a1 != 0u ? memory.read8(a1) : kCdvdErrorNone;
                    cpu.gpr[2] = lastError;
                    return true;
                case -1:
                case 0:
                case 1:
                case 2:
                    if (a1 != 0u)
                        memory.write32(a1, lastError & 0xFFu);
                    if (code != -1)
                        streamFlag = static_cast<uint32_t>(code);
                    cpu.gpr[2] = streamFlag;
                    return true;
                default:
                    // sceCdSC is intentionally extensible; unsupported controls are no-ops in cdvdman.
                    cpu.gpr[2] = 0u;
                    return true;
                }
            }

            case 75: // sceCdMmode
                mediaMode = a0;
                cpu.gpr[2] = 1u;
                return true;

            default:
                return false;
            }
        }

        std::optional<CompletionCallback> takeCompletionCallback() noexcept
        {
            std::optional<CompletionCallback> result = completionCallback;
            completionCallback.reset();
            return result;
        }

        void setTimingEnabled(bool enabled) noexcept { timingEnabled = enabled; }
        void setMaxExtentBytes(uint64_t bytes) noexcept
        {
            maxExtentBytes = std::max<uint64_t>(kSectorSize, bytes - bytes % kSectorSize);
        }

    private:
        // ---------------------------------------------------------------- timing (PS2X_CD_TIMING=1)

        bool busy() const noexcept
        {
            return timingEnabled && hasClock && cycle < busyUntilCycle;
        }

        // Blocks the calling IOP thread until the drive is idle. Outside a thread (module start) there is
        // nothing to suspend; the data is already in RAM, so the call simply completes early.
        void waitUntilIdle(IopCpuState &cpu)
        {
            if (kernel.inThread())
                kernel.delayCurrentUntil(busyUntilCycle, cpu);
        }

        // Seek + transfer time of one command. Seek times and the contiguous/fast/full seek thresholds are
        // the usual PS2 drive figures (30 ms fast seek, 100 ms full seek); transfer is 75 sectors/s per CD
        // speed (150 KB/s) or 675 sectors/s per DVD speed, at the speed sceCdRMode.spindlctrl asks for.
        uint64_t commandCycles(uint32_t lsn, uint32_t sectors, uint8_t spindle) const
        {
            if (!timingEnabled || !hasClock)
                return 0u;
            const bool dvd = mediaMode != kMediaModeCd;
            const uint32_t delta = lsn > currentLsn ? lsn - currentLsn : currentLsn - lsn;
            uint64_t cycles = 0u;
            if (delta >= 16u)
                cycles += kIopClockHz * (delta < (dvd ? 14764u : 4371u) ? 30u : 100u) / 1000u;

            uint32_t speedTenths = dvd ? 40u : 240u; // SCECdSpinMax / SCECdSpinNom / SCECdSpinMx
            switch (spindle)
            {
            case 2u: speedTenths = 10u; break;                 // SCECdSpinX1
            case 3u: speedTenths = 20u; break;                 // SCECdSpinX2
            case 4u: speedTenths = 40u; break;                 // SCECdSpinX4
            case 5u: speedTenths = dvd ? 40u : 120u; break;    // SCECdSpinX12 (CD only)
            case 11u: speedTenths = 16u; break;                // SCECdSpin1p6 (DVD)
            default: break;
            }
            const uint64_t sectorsPerTenSeconds = static_cast<uint64_t>(dvd ? 675u : 75u) * speedTenths;
            cycles += (static_cast<uint64_t>(sectors) * kIopClockHz * 10u + sectorsPerTenSeconds - 1u) / sectorsPerTenSeconds;
            // One pathological request must not stall a streaming thread for longer than a real drive's
            // worst case either.
            return std::min<uint64_t>(cycles, kIopClockHz);
        }

        void completeCommand(uint32_t reason, uint64_t delayCycles)
        {
            if (delayCycles != 0u)
            {
                busyUntilCycle = cycle + delayCycles;
                noteTiming(reason, delayCycles);
            }
            // cdvdman's interrupt event flag is still raised at once: the flag has no clock of its own here.
            signalCommandComplete();
            if (callback.address != 0u)
                completionCallback = CompletionCallback{callback.address, callback.gp, reason, delayCycles};
        }

        void noteTiming(uint32_t reason, uint64_t delayCycles)
        {
            if (!timingAnnounced)
            {
                timingAnnounced = true;
                host.log(LogLevel::Info, "[IOP:cdvd] PS2X_CD_TIMING=1: reads take seek + transfer time "
                                         "(sceCdSync/sceCdDiskReady block, sceCdStatus reports READ while busy)");
            }
            ++timedCommands;
            if (reason == kCdvdCallbackSeek)
                ++timedSeeks;
            timedCycles += delayCycles;
            maxTimedCycles = std::max(maxTimedCycles, delayCycles);
            if ((timedCommands % 2048u) == 0u)
            {
                char line[200];
                std::snprintf(line, sizeof(line),
                              "[IOP:cdvd] timing: commands=%llu seeks=%llu avg_ms=%.2f max_ms=%.2f",
                              static_cast<unsigned long long>(timedCommands),
                              static_cast<unsigned long long>(timedSeeks),
                              static_cast<double>(timedCycles) * 1000.0 / static_cast<double>(kIopClockHz) /
                                  static_cast<double>(timedCommands),
                              static_cast<double>(maxTimedCycles) * 1000.0 / static_cast<double>(kIopClockHz));
                host.log(LogLevel::Info, line);
            }
        }

        // ---------------------------------------------------------------- misc imports

        // sceCdCLOCK: status, then BCD second, minute, hour, a pad byte, day, month and two-digit year. Memory
        // card drivers stamp saved files with it, so an unanswered call leaves garbage dates on the card.
        bool readClock(uint32_t address)
        {
            const std::time_t now = std::time(nullptr);
            std::tm local{};
#ifdef _WIN32
            localtime_s(&local, &now);
#else
            localtime_r(&now, &local);
#endif
            const auto bcd = [](int value)
            { return static_cast<uint8_t>(((value / 10) << 4) | (value % 10)); };
            const uint8_t clock[8] = {
                0u,
                bcd(local.tm_sec),
                bcd(local.tm_min),
                bcd(local.tm_hour),
                0u,
                bcd(local.tm_mday),
                bcd(local.tm_mon + 1),
                bcd((local.tm_year + 1900) % 100),
            };
            return address != 0u && memory.writeRam(address, clock, sizeof(clock));
        }

        int ensureInterruptEventFlag()
        {
            if (interruptEventFlagId == 0)
            {
                interruptEventFlagId = kernel.createInternalEventFlag(
                    kEventFlagMulti, 0u, kCdvdInterruptReadyBits);
            }
            return interruptEventFlagId;
        }

        void signalCommandComplete()
        {
            if (interruptEventFlagId != 0)
                (void)kernel.setInternalEventFlag(interruptEventFlagId, kCdvdInterruptReadyBits);
        }

        void closeFiles()
        {
            if (imageHandle != 0u)
                host.closeHostFile(imageHandle);
            imageHandle = 0u;
            for (IsoNode &node : nodes)
            {
                if (node.handle != 0u)
                    host.closeHostFile(node.handle);
                node.handle = 0u;
            }
        }

        void log(LogLevel level, const char *format, const std::string &a, unsigned long long b = 0u,
                 unsigned long long c = 0u)
        {
            char line[640];
            std::snprintf(line, sizeof(line), format, a.c_str(), b, c);
            host.log(level, line);
        }

        // ---------------------------------------------------------------- disc selection

        // One source of truth per reset: search and read must use the same LSN layout. A configured CD
        // image that holds an ISO9660 volume wins; otherwise the extracted folder becomes a virtual ISO.
        bool ensureDisc()
        {
            if (discChecked)
                return backend != Backend::None;
            discChecked = true;

            const std::string imagePath = host.hostPath(HostPathKind::CdImage);
            if (!imagePath.empty())
            {
                imageHandle = host.openHostFile(imagePath);
                uint64_t imageBytes = 0u;
                if (imageHandle != 0u && host.hostFileSize(imageHandle, imageBytes))
                    volumeSectors = static_cast<uint32_t>(std::min<uint64_t>(imageBytes / kSectorSize,
                                                                             std::numeric_limits<uint32_t>::max()));
                if (imageHandle != 0u)
                {
                    iso = std::make_unique<Iso9660Reader>([this](uint32_t lsn, uint8_t *destination)
                                                          { return readImage(lsn, 1u, destination) == 1u; });
                    if (iso->open())
                    {
                        backend = Backend::Image;
                        if (volumeSectors == 0u)
                            volumeSectors = iso->volumeSectors();
                        log(LogLevel::Info, "[IOP:cdvd] disc: ISO9660 image %s (%llu sectors)", imagePath, volumeSectors);
                        return true;
                    }
                    iso.reset();
                    log(LogLevel::Warning, "[IOP:cdvd] CD image %s has no ISO9660 volume; file search uses the CD root folder if there is one", imagePath);
                }
                else
                    log(LogLevel::Warning, "[IOP:cdvd] cannot open CD image %s", imagePath);
            }

            if (buildVirtualIso())
            {
                if (imageHandle != 0u)
                {
                    host.closeHostFile(imageHandle);
                    imageHandle = 0u;
                }
                backend = Backend::Folder;
                return true;
            }
            if (imageHandle != 0u)
            {
                backend = Backend::ImageRaw;
                return true;
            }
            return false;
        }

        // Returns the number of whole sectors read (short read at the end of the file counts as an error).
        uint32_t readImage(uint32_t lsn, uint32_t sectors, uint8_t *destination)
        {
            if (imageHandle == 0u || sectors == 0u)
                return 0u;
            size_t bytesRead = 0u;
            const size_t wanted = static_cast<size_t>(sectors) * kSectorSize;
            if (!host.readHostFile(imageHandle, static_cast<uint64_t>(lsn) * kSectorSize, destination, wanted, bytesRead))
                return 0u;
            return static_cast<uint32_t>(std::min(bytesRead, wanted) / kSectorSize);
        }

        // ---------------------------------------------------------------- virtual ISO (folder mode)

        uint32_t extentCount(const IsoNode &node) const
        {
            if (node.directory || node.size <= maxExtentBytes)
                return 1u;
            return static_cast<uint32_t>((node.size + maxExtentBytes - 1u) / maxExtentBytes);
        }

        bool addDirectory(size_t parent, const std::filesystem::path &path, bool root)
        {
            std::error_code error;
            std::vector<std::filesystem::directory_entry> entries;
            for (
                std::filesystem::directory_iterator iterator(path, std::filesystem::directory_options::skip_permission_denied, error),
                end;
                !error && iterator != end;
                iterator.increment(error))
            {
                const std::filesystem::directory_entry &entry = *iterator;
                if (entry.is_symlink(error))
                {
                    error.clear();
                    continue;
                }
                error.clear();
                const bool directory = entry.is_directory(error);
                error.clear();
                const bool regular = !directory && entry.is_regular_file(error);
                error.clear();
                if (!directory && !regular)
                    continue;
                if (root && !includeHostArtifacts && isHostArtifact(entry.path(), directory))
                {
                    ++excludedArtifacts;
                    continue;
                }
                if (!memoryCardRoot.empty() && directory)
                {
                    std::error_code same;
                    if (std::filesystem::equivalent(entry.path(), memoryCardRoot, same) && !same)
                    {
                        ++excludedArtifacts;
                        continue;
                    }
                }
                entries.push_back(entry);
            }

            std::sort(entries.begin(), entries.end(),
                      [](const auto &lhs, const auto &rhs)
                      {
                          return isoName(lhs.path(), lhs.is_directory()) < isoName(rhs.path(), rhs.is_directory());
                      });

            for (const auto &entry : entries)
            {
                error.clear();
                const bool directory = entry.is_directory(error);
                if (error)
                    continue;
                // PS2X_VFS_REDIRECT (FROM=TO, paths from the disc root): the disc file FROM reads TO's bytes, and TO
                // itself stays off the virtual disc so every LSN matches the folder without the redirect.
                std::filesystem::path source = entry.path();
                if (!directory && !nodes.empty())
                {
                    const std::string rel = redirectKey(entry.path().lexically_relative(nodes[0].hostPath).generic_string());
                    bool isTarget = false;
                    for (const auto &rule : redirectRules())
                    {
                        if (rel == redirectKey(rule.second))
                            isTarget = true;
                        else if (rel == redirectKey(rule.first))
                        {
                            const std::filesystem::path to = nodes[0].hostPath / std::filesystem::path(rule.second);
                            std::error_code toError;
                            if (std::filesystem::is_regular_file(to, toError) && !toError)
                            {
                                source = to;
                                log(LogLevel::Info, "[IOP:cdvd] redirect %s", rel + " -> " + to.string());
                            }
                        }
                    }
                    if (isTarget)
                        continue;
                }
                IsoNode node;
                node.hostPath = source;
                node.identifier = isoName(entry.path(), directory);
                node.parent = parent;
                node.directory = directory;
                if (!directory)
                {
                    node.size = std::filesystem::file_size(source, error);
                    if (error)
                        continue;
                }
                const size_t index = nodes.size();
                nodes.push_back(std::move(node));
                nodes[parent].children.push_back(index);
                if (directory && !addDirectory(index, entry.path(), false))
                    return false;
            }
            return true;
        }

        bool buildVirtualIso()
        {
            if (virtualIsoBuilt)
                return virtualIsoValid;
            virtualIsoBuilt = true;

            const std::string rootValue = host.hostPath(HostPathKind::CdRoot);
            if (rootValue.empty())
                return false;
            const std::filesystem::path rootPath(rootValue);
            std::error_code error;
            if (!std::filesystem::is_directory(rootPath, error) || error)
                return false;
            memoryCardRoot = host.hostPath(HostPathKind::MemoryCardRoot);
            excludedArtifacts = 0u;

            nodes.clear();
            IsoNode root;
            root.hostPath = rootPath;
            root.identifier.clear();
            root.parent = 0u;
            root.directory = true;
            nodes.push_back(std::move(root));
            if (!addDirectory(0u, rootPath, true))
                return false;

            for (IsoNode &node : nodes)
            {
                if (!node.directory)
                    continue;
                std::vector<size_t> identifierSizes = {1u, 1u};
                identifierSizes.reserve(node.children.size() + 2u);
                for (const size_t child : node.children)
                {
                    for (uint32_t extent = 0u; extent < extentCount(nodes[child]); ++extent)
                        identifierSizes.push_back(nodes[child].identifier.size());
                }
                node.size = directoryBytesFor(identifierSizes);
                node.sectors = static_cast<uint32_t>(node.size / kSectorSize);
            }

            uint64_t cursor = kFirstDirectoryLsn;
            for (IsoNode &node : nodes)
            {
                if (!node.directory)
                    continue;
                node.lsn = static_cast<uint32_t>(cursor);
                cursor += node.sectors;
            }
            for (IsoNode &node : nodes)
            {
                if (node.directory)
                    continue;
                node.lsn = static_cast<uint32_t>(std::min<uint64_t>(cursor, std::numeric_limits<uint32_t>::max()));
                node.sectors = alignSectors(node.size);
                cursor += node.sectors;
            }
            volumeSectors = static_cast<uint32_t>(std::min<uint64_t>(std::max<uint64_t>(cursor, 32u),
                                                                     std::numeric_limits<uint32_t>::max()));

            std::array<uint8_t, kSectorSize> primary{};
            primary[0] = 1u;
            std::memcpy(primary.data() + 1u, "CD001", 5u);
            primary[6] = 1u;
            std::memset(primary.data() + 8u, ' ', 32u);
            std::memcpy(primary.data() + 8u, "PS2XRECOMP", 10u);
            std::memset(primary.data() + 40u, ' ', 32u);
            std::memcpy(primary.data() + 40u, "PS2X VIRTUAL DISC", 17u);
            writeBoth32(primary.data() + 80u, volumeSectors);
            writeBoth16(primary.data() + 120u, 1u);
            writeBoth16(primary.data() + 124u, 1u);
            writeBoth16(primary.data() + 128u, static_cast<uint16_t>(kSectorSize));
            const uint8_t rootIdentifier = 0u;
            (void)writeDirectoryRecord(primary.data() + 156u, nodes[0].lsn, static_cast<uint32_t>(nodes[0].size),
                                       0x02u, &rootIdentifier, 1u);
            primary[881] = 1u;
            metadataSectors[kPrimaryVolumeDescriptorLsn] = primary;

            std::array<uint8_t, kSectorSize> terminator{};
            terminator[0] = 255u;
            std::memcpy(terminator.data() + 1u, "CD001", 5u);
            terminator[6] = 1u;
            metadataSectors[kVolumeDescriptorTerminatorLsn] = terminator;

            const uint32_t sectorsPerExtent = static_cast<uint32_t>(maxExtentBytes / kSectorSize);
            for (size_t nodeIndex = 0u; nodeIndex < nodes.size(); ++nodeIndex)
            {
                const IsoNode &node = nodes[nodeIndex];
                if (!node.directory)
                    continue;
                std::vector<uint8_t> bytes(static_cast<size_t>(node.size), 0u);
                size_t offset = 0u;
                const auto appendRecord = [&](uint32_t lsn, uint32_t size, uint8_t flags,
                                              const uint8_t *identifier, size_t identifierSize)
                {
                    const size_t recordSize = directoryRecordSize(identifierSize);
                    const size_t sectorOffset = offset % kSectorSize;
                    if (sectorOffset + recordSize > kSectorSize)
                        offset += kSectorSize - sectorOffset;
                    offset += writeDirectoryRecord(bytes.data() + offset, lsn, size, flags, identifier, identifierSize);
                };
                const uint8_t selfIdentifier = 0u;
                const uint8_t parentIdentifier = 1u;
                const IsoNode &parent = nodes[node.parent];
                appendRecord(node.lsn, static_cast<uint32_t>(node.size), 0x02u, &selfIdentifier, 1u);
                appendRecord(parent.lsn, static_cast<uint32_t>(parent.size), 0x02u, &parentIdentifier, 1u);
                for (const size_t childIndex : node.children)
                {
                    const IsoNode &child = nodes[childIndex];
                    const auto *identifier = reinterpret_cast<const uint8_t *>(child.identifier.data());
                    if (child.directory)
                    {
                        appendRecord(child.lsn, static_cast<uint32_t>(child.size), 0x02u, identifier, child.identifier.size());
                        continue;
                    }
                    // Files larger than one extent are written as consecutive multi-extent records (flag 0x80
                    // on all but the last), exactly like mkisofs: the extents are contiguous on the disc.
                    const uint32_t extents = extentCount(child);
                    uint64_t remaining = child.size;
                    for (uint32_t extent = 0u; extent < extents; ++extent)
                    {
                        const uint64_t extentBytes = std::min<uint64_t>(remaining, maxExtentBytes);
                        remaining -= extentBytes;
                        appendRecord(child.lsn + extent * sectorsPerExtent, static_cast<uint32_t>(extentBytes),
                                     extent + 1u < extents ? 0x80u : 0x00u, identifier, child.identifier.size());
                    }
                }
                for (uint32_t sector = 0u; sector < node.sectors; ++sector)
                {
                    std::array<uint8_t, kSectorSize> contents{};
                    std::memcpy(contents.data(), bytes.data() + static_cast<size_t>(sector) * kSectorSize, kSectorSize);
                    metadataSectors[node.lsn + sector] = contents;
                }
            }

            virtualIsoValid = true;
            char line[600];
            std::snprintf(line, sizeof(line),
                          "[IOP:cdvd] disc: virtual ISO of %s (%zu entries, %u sectors, %u host-only entries left out%s)",
                          rootValue.c_str(), nodes.size() - 1u, volumeSectors, excludedArtifacts,
                          includeHostArtifacts ? "" : "; PS2X_CD_VIRTUAL_ALL=1 keeps them");
            host.log(LogLevel::Info, line);
            return true;
        }

        IsoNode *findVirtualIsoNode(std::string_view discPath)
        {
            size_t current = 0u;
            size_t begin = 0u;
            while (begin <= discPath.size())
            {
                size_t end = discPath.find_first_of("/\\", begin);
                if (end == std::string_view::npos)
                    end = discPath.size();
                const std::string_view component = discPath.substr(begin, end - begin);
                begin = end + 1u;

                if (component.empty() || component == ".")
                    continue;
                if (component == ".." || !nodes[current].directory)
                    return nullptr;

                const std::string wanted = iso9660NormalizeName(component);
                const auto child = std::find_if(nodes[current].children.begin(), nodes[current].children.end(),
                                                [&](size_t childIndex)
                                                {
                                                    return iso9660NormalizeName(nodes[childIndex].identifier) == wanted;
                                                });
                if (child == nodes[current].children.end())
                    return nullptr;
                current = *child;
            }
            return &nodes[current];
        }

        IsoNode *fileForSector(uint32_t lsn)
        {
            // Streaming reads walk one file sector by sector; check the file the last sector came from first.
            if (lastFileNode < nodes.size())
            {
                IsoNode &cached = nodes[lastFileNode];
                if (!cached.directory && lsn >= cached.lsn && lsn - cached.lsn < cached.sectors)
                    return &cached;
            }
            for (size_t index = 0u; index < nodes.size(); ++index)
            {
                IsoNode &node = nodes[index];
                if (!node.directory && lsn >= node.lsn && lsn - node.lsn < node.sectors)
                {
                    lastFileNode = index;
                    return &node;
                }
            }
            return nullptr;
        }

        // ---------------------------------------------------------------- search

        // PS2X_VFS_REDIRECT="TEXT/AMERICAN.GXT=TEXT/AMERICAN_PCKEYS.GXT;...": FROM=TO pairs of paths from the disc
        // root. The folder disc serves TO's bytes at FROM's LSN (see addDirectory). GTA SA launcher: PC key prompts.
        static const std::vector<std::pair<std::string, std::string>> &redirectRules()
        {
            static const std::vector<std::pair<std::string, std::string>> rules = []()
            {
                std::vector<std::pair<std::string, std::string>> out;
                const char *env = std::getenv("PS2X_VFS_REDIRECT");
                const std::string all = env ? env : "";
                size_t start = 0;
                while (start < all.size())
                {
                    size_t end = all.find(';', start);
                    if (end == std::string::npos)
                        end = all.size();
                    const std::string item = all.substr(start, end - start);
                    const size_t eq = item.find('=');
                    if (eq != std::string::npos && eq > 0 && eq + 1 < item.size())
                        out.emplace_back(item.substr(0, eq), item.substr(eq + 1));
                    start = end + 1;
                }
                return out;
            }();
            return rules;
        }

        static std::string redirectKey(std::string s)
        {
            for (char &c : s)
                c = (c == '\\') ? '/' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            while (!s.empty() && s.front() == '/')
                s.erase(0, 1);
            if (const size_t semi = s.find(';'); semi != std::string::npos)
                s.erase(semi);
            return s;
        }

        bool searchFile(uint32_t resultAddress, uint32_t nameAddress)
        {
            if (resultAddress == 0u || nameAddress == 0u)
                return false;

            const std::string guestPath = memory.readString(nameAddress, 1024u);
            const ParsedPs2Path parsed = parsePs2Path(guestPath);
            if (!parsed || parsed.device != Ps2PathDevice::Cdrom || !ensureDisc())
            {
                logSearchMiss(guestPath);
                return false;
            }

            uint32_t lsn = 0u;
            uint64_t size = 0u;
            bool directory = false;
            std::string leaf;
            std::string where;
            if (backend == Backend::Image)
            {
                const std::optional<Iso9660Entry> entry = iso->find(parsed.path);
                if (!entry)
                {
                    logSearchMiss(guestPath);
                    return false;
                }
                lsn = entry->lsn;
                size = entry->size;
                directory = entry->directory;
                const size_t slash = parsed.path.find_last_of("/\\");
                leaf = iso9660NormalizeName(slash == std::string::npos ? parsed.path : parsed.path.substr(slash + 1u));
                where = "image";
                if (entry->extents > 1u && !entry->contiguous)
                    log(LogLevel::Warning, "[IOP:cdvd] %s has %llu non-contiguous extents; LSN-relative reads past the first extent will not follow the file",
                        guestPath, entry->extents);
            }
            else if (backend == Backend::Folder)
            {
                const IsoNode *node = findVirtualIsoNode(parsed.path);
                if (!node)
                {
                    logSearchMiss(guestPath);
                    return false;
                }
                lsn = node->lsn;
                size = node->size;
                directory = node->directory;
                leaf = iso9660NormalizeName(node->identifier);
                where = node->hostPath.string();
            }
            else
            {
                logSearchMiss(guestPath);
                return false;
            }

            // sceCdlFILE: lsn, size, name[16], date/flags[8].
            std::array<uint8_t, 32u> result{};
            writeLe32(result.data(), lsn);
            writeLe32(result.data() + 4u, static_cast<uint32_t>(std::min<uint64_t>(size, std::numeric_limits<uint32_t>::max())));
            std::memcpy(result.data() + 8u, leaf.data(), std::min<size_t>(16u, leaf.size()));
            result[24u] = directory ? 2u : 0u;
            if (trace)
                traceLine("[IOP:cdvd] search %s -> lsn=0x%llx size=%llu", guestPath + " (" + where + ")", lsn, size);
            return memory.writeRam(resultAddress, result.data(), result.size());
        }

        void logSearchMiss(const std::string &guestPath)
        {
            constexpr uint32_t kMaxSearchMissLogs = 32u;
            if (searchMissLogs >= kMaxSearchMissLogs)
                return;
            ++searchMissLogs;
            log(LogLevel::Warning, "[IOP:cdvd] sceCdSearchFile: %s not found", guestPath);
        }

        void traceLine(const char *format, const std::string &a, unsigned long long b, unsigned long long c)
        {
            constexpr uint32_t kMaxTraceLines = 4096u;
            if (traceLines >= kMaxTraceLines)
                return;
            ++traceLines;
            log(LogLevel::Info, format, a, b, c);
        }

        // ---------------------------------------------------------------- read

        // A failed read only sets sceCdGetError; say which request failed, a bounded number of times.
        void reportReadFailure(uint32_t lsn, uint32_t sectors, uint32_t destination, const char *reason)
        {
            constexpr uint32_t kMaxReadFailureLogs = 16u;
            if (readFailureLogs >= kMaxReadFailureLogs)
                return;
            ++readFailureLogs;
            char line[240];
            std::snprintf(line, sizeof(line),
                          "[IOP:cdvd] sceCdRead failed (%s) lsn=%u sectors=%u dst=0x%x volume_sectors=%u%s",
                          reason, lsn, sectors, destination, volumeSectors,
                          readFailureLogs == kMaxReadFailureLogs ? " (further failures not logged)" : "");
            host.log(LogLevel::Warning, line);
        }

        ReadMode readMode(uint32_t address)
        {
            ReadMode mode;
            if (address == 0u || !memory.ownsRamRange(address, 4u))
                return mode;
            mode.tryCount = memory.read8(address);
            mode.spindle = memory.read8(address + 1u);
            mode.dataPattern = memory.read8(address + 2u);
            switch (mode.dataPattern)
            {
            case kDataPattern2328:
                mode.sectorSize = 2328u;
                break;
            case kDataPattern2340:
                mode.sectorSize = 2340u;
                break;
            case kDataPattern2048:
                break;
            default:
                // cdvdman treats anything else as 2048-byte user data as well.
                mode.dataPattern = kDataPattern2048;
                break;
            }
            if (mode.dataPattern != kDataPattern2048 && dataPatternLogs < 4u)
            {
                ++dataPatternLogs;
                log(LogLevel::Info, "[IOP:cdvd] sceCdRead with %s-byte sectors (datapattern %llu): Mode 2 framing is synthesized around the 2048 bytes of user data",
                    std::to_string(mode.sectorSize), mode.dataPattern);
            }
            return mode;
        }

        // Folder mode: reads [lsn, lsn+count) into destination, file by file. Returns the number of whole
        // sectors read and sets error on failure.
        uint32_t readVirtualSectors(uint32_t lsn, uint32_t count, uint8_t *destination, uint32_t &error)
        {
            uint32_t done = 0u;
            while (done < count)
            {
                const uint32_t sector = lsn + done;
                uint8_t *out = destination + static_cast<size_t>(done) * kSectorSize;
                if (sector < lsn || sector >= volumeSectors)
                {
                    error = kCdvdErrorEndOfMedia;
                    return done;
                }
                const auto metadata = metadataSectors.find(sector);
                if (metadata != metadataSectors.end())
                {
                    std::memcpy(out, metadata->second.data(), kSectorSize);
                    ++done;
                    continue;
                }
                IsoNode *node = fileForSector(sector);
                if (!node)
                {
                    std::memset(out, 0, kSectorSize); // gap between files
                    ++done;
                    continue;
                }
                if (node->handle == 0u)
                    node->handle = host.openHostFile(node->hostPath.string());
                if (node->handle == 0u)
                {
                    error = kCdvdErrorRead;
                    return done;
                }
                const uint32_t run = std::min(count - done, node->lsn + node->sectors - sector);
                const uint64_t offset = static_cast<uint64_t>(sector - node->lsn) * kSectorSize;
                const size_t runBytes = static_cast<size_t>(run) * kSectorSize;
                const size_t wanted = static_cast<size_t>(std::min<uint64_t>(runBytes, node->size - offset));
                std::memset(out + wanted, 0, runBytes - wanted); // tail of the file's last sector
                size_t bytesRead = 0u;
                if (!host.readHostFile(node->handle, offset, out, wanted, bytesRead) || bytesRead != wanted)
                {
                    error = kCdvdErrorRead;
                    return done + static_cast<uint32_t>(bytesRead / kSectorSize);
                }
                if (trace)
                    traceLine("[IOP:cdvd] read %s +0x%llx sectors=%llu", node->hostPath.string(), offset, run);
                done += run;
            }
            return done;
        }

        // Wraps 2048 bytes of user data the way the drive returns Mode 2 Form 1 sectors: 2340 = header
        // (BCD MSF + mode) + subheader + data + EDC/ECC, 2328 = data + EDC/ECC. EDC/ECC are left zero.
        void frameSector(uint32_t lsn, const uint8_t *data, uint8_t *out, uint32_t sectorSize) const
        {
            std::memset(out, 0, sectorSize);
            uint8_t *user = out;
            if (sectorSize == 2340u)
            {
                const uint32_t absolute = lsn + 150u;
                out[0] = toBcd(absolute / 4500u);
                out[1] = toBcd((absolute / 75u) % 60u);
                out[2] = toBcd(absolute % 75u);
                out[3] = 2u;
                out[6] = out[10] = 0x08u; // subheader submode: data
                user = out + 12u;
            }
            std::memcpy(user, data, kSectorSize);
        }

        uint32_t readSectors(uint32_t lsn, uint32_t sectors, uint32_t destination, const ReadMode &mode)
        {
            if (sectors == 0u)
                return kCdvdErrorNone;
            const uint64_t byteCount64 = static_cast<uint64_t>(sectors) * mode.sectorSize;
            if (byteCount64 > IopMemory::RamSize || !memory.ownsRamRange(destination, static_cast<size_t>(byteCount64)))
            {
                reportReadFailure(lsn, sectors, destination, "destination outside IOP RAM");
                return kCdvdErrorRead;
            }
            if (!ensureDisc())
            {
                reportReadFailure(lsn, sectors, destination, "no CD image or CD root");
                return kCdvdErrorRead;
            }

            std::vector<uint8_t> data(static_cast<size_t>(sectors) * kSectorSize, 0u);
            uint32_t error = kCdvdErrorNone;
            uint32_t good = 0u;
            if (backend == Backend::Folder)
                good = readVirtualSectors(lsn, sectors, data.data(), error);
            else
            {
                const uint64_t end = static_cast<uint64_t>(lsn) + sectors;
                const uint32_t inside = end <= volumeSectors ? sectors
                                        : lsn < volumeSectors ? volumeSectors - lsn
                                                              : 0u;
                good = readImage(lsn, inside, data.data());
                if (good < inside)
                    error = kCdvdErrorRead;
                else if (inside < sectors)
                    error = kCdvdErrorEndOfMedia;
            }

            bool written = true;
            if (good != 0u)
            {
                if (mode.sectorSize == kSectorSize)
                    written = memory.writeRam(destination, data.data(), static_cast<size_t>(good) * kSectorSize);
                else
                {
                    std::vector<uint8_t> framed(static_cast<size_t>(good) * mode.sectorSize, 0u);
                    for (uint32_t i = 0u; i < good; ++i)
                        frameSector(lsn + i, data.data() + static_cast<size_t>(i) * kSectorSize,
                                    framed.data() + static_cast<size_t>(i) * mode.sectorSize, mode.sectorSize);
                    written = memory.writeRam(destination, framed.data(), framed.size());
                }
            }
            if (!written)
            {
                reportReadFailure(lsn, sectors, destination, "IOP RAM write");
                return kCdvdErrorRead;
            }
            if (error != kCdvdErrorNone)
                reportReadFailure(lsn, sectors, destination,
                                  error == kCdvdErrorEndOfMedia ? "LSN past the end of the disc" : "host read");
            return error;
        }

        IopHost &host;
        IopMemory &memory;
        IopKernel &kernel;
        Callback callback;
        std::optional<CompletionCallback> completionCallback;
        bool initialized = false;
        uint32_t mediaMode = 0u;
        uint32_t currentLsn = 0u;
        uint32_t lastError = kCdvdErrorNone;
        uint32_t streamFlag = 0u;
        uint32_t lastReadTimeout = 0u;
        int interruptEventFlagId = 0;
        uint64_t imageHandle = 0u;
        bool discChecked = false;
        Backend backend = Backend::None;
        std::unique_ptr<Iso9660Reader> iso;
        bool virtualIsoBuilt = false;
        bool virtualIsoValid = false;
        bool includeHostArtifacts = false;
        uint32_t excludedArtifacts = 0u;
        std::string memoryCardRoot;
        uint64_t maxExtentBytes = kDefaultMaxExtentBytes;
        uint32_t volumeSectors = 0u;
        size_t lastFileNode = std::numeric_limits<size_t>::max();
        uint32_t readFailureLogs = 0u;
        uint32_t searchMissLogs = 0u;
        uint32_t traceLines = 0u;
        uint32_t dataPatternLogs = 0u;
        bool trace = false;
        bool timingEnabled = false;
        bool timingAnnounced = false;
        bool hasClock = false;
        uint64_t cycle = 0u;
        uint64_t busyUntilCycle = 0u;
        uint64_t timedCommands = 0u;
        uint64_t timedSeeks = 0u;
        uint64_t timedCycles = 0u;
        uint64_t maxTimedCycles = 0u;
        std::vector<IsoNode> nodes;
        std::unordered_map<uint32_t, std::array<uint8_t, kSectorSize>> metadataSectors;
    };

    IopCdvd::IopCdvd(IopHost &host, IopMemory &memory, IopKernel &kernel)
        : m_impl(std::make_unique<Impl>(host, memory, kernel))
    {
        m_impl->reset();
    }

    IopCdvd::~IopCdvd() = default;

    void IopCdvd::reset() noexcept
    {
        m_impl->reset();
    }

    bool IopCdvd::dispatchImport(uint16_t ordinal, IopCpuState &cpu)
    {
        return m_impl->dispatchImport(ordinal, cpu, std::nullopt);
    }

    bool IopCdvd::dispatchImport(uint16_t ordinal, IopCpuState &cpu, uint64_t currentCycle)
    {
        return m_impl->dispatchImport(ordinal, cpu, currentCycle);
    }

    std::optional<IopCdvd::CompletionCallback> IopCdvd::takeCompletionCallback() noexcept
    {
        return m_impl->takeCompletionCallback();
    }

    void IopCdvd::setTimingEnabledForTesting(bool enabled) noexcept
    {
        m_impl->setTimingEnabled(enabled);
    }

    void IopCdvd::setMaxExtentBytesForTesting(uint64_t bytes) noexcept
    {
        m_impl->setMaxExtentBytes(bytes);
    }
}
