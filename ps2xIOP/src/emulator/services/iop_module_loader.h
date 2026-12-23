#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace ps2x::iop
{
    class IopHost;
}

namespace ps2x::iop::detail
{
    class IopMemory;

    enum class IopImageLoadError : uint8_t
    {
        None,
        InvalidElf,
        ArenaExhausted,
        MalformedImage,
    };

    struct IopImageLoadResult
    {
        IopImageLoadError error = IopImageLoadError::MalformedImage;
        uint32_t base = 0;
        uint32_t size = 0;
        uint32_t entry = 0;
        uint32_t gp = 0;
        bool relocationsComplete = true;
        bool reserved = false; // base..base+size is an IopMemory allocation the caller frees on unload

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return error == IopImageLoadError::None;
        }
    };

    class IopModuleLoader
    {
    public:
        [[nodiscard]] static bool readWholeHostFile(IopHost &host, std::string_view guestPath, std::vector<uint8_t> &bytes);
        [[nodiscard]] static bool readElfFromGuest(IopHost &host, uint32_t guestAddress, std::vector<uint8_t> &bytes);
        [[nodiscard]] static bool readElfFromIopRam(const IopMemory &memory, uint32_t iopAddress, std::vector<uint8_t> &bytes);
        [[nodiscard]] static IopImageLoadResult load(std::span<const uint8_t> image, IopMemory &memory);
        // GTA San Andreas, CDSTREAM.IRX: cures a deadlock in the game's own sound code. One thread of IOPAUDIO (the
        // loader) reads sound banks on channel 2 and also the music that another thread asks for on channel 3, and each
        // side locks the drive for its channel. If the music locks it just after the loader looked for music requests,
        // the loader's own lock is refused ("Channel 3 is already locked") and its read waits for channel 3, which waits
        // for the loader: nothing is read any more and the game shows "Error reading the disc". With the fix the loader
        // takes the lock over; the music gets its turn right after. Returns true if the module was found and changed.
        static bool fixStreamLockDeadlock(IopMemory &memory, uint32_t base, uint32_t size);
        // Lays out the (argc, argv) a module entry receives, as loadcore does: argv[0] is the module
        // name, then each NUL-terminated string of the SIF argument block, then a NULL terminator.
        // The block is meant to be copied to IOP address `base`; argv pointers are absolute.
        [[nodiscard]] static std::vector<uint8_t> buildStartArguments(std::string_view moduleName,
                                                                      std::span<const uint8_t> arguments,
                                                                      uint32_t base,
                                                                      uint32_t &argc);
    };
}
