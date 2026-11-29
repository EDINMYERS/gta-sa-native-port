#include "iop_format.h"

#include "../core/iop_cpu.h"
#include "../core/iop_memory.h"

#include <algorithm>
#include <cstdio>
#include <string_view>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr size_t kMaxStringArg = 1024u;
        constexpr size_t kMaxFormat = 2048u;
        // Bounds a width or precision so a corrupt "%999999d" cannot allocate megabytes per log line.
        constexpr int kMaxFieldWidth = 512;
        constexpr const char *kBadPointer = "(bad ptr)";

        // Formats one host conversion of any length into `out`.
        template <typename T>
        void appendFormatted(std::string &out, const std::string &spec, T value)
        {
            const int needed = std::snprintf(nullptr, 0, spec.c_str(), value);
            if (needed <= 0)
                return;
            std::string formatted(static_cast<size_t>(needed) + 1u, '\0');
            std::snprintf(formatted.data(), formatted.size(), spec.c_str(), value);
            formatted.resize(static_cast<size_t>(needed));
            out += formatted;
        }
    }

    bool isReadableIopAddress(uint32_t address) noexcept
    {
        const uint32_t phys = IopMemory::physicalAddress(address);
        return phys < IopMemory::RamSize ||
               (phys >= IopMemory::ScratchBase && phys < IopMemory::ScratchBase + IopMemory::ScratchSize);
    }

    std::optional<std::string> readIopStringSafe(const IopMemory &memory, uint32_t address, size_t limit)
    {
        if (!isReadableIopAddress(address))
            return std::nullopt;
        std::string result;
        for (size_t i = 0; i < limit; ++i)
        {
            const uint32_t at = address + static_cast<uint32_t>(i);
            if (!isReadableIopAddress(at))
                break;
            const char ch = static_cast<char>(memory.read8(at));
            if (ch == '\0')
                break;
            result.push_back(ch);
        }
        return result;
    }

    uint32_t readIopWordSafe(const IopMemory &memory, uint32_t address)
    {
        if ((address & 3u) != 0u || !isReadableIopAddress(address) || !isReadableIopAddress(address + 3u))
            return 0u;
        return memory.read32(address);
    }

    std::string formatIopString(const IopMemory &memory,
                                const std::string &format,
                                const std::function<uint32_t()> &nextArg)
    {
        std::string out;
        out.reserve(format.size() + 32u);
        for (size_t i = 0; i < format.size(); ++i)
        {
            const char c = format[i];
            if (c != '%')
            {
                out.push_back(c);
                continue;
            }

            // Rebuild the conversion spec for the host snprintf, dropping length modifiers since
            // every guest argument is a 32-bit word.
            std::string spec = "%";
            size_t j = i + 1u;
            while (j < format.size() && std::string_view("-+ #0").find(format[j]) != std::string_view::npos)
                spec.push_back(format[j++]);

            // Returns the field value, or -1 when absent; '*' takes it from the next argument.
            const auto readCount = [&](bool &fromStar) -> int
            {
                fromStar = false;
                if (j < format.size() && format[j] == '*')
                {
                    ++j;
                    fromStar = true;
                    return static_cast<int>(static_cast<int32_t>(nextArg()));
                }
                if (j >= format.size() || format[j] < '0' || format[j] > '9')
                    return -1;
                int value = 0;
                while (j < format.size() && format[j] >= '0' && format[j] <= '9')
                {
                    value = std::min(value * 10 + (format[j] - '0'), kMaxFieldWidth);
                    ++j;
                }
                return value;
            };

            bool starWidth = false;
            int width = readCount(starWidth);
            if (starWidth && width < 0)
            {
                // A negative '*' width is the '-' flag plus a positive width.
                spec.push_back('-');
                width = width == INT32_MIN ? kMaxFieldWidth : -width;
            }
            if (width >= 0)
                spec += std::to_string(std::min(width, kMaxFieldWidth));

            if (j < format.size() && format[j] == '.')
            {
                ++j;
                bool starPrecision = false;
                const int precision = readCount(starPrecision);
                // A negative '*' precision behaves as if none was given; a bare '.' means zero.
                if (!(starPrecision && precision < 0))
                    spec += "." + std::to_string(std::min(std::max(precision, 0), kMaxFieldWidth));
            }
            while (j < format.size() && std::string_view("hlLqjzt").find(format[j]) != std::string_view::npos)
                ++j;
            if (j >= format.size())
            {
                out.append(format, i, std::string::npos);
                break;
            }

            const char conv = format[j];
            switch (conv)
            {
            case '%':
                out.push_back('%');
                break;
            case 'd':
            case 'i':
                spec.push_back('d');
                appendFormatted(out, spec, static_cast<int>(static_cast<int32_t>(nextArg())));
                break;
            case 'u':
            case 'x':
            case 'X':
            case 'o':
                spec.push_back(conv);
                appendFormatted(out, spec, static_cast<unsigned>(nextArg()));
                break;
            case 'c':
                spec.push_back('c');
                appendFormatted(out, spec, static_cast<int>(nextArg() & 0xFFu));
                break;
            case 'p':
                spec.push_back('x');
                appendFormatted(out, spec, static_cast<unsigned>(nextArg()));
                break;
            case 's':
            {
                const uint32_t address = nextArg();
                std::string text;
                if (address == 0u)
                    text = "(null)";
                else if (auto guest = readIopStringSafe(memory, address, kMaxStringArg))
                    text = std::move(*guest);
                else
                    text = kBadPointer;
                spec.push_back('s');
                appendFormatted(out, spec, text.c_str());
                break;
            }
            default:
                // Unknown conversion: keep it verbatim so the log still shows what was intended.
                out.append(format, i, j - i + 1u);
                break;
            }
            i = j;
        }
        return out;
    }

    std::string formatIopVarargs(const IopMemory &memory,
                                 const IopCpuState &cpu,
                                 uint32_t formatAddress,
                                 uint32_t firstArgSlot)
    {
        const auto format = readIopStringSafe(memory, formatAddress, kMaxFormat);
        if (!format)
            return kBadPointer;
        uint32_t slot = firstArgSlot;
        const auto nextArg = [&]() -> uint32_t
        {
            const uint32_t index = slot++;
            // The caller reserves home slots for a0..a3 at sp+0..15, so word n lives at sp+4n.
            return index < 4u ? cpu.gpr[4u + index] : readIopWordSafe(memory, cpu.gpr[29] + index * 4u);
        };
        return formatIopString(memory, *format, nextArg);
    }
}
