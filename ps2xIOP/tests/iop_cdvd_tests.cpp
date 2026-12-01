// cdvdman HLE: LSN layout (folder and ISO image), read errors, read modes and opt-in drive timing.
//
// Optional check against real data (read-only):
//   PS2X_CD_VERIFY_ROOT=<extracted disc folder>  every disc file: search -> read -> compare with the host file
//   PS2X_CD_VERIFY_ISO=<disc image>               also search it in the image; size and sectors must match
#include "emulator/core/iop_cpu.h"
#include "emulator/core/iop_kernel.h"
#include "emulator/core/iop_memory.h"
#include "emulator/iop_emulator_const.h"
#include "emulator/imports/iop_cdvd.h"
#include "ps2x/iop/cd_iso9660.h"
#include "ps2x/iop/iop_host.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using namespace ps2x::iop;
    using namespace ps2x::iop::detail;
    namespace fs = std::filesystem;

    constexpr uint32_t kSector = 2048u;
    constexpr uint32_t kNameAddress = 0x0F000u;
    constexpr uint32_t kResultAddress = 0x0F800u;
    constexpr uint32_t kModeAddress = 0x0F900u;
    constexpr uint32_t kBuffer = 0x100000u;

    int g_failures = 0;

    bool expect(bool condition, std::string_view message)
    {
        if (condition)
            return true;
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
        return false;
    }

    class FileHost final : public IopHost
    {
    public:
        bool readGuest(uint32_t, void *, size_t) const override { return false; }
        bool writeGuest(uint32_t, const void *, size_t) override { return false; }
        bool zeroGuest(uint32_t, size_t) override { return false; }
        bool normalizeGuestAddress(uint32_t, uint32_t &) const override { return false; }
        uint32_t allocateIopHandle(IopHandleKind) override { return 1u; }
        uint32_t allocateGuest(uint32_t, uint32_t) override { return 0u; }
        void freeGuest(uint32_t) override {}
        void audioCommand(uint32_t, uint32_t, GuestBuffer, GuestBuffer) override {}
        std::string hostPath(HostPathKind kind) const override
        {
            if (kind == HostPathKind::CdRoot)
                return cdRoot;
            if (kind == HostPathKind::CdImage)
                return cdImage;
            return {};
        }
        std::string translateGuestPath(std::string_view path) const override { return std::string(path); }
        uint64_t openHostFile(std::string_view path) override
        {
            auto file = std::make_unique<std::ifstream>(fs::path(std::string(path)), std::ios::binary);
            if (!file->is_open())
                return 0u;
            files[++nextHandle] = std::move(file);
            return nextHandle;
        }
        bool hostFileSize(uint64_t handle, uint64_t &size) const override
        {
            const auto it = files.find(handle);
            if (it == files.end())
                return false;
            std::ifstream &file = *it->second;
            file.clear();
            file.seekg(0, std::ios::end);
            size = static_cast<uint64_t>(file.tellg());
            return true;
        }
        bool readHostFile(uint64_t handle, uint64_t offset, void *destination, size_t size, size_t &bytesRead) override
        {
            bytesRead = 0u;
            const auto it = files.find(handle);
            if (it == files.end())
                return false;
            std::ifstream &file = *it->second;
            file.clear();
            file.seekg(static_cast<std::streamoff>(offset));
            file.read(static_cast<char *>(destination), static_cast<std::streamsize>(size));
            bytesRead = static_cast<size_t>(file.gcount());
            return true;
        }
        void closeHostFile(uint64_t handle) override { files.erase(handle); }
        int32_t memoryCard(const MemoryCardRequest &) override { return 0; }
        bool hasGuestFunction(uint32_t) const override { return false; }
        bool invokeGuestFunction(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) override { return false; }
        void log(LogLevel, std::string_view message) override
        {
            logs.emplace_back(message);
            if (std::getenv("PS2X_CD_TEST_VERBOSE"))
                std::cout << message << '\n';
        }

        std::string cdRoot;
        std::string cdImage;
        std::vector<std::string> logs;

    private:
        mutable std::map<uint64_t, std::unique_ptr<std::ifstream>> files;
        uint64_t nextHandle = 0u;
    };

    // One cdvdman instance with its own IOP RAM and kernel.
    struct Drive
    {
        explicit Drive(FileHost &hostRef)
            : host(hostRef), kernel(memory), cdvd(hostRef, memory, kernel)
        {
            kernel.reset();
            cdvd.reset();
            // cdvdman only writes into IOP RAM that a module owns (loaded or allocated).
            (void)memory.zeroRam(kNameAddress, 0x1000u);
            (void)memory.zeroRam(kBuffer, 0x80000u);
        }

        uint32_t call(uint16_t ordinal, uint32_t a0 = 0u, uint32_t a1 = 0u, uint32_t a2 = 0u, uint32_t a3 = 0u,
                      std::optional<uint64_t> cycle = std::nullopt)
        {
            IopCpuState cpu{};
            cpu.gpr[4] = a0;
            cpu.gpr[5] = a1;
            cpu.gpr[6] = a2;
            cpu.gpr[7] = a3;
            const bool handled = cycle ? cdvd.dispatchImport(ordinal, cpu, *cycle) : cdvd.dispatchImport(ordinal, cpu);
            expect(handled, "cdvdman import not handled");
            return cpu.gpr[2];
        }

        bool search(const std::string &name, uint32_t &lsn, uint32_t &size)
        {
            std::vector<char> bytes(name.begin(), name.end());
            bytes.push_back('\0');
            (void)memory.writeRam(kNameAddress, bytes.data(), bytes.size());
            if (call(10u, kResultAddress, kNameAddress) != 1u)
                return false;
            lsn = memory.read32(kResultAddress);
            size = memory.read32(kResultAddress + 4u);
            return true;
        }

        // sceCdRead + sceCdSync + sceCdGetError, as a driver does it.
        uint32_t read(uint32_t lsn, uint32_t sectors, uint32_t destination, std::vector<uint8_t> *out = nullptr,
                      uint32_t mode = 0u)
        {
            expect(call(6u, lsn, sectors, destination, mode) == 1u, "sceCdRead must accept the command (return 1)");
            expect(call(11u, 0u) == 0u, "sceCdSync(0) must report completion");
            if (out)
            {
                out->assign(static_cast<size_t>(sectors) * kSector, 0u);
                (void)memory.readRam(destination, out->data(), out->size());
            }
            return call(8u);
        }

        FileHost &host;
        IopMemory memory;
        IopKernel kernel;
        IopCdvd cdvd;
    };

    std::vector<uint8_t> pattern(size_t size, uint32_t seed)
    {
        std::vector<uint8_t> bytes(size);
        uint32_t state = seed * 2654435761u + 1u;
        for (uint8_t &byte : bytes)
        {
            state = state * 1103515245u + 12345u;
            byte = static_cast<uint8_t>(state >> 16u);
        }
        return bytes;
    }

    void writeFile(const fs::path &path, const std::vector<uint8_t> &bytes)
    {
        fs::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    std::vector<uint8_t> readFile(const fs::path &path, uint64_t offset, size_t size)
    {
        std::vector<uint8_t> bytes(size, 0u);
        std::ifstream file(path, std::ios::binary);
        file.seekg(static_cast<std::streamoff>(offset));
        file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(size));
        return bytes;
    }

    struct TestFile
    {
        std::string discPath;
        fs::path hostPath;
        std::vector<uint8_t> bytes;
    };

    fs::path makeTempDir(const char *tag)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        fs::path dir = fs::temp_directory_path() / (std::string("ps2x-cdvd-") + tag + "-" + std::to_string(stamp));
        fs::create_directories(dir);
        return dir;
    }

    std::vector<TestFile> makeDisc(const fs::path &root)
    {
        std::vector<TestFile> files = {
            {"cdrom0:\\A.BIN;1", root / "A.BIN", pattern(5000u, 1u)},
            {"cdrom0:\\DIR\\B.BIN;1", root / "DIR" / "B.BIN", pattern(3u * kSector, 2u)},
            {"cdrom0:\\DIR\\SUB\\C.BIN;1", root / "DIR" / "SUB" / "C.BIN", pattern(1u, 3u)},
            {"cdrom0:\\EMPTY.BIN;1", root / "EMPTY.BIN", {}},
            {"cdrom0:\\Z\\BIG.PAK;1", root / "Z" / "BIG.PAK", pattern(10000u, 4u)},
        };
        for (const TestFile &file : files)
            writeFile(file.hostPath, file.bytes);
        return files;
    }

    // Every file: search gives an LSN whose sectors hold exactly the host file (zero-padded).
    void checkFiles(Drive &drive, const std::vector<TestFile> &files, std::map<std::string, uint32_t> *lsns, const char *what)
    {
        for (const TestFile &file : files)
        {
            uint32_t lsn = 0u, size = 0u;
            if (!expect(drive.search(file.discPath, lsn, size), std::string(what) + ": search failed for " + file.discPath))
                continue;
            expect(size == file.bytes.size(), std::string(what) + ": wrong size for " + file.discPath);
            if (lsns)
                (*lsns)[file.discPath] = lsn;
            if (file.bytes.empty())
                continue; // an empty file owns no sector (it shares its LSN with the next file, as in mkisofs)
            const uint32_t sectors = static_cast<uint32_t>((file.bytes.size() + kSector - 1u) / kSector);
            std::vector<uint8_t> data;
            expect(drive.read(lsn, sectors, kBuffer, &data) == 0u, std::string(what) + ": read error for " + file.discPath);
            std::vector<uint8_t> expected = file.bytes;
            expected.resize(data.size(), 0u);
            expect(data == expected, std::string(what) + ": sector data differs from the host file " + file.discPath);
        }
    }

    // Dumps the whole volume through sceCdRead, i.e. produces the ISO the folder mode is emulating.
    fs::path dumpIso(Drive &drive, const fs::path &path)
    {
        // PVD volume size, little-endian at offset 80.
        std::vector<uint8_t> pvd;
        drive.read(16u, 1u, kBuffer, &pvd);
        const uint32_t volume = pvd[80] | (pvd[81] << 8u) | (pvd[82] << 16u) | (pvd[83] << 24u);
        std::ofstream out(path, std::ios::binary);
        for (uint32_t lsn = 0u; lsn < volume; lsn += 64u)
        {
            const uint32_t count = std::min(64u, volume - lsn);
            std::vector<uint8_t> chunk;
            expect(drive.read(lsn, count, kBuffer, &chunk) == 0u, "dump: read error");
            out.write(reinterpret_cast<const char *>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
        }
        return path;
    }

    void testFolderLayoutAndIsoConsistency()
    {
        const fs::path root = makeTempDir("folder");
        const std::vector<TestFile> files = makeDisc(root);

        FileHost host;
        host.cdRoot = root.string();
        std::map<std::string, uint32_t> folderLsns;
        {
            Drive drive(host);
            drive.cdvd.setMaxExtentBytesForTesting(4096u); // BIG.PAK (10000 bytes) becomes 3 extents
            checkFiles(drive, files, &folderLsns, "folder");

            // A read that runs off the end of A.BIN into the next file returns both files' sectors.
            uint32_t lsnA = 0u, sizeA = 0u;
            drive.search("cdrom0:\\A.BIN;1", lsnA, sizeA);
            std::vector<uint8_t> span;
            expect(drive.read(lsnA, 4u, kBuffer, &span) == 0u, "read spanning two files failed");
            expect(std::equal(files[0].bytes.begin(), files[0].bytes.end(), span.begin()), "spanning read: first file wrong");

            // Directory records of BIG.PAK: multi-extent, contiguous.
            dumpIso(drive, root.parent_path() / (root.filename().string() + ".iso"));
        }

        // Host artifacts never move disc LSNs.
        writeFile(root / "screens" / "x.png", pattern(100u, 9u));
        writeFile(root / "mc0" / "BASLUS-20946GTA50000" / "save", pattern(9000u, 9u));
        writeFile(root / "shot_00001.png", pattern(4000u, 9u));
        writeFile(root / "imgui.ini", pattern(300u, 9u));
        {
            Drive drive(host);
            drive.cdvd.setMaxExtentBytesForTesting(4096u);
            std::map<std::string, uint32_t> again;
            checkFiles(drive, files, &again, "folder+artifacts");
            expect(again == folderLsns, "host-only files (screens, mc0, shot_*.png, imgui.ini) changed disc LSNs");
            uint32_t lsn = 0u, size = 0u;
            expect(!drive.search("cdrom0:\\IMGUI.INI;1", lsn, size), "imgui.ini must not be on the virtual disc");
            expect(!drive.search("cdrom0:\\SHOT_00001.PNG;1", lsn, size), "screenshots must not be on the virtual disc");
        }

        // ISO mode on the dumped image: same LSNs, same bytes. CdRoot is set to an unrelated folder to prove
        // the image is the single source for both search and read.
        const fs::path iso = root.parent_path() / (root.filename().string() + ".iso");
        const fs::path decoy = makeTempDir("decoy");
        writeFile(decoy / "A.BIN", pattern(77u, 42u));
        FileHost isoHost;
        isoHost.cdImage = iso.string();
        isoHost.cdRoot = decoy.string();
        {
            Drive drive(isoHost);
            std::map<std::string, uint32_t> isoLsns;
            checkFiles(drive, files, &isoLsns, "image");
            expect(isoLsns == folderLsns, "ISO image mode and folder mode disagree on LSNs");
            uint32_t lsn = 0u, size = 0u;
            expect(!drive.search("cdrom0:\\NOPE.BIN;1", lsn, size), "missing file must not be found");
        }

        // The ISO9660 walker sees BIG.PAK as one 3-extent contiguous file.
        {
            std::ifstream image(iso, std::ios::binary);
            Iso9660Reader reader([&](uint32_t lsn, uint8_t *destination)
                                 {
                                     image.clear();
                                     image.seekg(static_cast<std::streamoff>(lsn) * kSector);
                                     image.read(reinterpret_cast<char *>(destination), kSector);
                                     return image.gcount() == kSector; });
            expect(reader.open(), "dumped virtual ISO is not ISO9660");
            const auto big = reader.find("\\Z\\BIG.PAK;1");
            expect(big && big->extents == 3u && big->contiguous && big->size == 10000u,
                   "multi-extent file not merged into one 10000-byte contiguous entry");
            expect(big && big->lsn == folderLsns["cdrom0:\\Z\\BIG.PAK;1"], "multi-extent file LSN differs");
            expect(reader.listAll().size() == 8u, "ISO listing should hold 5 files and 3 directories");
        }

        std::error_code ignored;
        fs::remove_all(root, ignored);
        fs::remove_all(decoy, ignored);
        fs::remove(iso, ignored);
    }

    void testReadErrorsAndModes()
    {
        const fs::path root = makeTempDir("errors");
        const std::vector<TestFile> files = makeDisc(root);
        FileHost host;
        host.cdRoot = root.string();
        Drive drive(host);

        std::vector<uint8_t> pvd;
        expect(drive.read(16u, 1u, kBuffer, &pvd) == 0u, "PVD read failed");
        const uint32_t volume = pvd[80] | (pvd[81] << 8u) | (pvd[82] << 16u) | (pvd[83] << 24u);

        // Past the end: accepted (1), error 0x32 (SCECdErEOM) after sync.
        expect(drive.read(volume + 10u, 2u, kBuffer) == 0x32u, "read past the end must report SCECdErEOM");
        // A read that starts inside and runs past the end delivers the inside part and reports EOM.
        expect(drive.read(volume - 1u, 2u, kBuffer) == 0x32u, "read crossing the end must report SCECdErEOM");
        // Destination outside IOP RAM: accepted, SCECdErREAD.
        expect(drive.read(0u, 1u, 0x1FFFF000u) == 0x30u, "bad destination must report SCECdErREAD");
        // The next good read clears the error.
        expect(drive.read(16u, 1u, kBuffer) == 0u, "a good read must clear sceCdGetError");

        // Read modes: 2340 and 2328 byte sectors, stride and framing.
        uint32_t lsnA = 0u, sizeA = 0u;
        drive.search("cdrom0:\\A.BIN;1", lsnA, sizeA);
        const uint8_t canary = 0xC5u;
        std::vector<uint8_t> fill(3u * 2340u + 16u, canary);
        for (const uint32_t sectorSize : {2340u, 2328u})
        {
            (void)drive.memory.writeRam(kBuffer, fill.data(), fill.size());
            const uint8_t mode[4] = {0u, 0u, static_cast<uint8_t>(sectorSize == 2340u ? 2u : 1u), 0u};
            (void)drive.memory.writeRam(kModeAddress, mode, sizeof(mode));
            expect(drive.read(lsnA, 2u, kBuffer, nullptr, kModeAddress) == 0u, "framed read failed");
            std::vector<uint8_t> out(3u * 2340u + 16u);
            (void)drive.memory.readRam(kBuffer, out.data(), out.size());
            const size_t dataOffset = sectorSize == 2340u ? 12u : 0u;
            for (uint32_t s = 0u; s < 2u; ++s)
            {
                const uint8_t *sector = out.data() + static_cast<size_t>(s) * sectorSize;
                std::vector<uint8_t> expected(kSector, 0u);
                const size_t from = static_cast<size_t>(s) * kSector;
                std::copy(files[0].bytes.begin() + static_cast<std::ptrdiff_t>(std::min(from, files[0].bytes.size())),
                          files[0].bytes.begin() + static_cast<std::ptrdiff_t>(std::min(from + kSector, files[0].bytes.size())),
                          expected.begin());
                expect(std::equal(expected.begin(), expected.end(), sector + dataOffset),
                       "framed read: user data not at the expected offset");
                if (sectorSize == 2340u)
                {
                    const uint32_t absolute = lsnA + s + 150u;
                    const auto bcd = [](uint32_t v) { return static_cast<uint8_t>(((v / 10u) << 4u) | (v % 10u)); };
                    expect(sector[0] == bcd(absolute / 4500u) && sector[1] == bcd((absolute / 75u) % 60u) &&
                               sector[2] == bcd(absolute % 75u) && sector[3] == 2u,
                           "2340-byte sector header is not the BCD MSF + mode 2");
                }
            }
            expect(out[2u * sectorSize] == canary, "framed read wrote past sectors * sector size");
        }
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    void testTiming()
    {
        const fs::path root = makeTempDir("timing");
        (void)makeDisc(root);
        FileHost host;
        host.cdRoot = root.string();

        // Default: instant, completion callback 0 delay.
        {
            Drive drive(host);
            drive.call(37u, 0x1234u); // sceCdCallback
            expect(drive.call(6u, 5000u, 64u, kBuffer, 0u, 1000u) == 1u, "read not accepted");
            const auto completion = drive.cdvd.takeCompletionCallback();
            expect(completion && completion->delayCycles == 0u, "timing must be off unless PS2X_CD_TIMING=1");
            expect(drive.call(11u, 1u, 0u, 0u, 0u, 1000u) == 0u, "untimed read must be done at once");
        }
        // Timed: a far seek + 64 sectors at DVD 4x is 100 ms + 64/2700 s.
        {
            Drive drive(host);
            drive.cdvd.setTimingEnabledForTesting(true);
            drive.call(37u, 0x1234u);
            const uint64_t start = 1'000'000u;
            expect(drive.call(6u, 200000u, 64u, kBuffer, 0u, start) == 1u, "timed read not accepted");
            const auto completion = drive.cdvd.takeCompletionCallback();
            const uint64_t expected = kIopClockHz / 10u + (64u * kIopClockHz * 10u + 26999u) / 27000u;
            expect(completion && completion->delayCycles == expected, "timed read: wrong seek + transfer time");
            expect(drive.call(11u, 1u, 0u, 0u, 0u, start + 10u) == 1u, "sceCdSync(1) must report busy");
            expect(drive.call(28u, 0u, 0u, 0u, 0u, start + 10u) == 0x06u, "sceCdStatus must report READ while busy");
            expect(drive.call(13u, 1u, 0u, 0u, 0u, start + 10u) == 6u, "sceCdDiskReady(1) must report not ready");
            expect(drive.call(6u, 0u, 1u, kBuffer, 0u, start + 10u) == 0u, "a read while busy must not be issued");
            const uint64_t after = start + expected;
            expect(drive.call(11u, 1u, 0u, 0u, 0u, after) == 0u, "sceCdSync(1) must report done after the delay");
            // Sequential follow-up read: no seek, transfer only.
            expect(drive.call(6u, 200064u, 27u, kBuffer, 0u, after) == 1u, "sequential read not accepted");
            const auto sequential = drive.cdvd.takeCompletionCallback();
            expect(sequential && sequential->delayCycles == (27u * kIopClockHz * 10u + 26999u) / 27000u,
                   "sequential read must not pay a seek");
        }
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    // Read-only check of real data, enabled by environment variables.
    void verifyRealDisc()
    {
        const char *rootValue = std::getenv("PS2X_CD_VERIFY_ROOT");
        if (!rootValue || !*rootValue)
            return;
        const char *isoValue = std::getenv("PS2X_CD_VERIFY_ISO");
        const fs::path root(rootValue);

        FileHost folderHost;
        folderHost.cdRoot = root.string();
        Drive folder(folderHost);
        std::unique_ptr<FileHost> imageHost;
        std::unique_ptr<Drive> image;
        if (isoValue && *isoValue)
        {
            imageHost = std::make_unique<FileHost>();
            imageHost->cdImage = isoValue;
            image = std::make_unique<Drive>(*imageHost);
        }

        uint32_t checked = 0u, imageChecked = 0u, sectorsChecked = 0u;
        const auto checkSector = [&](Drive &drive, uint32_t lsn, const fs::path &host, uint64_t offset, uint64_t size,
                                     const std::string &label)
        {
            std::vector<uint8_t> data;
            if (!expect(drive.read(lsn, 1u, kBuffer, &data) == 0u, "verify: read error " + label))
                return;
            std::vector<uint8_t> expected = readFile(host, offset, static_cast<size_t>(std::min<uint64_t>(kSector, size - offset)));
            expected.resize(kSector, 0u);
            expect(data == expected, "verify: sector differs " + label + " offset " + std::to_string(offset));
            ++sectorsChecked;
        };

        for (const auto &entry : fs::recursive_directory_iterator(root))
        {
            if (!entry.is_regular_file())
                continue;
            const fs::path relative = fs::relative(entry.path(), root);
            const std::string first = relative.begin()->string();
            std::string lowered = relative.generic_string();
            std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (first == "mc0" || first == "mc1" || first == "screens" || lowered == "imgui.ini" ||
                lowered.rfind("shot_", 0u) == 0u || lowered.ends_with(".log"))
                continue;
            std::string disc = "cdrom0:\\" + relative.string();
            std::replace(disc.begin(), disc.end(), '/', '\\');
            disc += ";1";
            const uint64_t size = entry.file_size();
            const uint64_t lastOffset = size == 0u ? 0u : ((size - 1u) / kSector) * kSector;
            const uint64_t midOffset = (size / 2u / kSector) * kSector;

            uint32_t lsn = 0u, reported = 0u;
            if (!expect(folder.search(disc, lsn, reported), "verify: folder search failed " + disc))
                continue;
            expect(reported == size, "verify: folder size differs " + disc);
            if (size != 0u)
            {
                checkSector(folder, lsn, entry.path(), 0u, size, "folder " + disc);
                checkSector(folder, lsn + static_cast<uint32_t>(midOffset / kSector), entry.path(), midOffset, size, "folder " + disc);
                checkSector(folder, lsn + static_cast<uint32_t>(lastOffset / kSector), entry.path(), lastOffset, size, "folder " + disc);
            }
            ++checked;

            if (image)
            {
                uint32_t isoLsn = 0u, isoSize = 0u;
                if (!expect(image->search(disc, isoLsn, isoSize), "verify: image search failed " + disc))
                    continue;
                expect(isoSize == size, "verify: image size differs " + disc);
                if (size != 0u)
                {
                    checkSector(*image, isoLsn, entry.path(), 0u, size, "image " + disc);
                    checkSector(*image, isoLsn + static_cast<uint32_t>(midOffset / kSector), entry.path(), midOffset, size, "image " + disc);
                    checkSector(*image, isoLsn + static_cast<uint32_t>(lastOffset / kSector), entry.path(), lastOffset, size, "image " + disc);
                }
                ++imageChecked;
            }
        }
        std::cout << "verify: " << checked << " folder files, " << imageChecked << " image files, "
                  << sectorsChecked << " sectors compared\n";

        // The other direction: every file on the image must also exist in the folder.
        if (isoValue && *isoValue)
        {
            std::ifstream file(fs::path(isoValue), std::ios::binary);
            Iso9660Reader reader([&](uint32_t lsn, uint8_t *destination)
                                 {
                                     file.clear();
                                     file.seekg(static_cast<std::streamoff>(lsn) * kSector);
                                     file.read(reinterpret_cast<char *>(destination), kSector);
                                     return file.gcount() == kSector; });
            uint32_t onImage = 0u, missing = 0u, sameLsn = 0u, multiExtent = 0u;
            if (expect(reader.open(), "verify: image is not ISO9660"))
            {
                for (const auto &[path, entry] : reader.listAll())
                {
                    if (entry.directory)
                        continue;
                    ++onImage;
                    if (entry.extents > 1u)
                        ++multiExtent;
                    std::string disc = "cdrom0:\\" + path;
                    std::replace(disc.begin(), disc.end(), '/', '\\');
                    uint32_t lsn = 0u, size = 0u;
                    if (!folder.search(disc, lsn, size))
                    {
                        if (++missing <= 10u)
                            std::cout << "verify: on the image but not in the folder: " << path << '\n';
                        continue;
                    }
                    expect(size == entry.size, "verify: folder/image size differs " + path);
                    sameLsn += lsn == entry.lsn ? 1u : 0u;
                }
            }
            std::cout << "verify: image holds " << onImage << " files (" << multiExtent << " multi-extent), "
                      << missing << " missing from the folder, " << sameLsn
                      << " at the same LSN in both layouts (expected: few; each mode is self-consistent)\n";
            expect(missing == 0u, "verify: the folder lacks files that are on the image");
        }
        for (const std::string &line : folderHost.logs)
            if (line.find("disc:") != std::string::npos)
                std::cout << line << '\n';
        if (imageHost)
            for (const std::string &line : imageHost->logs)
                if (line.find("disc:") != std::string::npos)
                    std::cout << line << '\n';
    }
}

int main()
{
    testFolderLayoutAndIsoConsistency();
    testReadErrorsAndModes();
    testTiming();
    verifyRealDisc();
    if (g_failures != 0)
    {
        std::cerr << g_failures << " cdvd check(s) failed\n";
        return 1;
    }
    std::cout << "ps2xIOP cdvd tests passed\n";
    return 0;
}
