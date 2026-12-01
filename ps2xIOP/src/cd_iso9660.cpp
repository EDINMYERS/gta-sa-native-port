#include "ps2x/iop/cd_iso9660.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace ps2x::iop
{
    namespace
    {
        constexpr uint32_t kSectorSize = 2048u;
        constexpr uint32_t kPrimaryVolumeDescriptorLsn = 16u;
        constexpr uint8_t kFlagDirectory = 0x02u;
        constexpr uint8_t kFlagMultiExtent = 0x80u;
        // A corrupt image must not make one search read gigabytes of "directory".
        constexpr uint64_t kMaxDirectoryBytes = 16u * 1024u * 1024u;

        uint32_t readLe32(const uint8_t *source)
        {
            return static_cast<uint32_t>(source[0]) | (static_cast<uint32_t>(source[1]) << 8u) |
                   (static_cast<uint32_t>(source[2]) << 16u) | (static_cast<uint32_t>(source[3]) << 24u);
        }

        uint64_t sectorsFor(uint64_t bytes)
        {
            return (bytes + kSectorSize - 1u) / kSectorSize;
        }
    }

    std::string iso9660NormalizeName(std::string_view value)
    {
        std::string result(value);
        const size_t semicolon = result.rfind(';');
        if (semicolon != std::string::npos &&
            std::all_of(result.begin() + static_cast<std::ptrdiff_t>(semicolon + 1u), result.end(),
                        [](unsigned char ch)
                        { return std::isdigit(ch) != 0; }))
        {
            result.resize(semicolon);
        }
        if (result.size() > 1u && result.back() == '.')
            result.pop_back();
        std::transform(result.begin(), result.end(), result.begin(),
                       [](unsigned char ch)
                       { return static_cast<char>(std::toupper(ch)); });
        return result;
    }

    Iso9660Reader::Iso9660Reader(Iso9660SectorReader reader)
        : m_reader(std::move(reader))
    {
    }

    bool Iso9660Reader::open()
    {
        m_valid = false;
        m_directories.clear();
        std::array<uint8_t, kSectorSize> sector{};
        if (!m_reader || !m_reader(kPrimaryVolumeDescriptorLsn, sector.data()))
            return false;
        if (sector[0] != 1u || std::memcmp(sector.data() + 1u, "CD001", 5u) != 0)
            return false;
        if ((sector[128] | (sector[129] << 8u)) != kSectorSize)
            return false;
        const uint8_t *root = sector.data() + 156u;
        if (root[0] < 34u || (root[25] & kFlagDirectory) == 0u)
            return false;
        m_volumeSectors = readLe32(sector.data() + 80u);
        m_rootLsn = readLe32(root + 2u);
        m_rootSize = readLe32(root + 10u);
        m_valid = true;
        return true;
    }

    const std::vector<Iso9660Reader::Named> *Iso9660Reader::directory(uint32_t lsn, uint64_t size)
    {
        const auto cached = m_directories.find(lsn);
        if (cached != m_directories.end())
            return &cached->second;

        std::vector<Named> entries;
        const uint64_t bytes = std::min<uint64_t>(size, kMaxDirectoryBytes);
        const uint64_t sectors = sectorsFor(bytes);
        std::array<uint8_t, kSectorSize> sector{};
        Named *open = nullptr; // last entry, while its multi-extent flag says more extents follow
        for (uint64_t index = 0u; index < sectors; ++index)
        {
            if (!m_reader(lsn + static_cast<uint32_t>(index), sector.data()))
                return nullptr;
            size_t offset = 0u;
            while (offset < kSectorSize)
            {
                const uint8_t recordSize = sector[offset];
                if (recordSize == 0u)
                    break; // the rest of this sector is padding
                if (recordSize < 34u || offset + recordSize > kSectorSize)
                    break;
                const uint8_t *record = sector.data() + offset;
                offset += recordSize;
                const uint8_t nameSize = record[32];
                if (33u + static_cast<size_t>(nameSize) > recordSize)
                    continue;
                if (nameSize == 1u && (record[33] == 0u || record[33] == 1u))
                    continue; // "." and ".."
                const uint32_t extentLsn = readLe32(record + 2u);
                const uint32_t extentSize = readLe32(record + 10u);
                const uint8_t flags = record[25];
                std::string name = iso9660NormalizeName(
                    std::string_view(reinterpret_cast<const char *>(record + 33u), nameSize));

                if (open != nullptr && open->name == name)
                {
                    const uint64_t expected = static_cast<uint64_t>(open->entry.lsn) + sectorsFor(open->entry.size);
                    if (extentLsn != expected)
                        open->entry.contiguous = false;
                    open->entry.size += extentSize;
                    ++open->entry.extents;
                }
                else
                {
                    Named named;
                    named.name = std::move(name);
                    named.entry.lsn = extentLsn;
                    named.entry.size = extentSize;
                    named.entry.directory = (flags & kFlagDirectory) != 0u;
                    entries.push_back(std::move(named));
                    open = &entries.back();
                }
                if ((flags & kFlagMultiExtent) == 0u)
                    open = nullptr;
            }
        }
        return &m_directories.emplace(lsn, std::move(entries)).first->second;
    }

    std::optional<Iso9660Entry> Iso9660Reader::find(std::string_view path)
    {
        if (!m_valid)
            return std::nullopt;
        Iso9660Entry current;
        current.lsn = m_rootLsn;
        current.size = m_rootSize;
        current.directory = true;

        size_t begin = 0u;
        while (begin <= path.size())
        {
            size_t end = path.find_first_of("/\\", begin);
            if (end == std::string_view::npos)
                end = path.size();
            const std::string_view component = path.substr(begin, end - begin);
            begin = end + 1u;
            if (component.empty() || component == ".")
                continue;
            if (component == ".." || !current.directory)
                return std::nullopt;

            const std::vector<Named> *entries = directory(current.lsn, current.size);
            if (entries == nullptr)
                return std::nullopt;
            const std::string wanted = iso9660NormalizeName(component);
            const auto match = std::find_if(entries->begin(), entries->end(),
                                            [&](const Named &named)
                                            { return named.name == wanted; });
            if (match == entries->end())
                return std::nullopt;
            current = match->entry;
        }
        return current;
    }

    void Iso9660Reader::listInto(const std::string &prefix, uint32_t lsn, uint64_t size,
                                 std::vector<std::pair<std::string, Iso9660Entry>> &out, int depth)
    {
        if (depth > 32)
            return;
        const std::vector<Named> *entries = directory(lsn, size);
        if (entries == nullptr)
            return;
        // Copy: recursion may rehash m_directories.
        const std::vector<Named> snapshot = *entries;
        for (const Named &named : snapshot)
        {
            const std::string path = prefix.empty() ? named.name : prefix + "/" + named.name;
            out.emplace_back(path, named.entry);
            if (named.entry.directory)
                listInto(path, named.entry.lsn, named.entry.size, out, depth + 1);
        }
    }

    std::vector<std::pair<std::string, Iso9660Entry>> Iso9660Reader::listAll()
    {
        std::vector<std::pair<std::string, Iso9660Entry>> result;
        if (m_valid)
            listInto({}, m_rootLsn, m_rootSize, result, 0);
        return result;
    }
}
