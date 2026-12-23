#include "MiniTest.h"
#include "ps2_runtime.h"
#include "ps2_syscalls.h"
#include "ps2_stubs.h"
#include "runtime/ps2_mc_root.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <chrono>
#include <iterator>
#if defined(_WIN32)
#include <io.h>
#include <sys/locking.h>
#endif

using namespace ps2_syscalls;

namespace
{
    // Guest memory address ranges for test data
    constexpr uint32_t GUEST_STRING_AREA_START = 0x1000;
    constexpr uint32_t GUEST_BUFFER_AREA_START = 0x2000;
    constexpr uint32_t GUEST_STACK_AREA_START = 0x6000;
    constexpr uint32_t GUEST_MC_SYNC_CMD_ADDR = GUEST_BUFFER_AREA_START + 0x1C00;
    constexpr uint32_t GUEST_MC_SYNC_RESULT_ADDR = GUEST_BUFFER_AREA_START + 0x1C04;
    constexpr uint32_t GUEST_MC_TABLE_ADDR = GUEST_BUFFER_AREA_START + 0x2000;
    
    // Common file I/O flag combinations
    constexpr uint32_t PS2_FIO_WRITE_CREATE_TRUNC = 
        PS2_FIO_O_WRONLY | PS2_FIO_O_CREAT | PS2_FIO_O_TRUNC;

    struct SceMcStDateTime
    {
        uint8_t resv2;
        uint8_t sec;
        uint8_t min;
        uint8_t hour;
        uint8_t day;
        uint8_t month;
        uint16_t year;
    };

    struct SceMcTblGetDir
    {
        SceMcStDateTime create;
        SceMcStDateTime modify;
        uint32_t fileSizeByte;
        uint16_t attrFile;
        uint16_t reserve1;
        uint32_t reserve2;
        uint32_t pdaAplNo;
        char entryName[32];
    };

    static_assert(sizeof(SceMcTblGetDir) == 64, "sceMcTblGetDir size mismatch");

    struct GuestIoStat
    {
        uint32_t mode;
        uint32_t attr;
        uint32_t size;
        uint8_t ctime[8];
        uint8_t atime[8];
        uint8_t mtime[8];
        uint32_t hisize;
    };

    static_assert(sizeof(GuestIoStat) == 40u);

    void setRegU32(R5900Context &ctx, int reg, uint32_t value)
    {
        ctx.r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(value));
    }

    int32_t getRegS32(const R5900Context *ctx, int reg)
    {
        return static_cast<int32_t>(::getRegU32(ctx, reg));
    }

    void writeGuestString(uint8_t *rdram, uint32_t addr, const std::string &value)
    {
        std::memcpy(rdram + addr, value.c_str(), value.size() + 1);
    }

    void writeGuestU32(uint8_t *rdram, uint32_t addr, uint32_t value)
    {
        std::memcpy(rdram + addr, &value, sizeof(value));
    }

    int32_t readGuestS32(const uint8_t *rdram, uint32_t addr)
    {
        int32_t value = 0;
        std::memcpy(&value, rdram + addr, sizeof(value));
        return value;
    }

    uint32_t readGuestU32(const uint8_t *rdram, uint32_t addr)
    {
        uint32_t value = 0;
        std::memcpy(&value, rdram + addr, sizeof(value));
        return value;
    }

    void clearContext(R5900Context &ctx)
    {
        std::memset(&ctx, 0, sizeof(ctx));
    }

    int32_t syncMc(std::vector<uint8_t> &rdram, int32_t *cmdOut = nullptr)
    {
        R5900Context syncCtx{};
        setRegU32(syncCtx, 4, 0u);
        setRegU32(syncCtx, 5, GUEST_MC_SYNC_CMD_ADDR);
        setRegU32(syncCtx, 6, GUEST_MC_SYNC_RESULT_ADDR);
        ps2_stubs::sceMcSync(rdram.data(), &syncCtx, nullptr);

        if (cmdOut)
        {
            *cmdOut = readGuestS32(rdram.data(), GUEST_MC_SYNC_CMD_ADDR);
        }
        return readGuestS32(rdram.data(), GUEST_MC_SYNC_RESULT_ADDR);
    }

    struct TempPaths
    {
        std::filesystem::path base;
        std::filesystem::path mcRoot;
        std::filesystem::path cdRoot;

        ~TempPaths()
        {
            std::error_code ec;
            std::filesystem::remove_all(base, ec);
        }
    };

    TempPaths makeTempPaths()
    {
        TempPaths paths;
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        paths.base = std::filesystem::temp_directory_path()
                   / ("ps2recomp-mc0-" + std::to_string(now));
        paths.mcRoot = paths.base / "mcroot";
        paths.cdRoot = paths.base / "cdroot";
        std::filesystem::create_directories(paths.mcRoot);
        std::filesystem::create_directories(paths.cdRoot);
        return paths;
    }

    struct TestContext
    {
        TempPaths paths;
        std::vector<uint8_t> rdram;
        R5900Context ctx;
        PS2Runtime runtime;

        TestContext() : paths(makeTempPaths()), rdram(PS2_RAM_SIZE, 0)
        {
            PS2Runtime::IoPaths ioPaths;
            ioPaths.elfDirectory = paths.cdRoot;
            ioPaths.hostRoot = paths.cdRoot;
            ioPaths.cdRoot = paths.cdRoot;
            ioPaths.mcRoot = paths.mcRoot;
            PS2Runtime::setIoPaths(ioPaths);
        }
    };

    std::string readHostFile(const std::filesystem::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    void writeHostFile(const std::filesystem::path &path, const std::string &content)
    {
        std::ofstream out(path, std::ios::binary);
        out << content;
    }

    // A card with the save folder of GTA SA, and the calls the game makes on it. The folder name is not ASCII on purpose.
    struct SaveCard
    {
        static constexpr uint32_t kPathAddr = GUEST_STRING_AREA_START + 0x400;
        static constexpr uint32_t kDataAddr = 0x10000;

        TestContext test;
        std::filesystem::path root = test.paths.base / std::filesystem::path(u8"Kärte 存档");
        std::filesystem::path previousRoot = test.paths.base / std::filesystem::path(u8"Kärte 存档 previous saves");
        std::filesystem::path card = root / "BASLUS-20946GTA50000";
        std::filesystem::path previous = previousRoot / "BASLUS-20946GTA50000";
        std::filesystem::path note = previousRoot / "save in progress.txt";

        SaveCard()
        {
            std::filesystem::create_directories(card);
            PS2Runtime::IoPaths ioPaths = PS2Runtime::getIoPaths();
            ioPaths.mcRoot = root;
            PS2Runtime::setIoPaths(ioPaths);
            start();
        }

        int32_t call(void (*stub)(uint8_t *, R5900Context *, PS2Runtime *), uint32_t a0, uint32_t a1 = 0u,
                     uint32_t a2 = 0u, uint32_t a3 = 0u, uint32_t t0 = 0u, uint32_t t1 = 0u)
        {
            clearContext(test.ctx);
            setRegU32(test.ctx, 4, a0);
            setRegU32(test.ctx, 5, a1);
            setRegU32(test.ctx, 6, a2);
            setRegU32(test.ctx, 7, a3);
            setRegU32(test.ctx, 8, t0);
            setRegU32(test.ctx, 9, t1);
            stub(test.rdram.data(), &test.ctx, nullptr);
            return syncMc(test.rdram);
        }

        uint32_t path(const std::string &name)
        {
            writeGuestString(test.rdram.data(), kPathAddr, name);
            return kPathAddr;
        }

        // Also a start after a crash: files that are still open are given up, nothing is finished.
        void start()
        {
            clearContext(test.ctx);
            ps2_stubs::sceMcInit(test.rdram.data(), &test.ctx, nullptr);
            call(ps2_stubs::sceMcChdir, 0u, 0u, path("/BASLUS-20946GTA50000"));
        }

        int32_t remove(const std::string &name) { return call(ps2_stubs::sceMcDelete, 0u, 0u, path(name)); }
        int32_t open(const std::string &name) { return call(ps2_stubs::sceMcOpen, 0u, 0u, path(name), 0x203u); }
        int32_t close(int32_t fd) { return call(ps2_stubs::sceMcClose, static_cast<uint32_t>(fd)); }

        int32_t write(int32_t fd, const std::string &data)
        {
            std::memcpy(test.rdram.data() + kDataAddr, data.data(), data.size());
            return call(ps2_stubs::sceMcWrite, static_cast<uint32_t>(fd), kDataAddr, static_cast<uint32_t>(data.size()));
        }

        int32_t save(const std::string &name, const std::string &data)
        {
            const int32_t fd = open(name);
            write(fd, data);
            return close(fd);
        }

        // What the game sees in the save folder, without "." and "..".
        std::string list()
        {
            const int32_t count = call(ps2_stubs::sceMcGetDir, 0u, 0u, path("*"), 0u, 24u, GUEST_MC_TABLE_ADDR);
            const auto *entries = reinterpret_cast<const SceMcTblGetDir *>(test.rdram.data() + GUEST_MC_TABLE_ADDR);
            std::string names;
            for (int32_t i = 2; i < count; ++i)
            {
                names += (names.empty() ? "" : "|") + std::string(entries[i].entryName);
            }
            return names;
        }

        // The files kept for this folder.
        std::string listPrevious()
        {
            std::vector<std::string> found;
            std::error_code ec;
            for (const auto &entry : std::filesystem::directory_iterator(previous, ec))
            {
                found.push_back(entry.path().filename().string());
            }
            std::sort(found.begin(), found.end());
            std::string names;
            for (const std::string &name : found)
            {
                names += (names.empty() ? "" : "|") + name;
            }
            return names;
        }
    };
}

