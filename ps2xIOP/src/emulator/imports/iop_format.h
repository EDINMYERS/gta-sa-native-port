#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace ps2x::iop::detail
{
    struct IopCpuState;
    class IopMemory;

    // True when `address` maps to IOP RAM or the scratchpad. Logging must never read hardware
    // registers: SIO2 and SPU2 ports change state on read.
    [[nodiscard]] bool isReadableIopAddress(uint32_t address) noexcept;

    // Reads a NUL-terminated guest string of at most `limit` bytes, stopping where readable memory
    // ends. Returns nullopt when `address` itself is not readable.
    [[nodiscard]] std::optional<std::string> readIopStringSafe(const IopMemory &memory, uint32_t address, size_t limit);

    // Reads an argument word, or 0 when the address is unaligned or not readable.
    [[nodiscard]] uint32_t readIopWordSafe(const IopMemory &memory, uint32_t address);

    // Expands a guest printf-style format. IOP code is 32-bit integer only, so every argument is
    // one word fetched in order through `nextArg` (registers first, then the caller's stack).
    // A %s argument that does not point into readable memory prints "(bad ptr)".
    [[nodiscard]] std::string formatIopString(const IopMemory &memory,
                                              const std::string &format,
                                              const std::function<uint32_t()> &nextArg);

    // Expands printf(format, ...) using the o32 varargs layout: the format address is read from
    // the caller, and argument words start at register slot `firstArgSlot` (a0 = slot 0), continue
    // through a3, then at sp+16+4n. An unreadable format prints "(bad ptr)".
    [[nodiscard]] std::string formatIopVarargs(const IopMemory &memory,
                                               const IopCpuState &cpu,
                                               uint32_t formatAddress,
                                               uint32_t firstArgSlot);
}