void register_ps2_runtime_io_tests()
{
    MiniTest::Case("PS2RuntimeIO", [](TestCase &tc)
    {
#if AGRESSIVE_LOGS
        tc.Run("Generated-function call tracing is opt-in", [](TestCase &t)
        {
            if (std::getenv("PS2X_TRACE_CALLS") != nullptr)
                return;
            t.IsFalse(ps2_log::trace_calls_enabled(), "call tracing must stay off without PS2X_TRACE_CALLS");
            const int before = ps2_log::depth();
            {
                PS_LOG_ENTRY("trace_probe");
                t.Equals(ps2_log::depth(), before, "a disabled trace must not track call depth");
            }
            t.Equals(ps2_log::depth(), before, "a disabled trace must not unwind call depth");
        });
#endif

        tc.Run("ROM0 ROMVER is exposed as the 14-byte firmware pseudo-file", [](TestCase &t)
        {
            TestContext test;
            constexpr uint32_t kPathAddr = GUEST_STRING_AREA_START;
            constexpr uint32_t kBufferAddr = GUEST_BUFFER_AREA_START;
            constexpr char kExpectedRomVersion[] = "0200AC20040614";
            static_assert(sizeof(kExpectedRomVersion) - 1u == 14u);

            writeGuestString(test.rdram.data(), kPathAddr, "rom0:ROMVER");
            std::memset(test.rdram.data() + kBufferAddr, 0xA5, 16u);
            setRegU32(test.ctx, 4, kPathAddr);
            setRegU32(test.ctx, 5, PS2_FIO_O_RDONLY);
            fioOpen(test.rdram.data(), &test.ctx, &test.runtime);
            const int32_t fd = getRegS32(&test.ctx, 2);
            t.IsTrue(fd >= 0, "fioOpen should recognize rom0:ROMVER without a host file");

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, kBufferAddr);
            setRegU32(test.ctx, 6, 14u);
            fioRead(test.rdram.data(), &test.ctx, &test.runtime);
            t.Equals(getRegS32(&test.ctx, 2), 14, "fioRead should return the complete ROMVER payload");
            t.IsTrue(std::memcmp(test.rdram.data() + kBufferAddr,
                                 kExpectedRomVersion,
                                 sizeof(kExpectedRomVersion) - 1u) == 0,
                     "ROMVER should use the normal consumer-console format");
            t.Equals(static_cast<uint32_t>(test.rdram[kBufferAddr + 14u]), 0xA5u,
                     "ROMVER reads must not append a terminator");

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            fioClose(test.rdram.data(), &test.ctx, &test.runtime);
            t.Equals(getRegS32(&test.ctx, 2), 0, "fioClose should release the ROMVER descriptor");
        });

        tc.Run("ROM0 profiles can extend and override files without a BIOS", [](TestCase &t)
        {
            PS2RomProfile profile;
            profile.id = "runtime-io-test";
            profile.provider = "test-extension";
            profile.matcher.elfName = "rom_profile_test.elf";
            profile.files["CONFIG"] = {'p', 'r', 'o', 'f', 'i', 'l', 'e'};
            profile.files["ROMVER"] = {'9', '9', '9', '9', 'T', '2', '0', '2', '6', '0', '8', '2', '4', 'X'};
            PS2RomDevice::registerProfile(std::move(profile));

            TestContext test;
            std::string error;
            t.IsTrue(test.runtime.romDevice().configure({"rom_profile_test.elf", 0u, 0u}, &error),
                     "a uniquely matched ROM0 profile should configure");
            t.Equals(std::string(test.runtime.romDevice().activeProvider()), std::string("test-extension"),
                     "the selected ROM0 profile should expose its provider");

            constexpr uint32_t kPathAddr = GUEST_STRING_AREA_START;
            constexpr uint32_t kBufferAddr = GUEST_BUFFER_AREA_START;
            writeGuestString(test.rdram.data(), kPathAddr, "rom0:CONFIG");
            setRegU32(test.ctx, 4, kPathAddr);
            setRegU32(test.ctx, 5, PS2_FIO_O_RDONLY);
            fioOpen(test.rdram.data(), &test.ctx, &test.runtime);
            const int32_t fd = getRegS32(&test.ctx, 2);
            t.IsTrue(fd >= 0, "a profile-provided ROM0 file should open through normal FileIO");

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, kBufferAddr);
            setRegU32(test.ctx, 6, 7u);
            fioRead(test.rdram.data(), &test.ctx, &test.runtime);
            t.Equals(getRegS32(&test.ctx, 2), 7, "profile-provided ROM0 bytes should be readable");
            t.IsTrue(std::memcmp(test.rdram.data() + kBufferAddr, "profile", 7u) == 0,
                     "ROM0 profile contents should reach the guest unchanged");

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            fioClose(test.rdram.data(), &test.ctx, &test.runtime);
        });

        tc.Run("ROM0 uses VFS stat and per-runtime descriptors", [](TestCase &t)
        {
            TestContext owner;
            TestContext other;
            constexpr uint32_t kPathAddr = GUEST_STRING_AREA_START;
            constexpr uint32_t kBufferAddr = GUEST_BUFFER_AREA_START;
            constexpr uint32_t kStatAddr = GUEST_BUFFER_AREA_START + 0x100u;
            writeGuestString(owner.rdram.data(), kPathAddr, "rom0:ROMVER");

            setRegU32(owner.ctx, 4, kPathAddr);
            setRegU32(owner.ctx, 5, PS2_FIO_O_RDONLY);
            fioOpen(owner.rdram.data(), &owner.ctx, &owner.runtime);
            const int32_t fd = getRegS32(&owner.ctx, 2);
            t.IsTrue(fd >= 3, "ROM0 should return a normal VFS descriptor");

            setRegU32(owner.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(owner.ctx, 5, kBufferAddr);
            setRegU32(owner.ctx, 6, 4u);
            fioRead(owner.rdram.data(), &owner.ctx, &other.runtime);
            t.Equals(getRegS32(&owner.ctx, 2), -1,
                     "a descriptor must not leak into a different runtime instance");

            setRegU32(owner.ctx, 4, kPathAddr);
            setRegU32(owner.ctx, 5, kStatAddr);
            fioGetstat(owner.rdram.data(), &owner.ctx, &owner.runtime);
            t.Equals(getRegS32(&owner.ctx, 2), 0, "fioGetstat should see ROM0 virtual files");
            GuestIoStat stat{};
            std::memcpy(&stat, owner.rdram.data() + kStatAddr, sizeof(stat));
            t.Equals(stat.size, 14u, "ROMVER stat should report its exact payload size");
            t.Equals(stat.mode & 0x38u, 0x10u, "ROMVER should be reported as an ioman regular file");

            setRegU32(owner.ctx, 4, static_cast<uint32_t>(fd));
            fioClose(owner.rdram.data(), &owner.ctx, &owner.runtime);
        });

        tc.Run("mc0 directory creation", [](TestCase &t)
        {
            TestContext test;

            const std::string dirPath = "mc0:/SAVEDATA";
            const uint32_t dirAddr = GUEST_STRING_AREA_START;
            writeGuestString(test.rdram.data(), dirAddr, dirPath);

            setRegU32(test.ctx, 4, dirAddr);
            fioMkdir(test.rdram.data(), &test.ctx, &test.runtime);
            
            const int32_t result = getRegS32(&test.ctx, 2);
            t.IsTrue(result >= 0, "fioMkdir should succeed for mc0: directory");

            const std::filesystem::path expected = test.paths.mcRoot / "SAVEDATA";
            t.IsTrue(std::filesystem::exists(expected), 
                "Directory should exist under mcRoot");
            t.IsTrue(std::filesystem::is_directory(expected), 
                "Created path should be a directory");
        });

        tc.Run("mc0 file write operations", [](TestCase &t)
        {
            TestContext test;

            // Setup: create directory first
            const std::string dirPath = "mc0:/SAVEDATA";
            const uint32_t dirAddr = GUEST_STRING_AREA_START;
            writeGuestString(test.rdram.data(), dirAddr, dirPath);
            setRegU32(test.ctx, 4, dirAddr);
            fioMkdir(test.rdram.data(), &test.ctx, &test.runtime);

            // Test: open file for writing
            const std::string filePath = "mc0:/SAVEDATA/test.txt";
            const uint32_t fileAddr = GUEST_STRING_AREA_START + 0x100;
            writeGuestString(test.rdram.data(), fileAddr, filePath);

            setRegU32(test.ctx, 4, fileAddr);
            setRegU32(test.ctx, 5, PS2_FIO_WRITE_CREATE_TRUNC);
            fioOpen(test.rdram.data(), &test.ctx, &test.runtime);
            
            const int32_t fd = getRegS32(&test.ctx, 2);
            t.IsTrue(fd >= 0, "fioOpen should return valid file descriptor");

            // Write payload
            const std::string payload = "hello mc0";
            const uint32_t bufAddr = GUEST_BUFFER_AREA_START;
            std::memcpy(test.rdram.data() + bufAddr, payload.data(), payload.size());

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, bufAddr);
            setRegU32(test.ctx, 6, static_cast<uint32_t>(payload.size()));
            fioWrite(test.rdram.data(), &test.ctx, &test.runtime);
            
            const int32_t bytesWritten = getRegS32(&test.ctx, 2);
            t.Equals(bytesWritten, static_cast<int32_t>(payload.size()), 
                "fioWrite should write all bytes");

            // Close file
            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            fioClose(test.rdram.data(), &test.ctx, &test.runtime);
            
            const int32_t closeResult = getRegS32(&test.ctx, 2);
            t.IsTrue(closeResult >= 0, "fioClose should succeed");

            // Verify on host filesystem
            const std::filesystem::path expectedPath = 
                test.paths.mcRoot / "SAVEDATA" / "test.txt";
            t.IsTrue(std::filesystem::exists(expectedPath), 
                "File should exist under mcRoot");

            std::ifstream in(expectedPath, std::ios::binary);
            std::string readback(
                (std::istreambuf_iterator<char>(in)), 
                std::istreambuf_iterator<char>());
            t.Equals(readback, payload, "File content should match written payload");
        });

        tc.Run("mc0 file read operations", [](TestCase &t)
        {
            TestContext test;

            // Setup: create directory and write file
            const std::string dirPath = "mc0:/SAVEDATA";
            const uint32_t dirAddr = GUEST_STRING_AREA_START;
            writeGuestString(test.rdram.data(), dirAddr, dirPath);
            setRegU32(test.ctx, 4, dirAddr);
            fioMkdir(test.rdram.data(), &test.ctx, &test.runtime);

            const std::string filePath = "mc0:/SAVEDATA/test.txt";
            const uint32_t fileAddr = GUEST_STRING_AREA_START + 0x100;
            writeGuestString(test.rdram.data(), fileAddr, filePath);

            // Write data
            const std::string payload = "hello mc0 read test";
            const uint32_t writeBufAddr = GUEST_BUFFER_AREA_START;
            std::memcpy(test.rdram.data() + writeBufAddr, payload.data(), payload.size());

            setRegU32(test.ctx, 4, fileAddr);
            setRegU32(test.ctx, 5, PS2_FIO_WRITE_CREATE_TRUNC);
            fioOpen(test.rdram.data(), &test.ctx, &test.runtime);
            int32_t fd = getRegS32(&test.ctx, 2);

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, writeBufAddr);
            setRegU32(test.ctx, 6, static_cast<uint32_t>(payload.size()));
            fioWrite(test.rdram.data(), &test.ctx, &test.runtime);

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            fioClose(test.rdram.data(), &test.ctx, &test.runtime);

            // Test: read back via fioRead
            setRegU32(test.ctx, 4, fileAddr);
            setRegU32(test.ctx, 5, PS2_FIO_O_RDONLY);
            fioOpen(test.rdram.data(), &test.ctx, &test.runtime);
            fd = getRegS32(&test.ctx, 2);
            t.IsTrue(fd >= 0, "fioOpen for reading should succeed");

            // Read into different buffer area
            const uint32_t readBufAddr = GUEST_BUFFER_AREA_START + 0x1000;
            std::memset(test.rdram.data() + readBufAddr, 0, payload.size());

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, readBufAddr);
            setRegU32(test.ctx, 6, static_cast<uint32_t>(payload.size()));
            fioRead(test.rdram.data(), &test.ctx, &test.runtime);

            const int32_t bytesRead = getRegS32(&test.ctx, 2);
            t.Equals(bytesRead, static_cast<int32_t>(payload.size()), 
                "fioRead should read all bytes");

            std::string readback(
                reinterpret_cast<const char*>(test.rdram.data() + readBufAddr),
                payload.size()
            );
            t.Equals(readback, payload, "fioRead content should match original");

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            fioClose(test.rdram.data(), &test.ctx, &test.runtime);
        });

        tc.Run("mc0 paths isolated from cdRoot", [](TestCase &t)
        {
            TestContext test;

            const std::string dirPath = "mc0:/ISOLATED";
            const std::string filePath = "mc0:/ISOLATED/test.txt";
            const uint32_t dirAddr = GUEST_STRING_AREA_START;
            const uint32_t fileAddr = GUEST_STRING_AREA_START + 0x100;
            
            writeGuestString(test.rdram.data(), dirAddr, dirPath);
            writeGuestString(test.rdram.data(), fileAddr, filePath);

            // Create directory and file on mc0:
            setRegU32(test.ctx, 4, dirAddr);
            fioMkdir(test.rdram.data(), &test.ctx, &test.runtime);

            setRegU32(test.ctx, 4, fileAddr);
            setRegU32(test.ctx, 5, PS2_FIO_WRITE_CREATE_TRUNC);
            fioOpen(test.rdram.data(), &test.ctx, &test.runtime);
            const int32_t fd = getRegS32(&test.ctx, 2);

            const std::string payload = "isolation test";
            const uint32_t bufAddr = GUEST_BUFFER_AREA_START;
            std::memcpy(test.rdram.data() + bufAddr, payload.data(), payload.size());

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, bufAddr);
            setRegU32(test.ctx, 6, static_cast<uint32_t>(payload.size()));
            fioWrite(test.rdram.data(), &test.ctx, &test.runtime);

            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            fioClose(test.rdram.data(), &test.ctx, &test.runtime);

            // Verify isolation
            const std::filesystem::path expectedMc = 
                test.paths.mcRoot / "ISOLATED" / "test.txt";
            const std::filesystem::path unexpectedCd = 
                test.paths.cdRoot / "ISOLATED" / "test.txt";

            t.IsTrue(std::filesystem::exists(expectedMc), 
                "mc0: file should exist under mcRoot");
            t.IsFalse(std::filesystem::exists(unexpectedCd), 
                "mc0: file should NOT exist under cdRoot");

            // Verify mcRoot directory structure
            t.IsTrue(std::filesystem::exists(test.paths.mcRoot / "ISOLATED"), 
                "mc0: directory should exist under mcRoot");
            t.IsFalse(std::filesystem::exists(test.paths.cdRoot / "ISOLATED"), 
                "mc0: directory should NOT exist under cdRoot");
        });

        tc.Run("sceMc open write read and close roundtrip through sync", [](TestCase &t)
        {
            TestContext test;

            const uint32_t dirAddr = GUEST_STRING_AREA_START + 0x400;
            const uint32_t fileAddr = GUEST_STRING_AREA_START + 0x500;
            const uint32_t writeBufAddr = GUEST_BUFFER_AREA_START + 0x300;
            const uint32_t readBufAddr = GUEST_BUFFER_AREA_START + 0x500;
            const std::string payload = "libmc roundtrip";

            writeGuestString(test.rdram.data(), dirAddr, "/SAVEDATA");
            writeGuestString(test.rdram.data(), fileAddr, "/SAVEDATA/test.bin");
            std::memcpy(test.rdram.data() + writeBufAddr, payload.data(), payload.size());

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, 0u);
            setRegU32(test.ctx, 5, 0u);
            setRegU32(test.ctx, 6, dirAddr);
            ps2_stubs::sceMcMkdir(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(getRegS32(&test.ctx, 2), 0, "sceMcMkdir should dispatch successfully");

            int32_t cmd = 0;
            t.Equals(syncMc(test.rdram, &cmd), 0, "sceMcMkdir should finish successfully");
            t.Equals(cmd, 0x0B, "sceMcSync should report MKDIR as the last command");

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, 0u);
            setRegU32(test.ctx, 5, 0u);
            setRegU32(test.ctx, 6, fileAddr);
            setRegU32(test.ctx, 7, PS2_FIO_O_RDWR | PS2_FIO_O_CREAT | PS2_FIO_O_TRUNC);
            ps2_stubs::sceMcOpen(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(getRegS32(&test.ctx, 2), 0, "sceMcOpen should dispatch successfully");

            const int32_t fd = syncMc(test.rdram, &cmd);
            t.IsTrue(fd > 0, "sceMcOpen should produce a positive descriptor in sceMcSync");
            t.Equals(cmd, 0x02, "sceMcSync should report OPEN as the last command");

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, writeBufAddr);
            setRegU32(test.ctx, 6, static_cast<uint32_t>(payload.size()));
            ps2_stubs::sceMcWrite(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(syncMc(test.rdram, &cmd), static_cast<int32_t>(payload.size()),
                     "sceMcWrite should report the full byte count via sceMcSync");
            t.Equals(cmd, 0x06, "sceMcSync should report WRITE as the last command");

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, 0u);
            setRegU32(test.ctx, 6, PS2_FIO_SEEK_SET);
            ps2_stubs::sceMcSeek(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(syncMc(test.rdram, &cmd), 0, "sceMcSeek should rewind to offset zero");
            t.Equals(cmd, 0x04, "sceMcSync should report SEEK as the last command");

            std::memset(test.rdram.data() + readBufAddr, 0, payload.size());
            clearContext(test.ctx);
            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(test.ctx, 5, readBufAddr);
            setRegU32(test.ctx, 6, static_cast<uint32_t>(payload.size()));
            ps2_stubs::sceMcRead(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(syncMc(test.rdram, &cmd), static_cast<int32_t>(payload.size()),
                     "sceMcRead should report the full byte count via sceMcSync");
            t.Equals(cmd, 0x05, "sceMcSync should report READ as the last command");

            std::string readback(reinterpret_cast<const char *>(test.rdram.data() + readBufAddr), payload.size());
            t.Equals(readback, payload, "sceMcRead should fill the guest buffer with the written payload");

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, static_cast<uint32_t>(fd));
            ps2_stubs::sceMcClose(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(syncMc(test.rdram, &cmd), 0, "sceMcClose should finish successfully");
            t.Equals(cmd, 0x03, "sceMcSync should report CLOSE as the last command");

            // GTA SA keeps the handle in one byte, so handles must be used again instead of growing with every open.
            for (int i = 0; i < 200; ++i)
            {
                clearContext(test.ctx);
                setRegU32(test.ctx, 4, 0u);
                setRegU32(test.ctx, 5, 0u);
                setRegU32(test.ctx, 6, fileAddr);
                setRegU32(test.ctx, 7, PS2_FIO_O_RDWR);
                ps2_stubs::sceMcOpen(test.rdram.data(), &test.ctx, nullptr);
                const int32_t again = syncMc(test.rdram, &cmd);
                clearContext(test.ctx);
                setRegU32(test.ctx, 4, static_cast<uint32_t>(again));
                ps2_stubs::sceMcClose(test.rdram.data(), &test.ctx, nullptr);
                if (again != fd || syncMc(test.rdram, &cmd) != 0)
                {
                    t.IsTrue(false, "sceMcOpen should use a closed handle again");
                    break;
                }
            }

            const std::filesystem::path hostPath = test.paths.mcRoot / "SAVEDATA" / "test.bin";
            t.IsTrue(std::filesystem::exists(hostPath), "sceMcOpen/sceMcWrite should create the host file under mcRoot");
        });

        tc.Run("sceMcGetDir includes dot entries and file metadata", [](TestCase &t)
        {
            TestContext test;

            std::filesystem::create_directories(test.paths.mcRoot / "SAVEDATA");
            const std::string hostPayload = "abc123";
            {
                std::ofstream out(test.paths.mcRoot / "SAVEDATA" / "game.dat", std::ios::binary);
                out.write(hostPayload.data(), static_cast<std::streamsize>(hostPayload.size()));
            }

            const uint32_t patternAddr = GUEST_STRING_AREA_START + 0x700;
            writeGuestString(test.rdram.data(), patternAddr, "/SAVEDATA/*");

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, 0u);
            setRegU32(test.ctx, 5, 0u);
            setRegU32(test.ctx, 6, patternAddr);
            setRegU32(test.ctx, 7, 0u);
            // EE n32 ABI: arguments 5 and 6 travel in $t0/$t1
            setRegU32(test.ctx, 8, 8u);
            setRegU32(test.ctx, 9, GUEST_MC_TABLE_ADDR);

            ps2_stubs::sceMcGetDir(test.rdram.data(), &test.ctx, nullptr);

            int32_t cmd = 0;
            const int32_t entryCount = syncMc(test.rdram, &cmd);
            t.Equals(cmd, 0x0D, "sceMcSync should report GETDIR as the last command");
            t.Equals(entryCount, 3, "sceMcGetDir should return '.', '..', and the matching file");

            const auto *entries = reinterpret_cast<const SceMcTblGetDir *>(test.rdram.data() + GUEST_MC_TABLE_ADDR);
            t.Equals(std::string(entries[0].entryName), std::string("."), "sceMcGetDir should return '.' first");
            t.Equals(std::string(entries[1].entryName), std::string(".."), "sceMcGetDir should return '..' second");
            t.Equals(std::string(entries[2].entryName), std::string("game.dat"), "sceMcGetDir should include the matching file entry");
            t.Equals(entries[2].fileSizeByte, static_cast<uint32_t>(hostPayload.size()),
                     "sceMcGetDir should report the host file size");
            t.IsTrue((entries[2].attrFile & 0x0080u) != 0u,
                     "sceMcGetDir file entries should carry the closed-file attribute");
        });

        tc.Run("sceMcGetInfo: mc0 always present and formatted, mc1 never present", [](TestCase &t)
        {
            TestContext test;

            constexpr uint32_t typeAddr = GUEST_BUFFER_AREA_START + 0x900;
            constexpr uint32_t freeAddr = GUEST_BUFFER_AREA_START + 0x904;
            constexpr uint32_t formatAddr = GUEST_BUFFER_AREA_START + 0x908;

            const auto getInfo = [&](uint32_t port)
            {
                clearContext(test.ctx);
                setRegU32(test.ctx, 4, port);
                setRegU32(test.ctx, 5, 0u);
                setRegU32(test.ctx, 6, typeAddr);
                setRegU32(test.ctx, 7, freeAddr);
                // EE n32 ABI: the fifth argument travels in $t0
                setRegU32(test.ctx, 8, formatAddr);
                ps2_stubs::sceMcGetInfo(test.rdram.data(), &test.ctx, nullptr);
            };

            getInfo(0u);
            int32_t cmd = 0;
            t.Equals(syncMc(test.rdram, &cmd), 0, "formatted cards should report success through sceMcSync");
            t.Equals(cmd, 0x01, "sceMcSync should report GETINFO as the last command");
            t.Equals(readGuestS32(test.rdram.data(), typeAddr), 2, "sceMcGetInfo should report a PS2 memory card");
            t.Equals(readGuestS32(test.rdram.data(), formatAddr), 1, "sceMcGetInfo should report a formatted card");
            t.IsTrue(readGuestS32(test.rdram.data(), freeAddr) >= 0x2000, "sceMcGetInfo should report plenty of free clusters");

            {
                std::ofstream keep(test.paths.mcRoot / "keep.bin", std::ios::binary);
                keep << "save";
            }

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, 0u);
            setRegU32(test.ctx, 5, 0u);
            ps2_stubs::sceMcUnformat(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(syncMc(test.rdram, &cmd), 0, "sceMcUnformat should complete successfully");

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, 0u);
            setRegU32(test.ctx, 5, 0u);
            ps2_stubs::sceMcFormat(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(syncMc(test.rdram, &cmd), 0, "sceMcFormat should complete successfully");
            t.IsTrue(std::filesystem::exists(test.paths.mcRoot / "keep.bin"),
                     "sceMcFormat/sceMcUnformat must never delete the host card folder");

            getInfo(0u);
            t.Equals(syncMc(test.rdram, &cmd), 0, "the card stays formatted after sceMcUnformat");
            t.Equals(readGuestS32(test.rdram.data(), formatAddr), 1, "sceMcGetInfo should still report a formatted card");

            getInfo(1u);
            t.IsTrue(syncMc(test.rdram, &cmd) <= -10, "slot 2 (mc1) should report no card (result <= -10)");
            t.Equals(readGuestS32(test.rdram.data(), typeAddr), 0, "slot 2 (mc1) should report card type 0 (none)");
        });

        const std::string oldSave(1000u, 'A');
        const std::string newSave(1000u, 'B');

        tc.Run("replacing a save keeps the version before it, one per slot, out of the game's sight", [=](TestCase &t)
        {
            SaveCard mc;
            writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
            writeHostFile(mc.card / "2Ryder.b", "slot 2");
            constexpr uint32_t freeAddr = GUEST_BUFFER_AREA_START + 0x904;
            mc.call(ps2_stubs::sceMcGetInfo, 0u, 0u, 0u, freeAddr);
            const int32_t freeBefore = readGuestS32(mc.test.rdram.data(), freeAddr);

            t.Equals(mc.remove("1  Big Smoke.b"), 0, "deleting the old save should succeed");
            t.IsFalse(std::filesystem::exists(mc.card / "1  Big Smoke.b"), "the old save should leave the card");
            const int32_t fd = mc.open("1Sweet.b");
            t.IsTrue(fd > 0, "the new save should open");
            t.IsTrue(std::filesystem::exists(mc.note), "a replacement should be noted until it is complete");
            t.Equals(mc.write(fd, newSave), 1000, "the new save should be written");
            t.Equals(mc.close(fd), 0, "the new save should close");

            t.IsFalse(std::filesystem::exists(mc.note), "the note should go when the new save is complete");
            t.Equals(mc.listPrevious(), std::string("1  Big Smoke.b"), "the old save should be kept");
            t.Equals(readHostFile(mc.previous / "1  Big Smoke.b"), oldSave, "the old save should be kept unchanged");
            t.Equals(mc.list(), std::string("1Sweet.b|2Ryder.b"), "the game should only see the card");
            mc.call(ps2_stubs::sceMcGetInfo, 0u, 0u, 0u, freeAddr);
            t.Equals(readGuestS32(mc.test.rdram.data(), freeAddr), freeBefore, "kept saves should not take space on the card");
            mc.start();
            t.Equals(mc.list(), std::string("1Sweet.b|2Ryder.b"), "a complete save should survive the next start");

            mc.remove("1Sweet.b");
            t.Equals(mc.save("1OG Loc.b", oldSave), 0, "a second replacement should succeed");
            mc.remove("2Ryder.b");
            t.Equals(mc.save("2Ryder.b", newSave), 0, "a replacement under the same name should succeed");
            t.Equals(mc.listPrevious(), std::string("1Sweet.b|2Ryder.b"), "one version should be kept per slot");
            t.Equals(readHostFile(mc.previous / "2Ryder.b"), std::string("slot 2"), "slot 2 should keep its own old save");
        });

        tc.Run("a save that was cut off is replaced by the version before it at the next start", [=](TestCase &t)
        {
            for (const std::string name : {"1Sweet.b", "1  Big Smoke.b"}) // another name, the same name
            {
                for (const size_t written : {size_t{0}, size_t{400}})
                {
                    SaveCard mc;
                    writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
                    const auto time = std::filesystem::last_write_time(mc.card / "1  Big Smoke.b") - std::chrono::hours(5);
                    std::filesystem::last_write_time(mc.card / "1  Big Smoke.b", time);

                    mc.remove("1  Big Smoke.b");
                    const int32_t fd = mc.open(name);
                    mc.write(fd, newSave.substr(0u, written));
                    mc.start();
                    t.Equals(mc.list(), std::string("1  Big Smoke.b"), "the old save should be back, alone in its slot");
                    t.Equals(readHostFile(mc.card / "1  Big Smoke.b"), oldSave, "the old save should be back unchanged");
                    t.IsTrue(std::filesystem::last_write_time(mc.card / "1  Big Smoke.b") == time,
                             "the old save should keep its date: the game loads the newest one");
                    t.IsFalse(std::filesystem::exists(mc.note), "the note should be used once");

                    mc.remove("1  Big Smoke.b");
                    t.Equals(mc.save(name, newSave), 0, "saving should work again after that");
                    t.Equals(mc.listPrevious(), std::string("1  Big Smoke.b"), "and keep the old save again");
                }
            }
        });

        tc.Run("a save comes back by itself only when the game was replacing it", [=](TestCase &t)
        {
            {
                SaveCard mc;
                writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
                mc.remove("1  Big Smoke.b");
                mc.start();
                t.Equals(mc.list(), std::string(), "a delete alone may be meant: it should stay deleted");
                t.Equals(mc.listPrevious(), std::string("1  Big Smoke.b"), "but the save should be kept");
            }
            {
                SaveCard mc;
                writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
                mc.remove("1  Big Smoke.b");
                mc.list(); // the menu looks at the card after deleting a save
                mc.write(mc.open("1Sweet.b"), "cut off");
                mc.start();
                t.Equals(mc.list(), std::string("1Sweet.b"), "a save deleted in the menu should not come back");
                t.Equals(mc.listPrevious(), std::string("1  Big Smoke.b"), "but it should be kept");
            }
            {
                SaveCard mc;
                writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
                mc.remove("1  Big Smoke.b");
                mc.write(mc.open("2Sweet.b"), "cut off");
                mc.start();
                t.Equals(mc.list(), std::string("2Sweet.b"), "another slot is not a replacement");
            }
            {
                SaveCard mc;
                writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
                mc.remove("1  Big Smoke.b");
                mc.write(mc.open("1Sweet.b"), newSave);
                mc.start();
                t.Equals(mc.list(), std::string("1Sweet.b"), "a new save of full size should stay");
                t.Equals(mc.listPrevious(), std::string("1  Big Smoke.b"), "with the old one kept");
            }
            {
                SaveCard mc;
                writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
                mc.remove("1  Big Smoke.b");
                mc.write(mc.open("1Sweet.b"), "cut off");
                writeHostFile(mc.card / "1Copied by hand.b", oldSave);
                mc.start();
                t.Equals(mc.list(), std::string("1Copied by hand.b|1Sweet.b"), "a slot with another save should be left alone");
            }
        });

        tc.Run("a cut off save does not push out the complete version that is kept", [=](TestCase &t)
        {
            SaveCard mc;
            std::filesystem::create_directories(mc.previous);
            writeHostFile(mc.previous / "1  Big Smoke.b", oldSave);
            writeHostFile(mc.card / "1Sweet.b", "cut off");
            t.Equals(mc.remove("1Sweet.b"), 0, "the cut off save should be deleted");
            const int32_t fd = mc.open("1Ryder.b");
            t.Equals(mc.listPrevious(), std::string("1  Big Smoke.b"), "the complete save should still be kept");
            mc.write(fd, "cut off again");
            mc.start();
            t.Equals(mc.list(), std::string("1  Big Smoke.b"), "and come back when the next save is cut off as well");
        });

        tc.Run("a file that is overwritten without a delete is kept too", [=](TestCase &t)
        {
            SaveCard mc;
            writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
            t.Equals(mc.save("1  Big Smoke.b", newSave), 0, "overwriting should succeed");
            t.Equals(readHostFile(mc.card / "1  Big Smoke.b"), newSave, "the card should hold the new save");
            t.Equals(readHostFile(mc.previous / "1  Big Smoke.b"), oldSave, "the old save should be kept");
            t.Equals(mc.listPrevious(), std::string("1  Big Smoke.b"), "nothing else should be left there");
            t.IsFalse(std::filesystem::exists(mc.note), "the note should be gone");
        });

        tc.Run("saving works when the previous version cannot be kept", [=](TestCase &t)
        {
            SaveCard mc;
            writeHostFile(mc.previousRoot, "a file where the folder should be");
            writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
            t.Equals(mc.remove("1  Big Smoke.b"), 0, "deleting should succeed");
            t.Equals(mc.save("1Sweet.b", newSave), 0, "saving should succeed");
            mc.start();
            t.Equals(mc.list(), std::string("1Sweet.b"), "the card should hold the new save only");
            t.Equals(readHostFile(mc.card / "1Sweet.b"), newSave, "the new save should be complete");
        });

#if defined(_WIN32)
        tc.Run("a save that fails leaves the version before it in its slot", [=](TestCase &t)
        {
            SaveCard mc;
            writeHostFile(mc.card / "1  Big Smoke.b", oldSave);
            mc.remove("1  Big Smoke.b");
            const int32_t fd = mc.open("1Sweet.b");
            t.Equals(mc.write(fd, newSave.substr(0u, 400u)), 400, "the first block should be written");

            // Another program locks the next bytes, so the second write fails.
            FILE *other = ::_wfopen((mc.card / "1Sweet.b").c_str(), L"r+b");
            std::fseek(other, 400, SEEK_SET);
            t.Equals(::_locking(::_fileno(other), _LK_NBLCK, 600), 0, "the test should get its lock");
            t.IsTrue(mc.write(fd, newSave.substr(0u, 600u)) < 0, "the second block should fail");
            std::fseek(other, 400, SEEK_SET);
            ::_locking(::_fileno(other), _LK_UNLCK, 600);
            std::fclose(other);

            t.IsTrue(mc.close(fd) < 0, "the game should hear that saving failed");
            t.Equals(mc.list(), std::string("1  Big Smoke.b"), "the old save should be back at once");
            t.Equals(readHostFile(mc.card / "1  Big Smoke.b"), oldSave, "the old save should be unchanged");
        });
#endif

        tc.Run("mc0 root precedence: PS2X_MC0_DIR > Documents > legacy", [](TestCase &t)
        {
            const std::filesystem::path legacy = std::filesystem::temp_directory_path() / "legacy" / "mc0";
            const std::filesystem::path docs = std::filesystem::temp_directory_path() / "Docs";
            const std::filesystem::path env = std::filesystem::temp_directory_path() / "envcard";
            const std::filesystem::path sub = ps2_mc_root::documentsSubdirectory();

            ps2_mc_root::Resolution r = ps2_mc_root::choose(env, docs, legacy);
            t.IsTrue(r.source == ps2_mc_root::Source::Environment, "an absolute PS2X_MC0_DIR wins");
            t.IsTrue(r.path == env.lexically_normal(), "PS2X_MC0_DIR is used as-is");

            r = ps2_mc_root::choose(std::filesystem::path("relative/card"), docs, legacy);
            t.IsTrue(r.source != ps2_mc_root::Source::Environment, "a relative PS2X_MC0_DIR is ignored");

            r = ps2_mc_root::choose(std::nullopt, docs, legacy);
            if (sub.empty())
            {
                t.IsTrue(r.source == ps2_mc_root::Source::Legacy, "no Documents subfolder configured -> legacy");
            }
            else
            {
                t.IsTrue(r.source == ps2_mc_root::Source::Documents, "Documents is the default");
                t.IsTrue(r.path == (docs / sub).lexically_normal(), "Documents default appends the subfolder");
                t.IsTrue(sub == std::filesystem::path("GTA San Andreas User Files/PS2").lexically_normal(),
                         "default subfolder");
            }

            r = ps2_mc_root::choose(std::nullopt, std::filesystem::path{}, legacy);
            t.IsTrue(r.source == ps2_mc_root::Source::Legacy, "unknown Documents -> legacy <ELF dir>/mc0");
            t.IsTrue(r.path == legacy, "legacy path is kept");
        });

        tc.Run("PS2X_MC0_DIR (non-ASCII temp dir) is used by configureIoPathsFromElf and created on first use", [](TestCase &t)
        {
            TempPaths temp = makeTempPaths();
            // "Sauvegardes é ü 存档" in UTF-8: exercises wide-char paths on Windows.
            const std::u8string leaf = u8"Sauvegardes é ü 存档";
            const std::filesystem::path cardDir = temp.base / "Docs" / std::filesystem::path(leaf) / "PS2";

            const PS2Runtime::IoPaths oldPaths = PS2Runtime::getIoPaths();
            const std::optional<std::filesystem::path> oldEnv = ps2_mc_root::environmentOverride();
#if defined(_WIN32)
            _wputenv_s(L"PS2X_MC0_DIR", cardDir.wstring().c_str());
#else
            setenv("PS2X_MC0_DIR", cardDir.c_str(), 1);
#endif
            const ps2_mc_root::Resolution resolved = ps2_mc_root::resolve(temp.cdRoot / "mc0");
            PS2Runtime::configureIoPathsFromElf((temp.cdRoot / "SLUS_209.46").string());
            const std::filesystem::path configured = PS2Runtime::getIoPaths().mcRoot;
#if defined(_WIN32)
            _wputenv_s(L"PS2X_MC0_DIR", oldEnv ? oldEnv->wstring().c_str() : L"");
#else
            if (oldEnv)
                setenv("PS2X_MC0_DIR", oldEnv->c_str(), 1);
            else
                unsetenv("PS2X_MC0_DIR");
#endif

            t.IsTrue(resolved.source == ps2_mc_root::Source::Environment, "PS2X_MC0_DIR should be honoured");
            t.IsTrue(resolved.path == cardDir.lexically_normal(), "resolve() should return PS2X_MC0_DIR");
            t.IsTrue(configured == cardDir.lexically_normal(), "configureIoPathsFromElf should use PS2X_MC0_DIR");
            t.IsFalse(std::filesystem::exists(cardDir), "resolving must not create the folder");

            std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
            R5900Context ctx{};
            ps2_stubs::sceMcInit(rdram.data(), &ctx, nullptr);
            t.IsTrue(std::filesystem::is_directory(cardDir), "sceMcInit should create the card folder");
            t.IsFalse(std::filesystem::exists(cardDir.parent_path() / "mc1"), "no mc1 folder should be created");

            constexpr uint32_t pathAddr = GUEST_STRING_AREA_START + 0xC00;
            constexpr uint32_t dataAddr = GUEST_BUFFER_AREA_START + 0xA00;
            writeGuestString(rdram.data(), pathAddr, "/BASLUS-20946GTA50000");
            clearContext(ctx);
            setRegU32(ctx, 4, 0u);
            setRegU32(ctx, 5, 0u);
            setRegU32(ctx, 6, pathAddr);
            ps2_stubs::sceMcMkdir(rdram.data(), &ctx, nullptr);
            t.Equals(syncMc(rdram), 0, "sceMcMkdir should work under a non-ASCII root");

            writeGuestString(rdram.data(), pathAddr, "/BASLUS-20946GTA50000/GTASAsf1.b");
            clearContext(ctx);
            setRegU32(ctx, 4, 0u);
            setRegU32(ctx, 5, 0u);
            setRegU32(ctx, 6, pathAddr);
            setRegU32(ctx, 7, PS2_FIO_WRITE_CREATE_TRUNC);
            ps2_stubs::sceMcOpen(rdram.data(), &ctx, nullptr);
            const int32_t fd = syncMc(rdram);
            t.IsTrue(fd > 0, "sceMcOpen should create a file under a non-ASCII root");

            std::memcpy(rdram.data() + dataAddr, "GTA", 4);
            clearContext(ctx);
            setRegU32(ctx, 4, static_cast<uint32_t>(fd));
            setRegU32(ctx, 5, dataAddr);
            setRegU32(ctx, 6, 4u);
            ps2_stubs::sceMcWrite(rdram.data(), &ctx, nullptr);
            t.Equals(syncMc(rdram), 4, "sceMcWrite should write 4 bytes");

            clearContext(ctx);
            setRegU32(ctx, 4, static_cast<uint32_t>(fd));
            ps2_stubs::sceMcClose(rdram.data(), &ctx, nullptr);
            t.Equals(syncMc(rdram), 0, "sceMcClose should succeed");

            const std::filesystem::path saved = cardDir / "BASLUS-20946GTA50000" / "GTASAsf1.b";
            std::error_code ec;
            t.Equals(static_cast<int32_t>(std::filesystem::file_size(saved, ec)), 4,
                     "the save file should be on disk under PS2X_MC0_DIR");

            PS2Runtime::setIoPaths(oldPaths);
        });

        tc.Run("sceMcEnd resets libmc state so sync reports no active command", [](TestCase &t)
        {
            TestContext test;

            constexpr uint32_t dirAddr = GUEST_STRING_AREA_START + 0xB00;

            clearContext(test.ctx);
            ps2_stubs::sceMcInit(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(getRegS32(&test.ctx, 2), 0, "sceMcInit should succeed");

            writeGuestString(test.rdram.data(), dirAddr, "/SAVEDATA");
            clearContext(test.ctx);
            setRegU32(test.ctx, 4, 0u);
            setRegU32(test.ctx, 5, 0u);
            setRegU32(test.ctx, 6, dirAddr);
            ps2_stubs::sceMcMkdir(test.rdram.data(), &test.ctx, nullptr);
            int32_t cmd = 0;
            t.Equals(syncMc(test.rdram, &cmd), 0, "sceMcMkdir should complete before teardown");
            t.Equals(cmd, 0x0B, "sceMcSync should report MKDIR before teardown");

            clearContext(test.ctx);
            ps2_stubs::sceMcEnd(test.rdram.data(), &test.ctx, nullptr);
            t.Equals(getRegS32(&test.ctx, 2), 0, "sceMcEnd should succeed");

            // libmc semantics: with no async command pending, sceMcSync returns -1
            // and leaves the cmd/result out-parameters untouched.
            R5900Context syncCtx{};
            setRegU32(syncCtx, 4, 0u);
            setRegU32(syncCtx, 5, GUEST_MC_SYNC_CMD_ADDR);
            setRegU32(syncCtx, 6, GUEST_MC_SYNC_RESULT_ADDR);
            ps2_stubs::sceMcSync(test.rdram.data(), &syncCtx, nullptr);
            t.Equals(getRegS32(&syncCtx, 2), -1,
                     "sceMcSync after sceMcEnd should report that no command is active");
        });

        tc.Run("sceIoctl cmd1 updates wait flag state", [](TestCase &t)
        {
            TestContext test;

            constexpr uint32_t statusAddr = GUEST_BUFFER_AREA_START + 0x1800;
            const uint32_t busy = 1u;
            std::memcpy(test.rdram.data() + statusAddr, &busy, sizeof(busy));

            setRegU32(test.ctx, 4, 3u);          // fd
            setRegU32(test.ctx, 5, 1u);          // cmd
            setRegU32(test.ctx, 6, statusAddr);  // arg

            ps2_stubs::sceIoctl(test.rdram.data(), &test.ctx, nullptr);

            t.Equals(getRegS32(&test.ctx, 2), 0, "sceIoctl cmd1 should return success");

            uint32_t state = 0xFFFFFFFFu;
            std::memcpy(&state, test.rdram.data() + statusAddr, sizeof(state));
            t.Equals(state, 0u, "sceIoctl cmd1 should clear wait state from busy to ready");
        });

        tc.Run("sceCdSearchFile resolves movie filenames with zero-padded host leaf", [](TestCase &t)
        {
            TestContext test;

            std::filesystem::create_directories(test.paths.cdRoot / "movie");
            {
                std::ofstream out(test.paths.cdRoot / "movie" / "mv_016.pss", std::ios::binary);
                const std::string payload = "pss";
                out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
            }

            constexpr uint32_t fileAddr = GUEST_BUFFER_AREA_START + 0x1A00;
            constexpr uint32_t pathAddr = GUEST_STRING_AREA_START + 0xA00;
            writeGuestString(test.rdram.data(), pathAddr, "\\MOVIE\\MV_16.PSS;1");

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, fileAddr);
            setRegU32(test.ctx, 5, pathAddr);
            ps2_stubs::sceCdSearchFile(test.rdram.data(), &test.ctx, nullptr);

            t.Equals(getRegS32(&test.ctx, 2), 1, "sceCdSearchFile should resolve the extracted movie file");
            t.Equals(readGuestU32(test.rdram.data(), fileAddr + 4), 3u,
                     "sceCdSearchFile should report the host file size");
            t.IsTrue(readGuestU32(test.rdram.data(), fileAddr + 0) >= 0x00100000u,
                     "sceCdSearchFile should assign a pseudo LSN for the resolved host file");
        });

        tc.Run("sceCdLayerSearchFile resolves host files regardless of layer", [](TestCase &t)
        {
            TestContext test;

            std::filesystem::create_directories(test.paths.cdRoot / "modules");
            {
                std::ofstream out(test.paths.cdRoot / "modules" / "ioprp310.img", std::ios::binary);
                const std::string payload = "romdir";
                out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
            }

            constexpr uint32_t fileAddr = GUEST_BUFFER_AREA_START + 0x1B00;
            constexpr uint32_t pathAddr = GUEST_STRING_AREA_START + 0xB00;
            writeGuestString(test.rdram.data(), pathAddr, "\\MODULES\\IOPRP310.IMG;1");

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, fileAddr);
            setRegU32(test.ctx, 5, pathAddr);
            setRegU32(test.ctx, 6, 1u); // second layer
            ps2_stubs::sceCdLayerSearchFile(test.rdram.data(), &test.ctx, nullptr);

            t.Equals(getRegS32(&test.ctx, 2), 1, "sceCdLayerSearchFile should resolve the extracted file");
            t.Equals(readGuestU32(test.rdram.data(), fileAddr + 4), 6u,
                     "sceCdLayerSearchFile should report the host file size");
        });

        tc.Run("sceCdRead reads from explicit cdImage path", [](TestCase &t)
        {
            TestContext test;

            constexpr uint32_t kSectorSize = 2048u;
            constexpr uint32_t bufAddr = GUEST_BUFFER_AREA_START + 0x1C80;
            const std::filesystem::path imagePath = test.paths.base / "disc.iso";
            {
                std::vector<uint8_t> sector(kSectorSize, 0);
                const char payload[] = "cd-image";
                std::memcpy(sector.data(), payload, sizeof(payload) - 1);

                std::ofstream out(imagePath, std::ios::binary);
                out.write(reinterpret_cast<const char *>(sector.data()),
                          static_cast<std::streamsize>(sector.size()));
            }

            PS2Runtime::IoPaths ioPaths;
            ioPaths.elfDirectory = test.paths.cdRoot;
            ioPaths.hostRoot = test.paths.cdRoot;
            ioPaths.cdRoot = test.paths.cdRoot;
            ioPaths.mcRoot = test.paths.mcRoot;
            ioPaths.cdImage = imagePath;
            PS2Runtime::setIoPaths(ioPaths);

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, 0u);
            setRegU32(test.ctx, 5, 1u);
            setRegU32(test.ctx, 6, bufAddr);
            ps2_stubs::sceCdRead(test.rdram.data(), &test.ctx, nullptr);

            t.Equals(getRegS32(&test.ctx, 2), 1, "sceCdRead should succeed when cdImage is configured");
            t.Equals(std::memcmp(test.rdram.data() + bufAddr, "cd-image", 8), 0,
                     "sceCdRead should copy sector data from the configured image");
        });

        tc.Run("sceCdReadIOPm writes sectors into IOP RAM and leaves EE RAM alone", [](TestCase &t)
        {
            TestContext test;
            PS2Runtime runtime;

            constexpr uint32_t kSectorSize = 2048u;
            const std::filesystem::path imagePath = test.paths.base / "disc.iso";
            {
                std::vector<uint8_t> sector(kSectorSize, 0);
                const char payload[] = "iop-read";
                std::memcpy(sector.data(), payload, sizeof(payload) - 1);
                std::ofstream out(imagePath, std::ios::binary);
                out.write(reinterpret_cast<const char *>(sector.data()), static_cast<std::streamsize>(sector.size()));
            }

            PS2Runtime::IoPaths ioPaths;
            ioPaths.elfDirectory = test.paths.cdRoot;
            ioPaths.hostRoot = test.paths.cdRoot;
            ioPaths.cdRoot = test.paths.cdRoot;
            ioPaths.mcRoot = test.paths.mcRoot;
            ioPaths.cdImage = imagePath;
            PS2Runtime::setIoPaths(ioPaths);

            const uint32_t iopBuffer = runtime.allocateIopMemory(kSectorSize, 64u);
            t.IsTrue(iopBuffer != 0u, "the test needs an IOP buffer");
            std::memset(test.rdram.data() + iopBuffer, 0x5A, 8u);

            clearContext(test.ctx);
            setRegU32(test.ctx, 4, 0u);
            setRegU32(test.ctx, 5, 1u);
            setRegU32(test.ctx, 6, iopBuffer);
            ps2_stubs::sceCdReadIOPm(test.rdram.data(), &test.ctx, &runtime);

            char iopBytes[8] = {};
            t.Equals(getRegS32(&test.ctx, 2), 1, "sceCdReadIOPm should accept the read");
            t.IsTrue(runtime.readIopMemory(iopBuffer, iopBytes, sizeof(iopBytes)) &&
                         std::memcmp(iopBytes, "iop-read", 8) == 0,
                     "sceCdReadIOPm should copy sector data into IOP RAM");
            t.Equals(test.rdram[iopBuffer], static_cast<uint8_t>(0x5Au),
                     "sceCdReadIOPm must not write the IOP address into EE RAM");
        });
    });
}
