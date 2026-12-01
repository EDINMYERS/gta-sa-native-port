#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ps2x::iop
{
    // One file or directory found in an ISO9660 directory tree.
    struct Iso9660Entry
    {
        uint32_t lsn = 0u;      // first extent
        uint64_t size = 0u;     // sum of all extents
        uint32_t extents = 1u;  // > 1 for multi-extent files (record flag 0x80)
        bool contiguous = true; // every extent starts where the previous one ended
        bool directory = false;
    };

    // Reads one 2048-byte user-data sector.
    using Iso9660SectorReader = std::function<bool(uint32_t lsn, uint8_t *destination)>;

    // Minimal read-only ISO9660 directory walker used by both the IOP cdvdman HLE and the EE libcdvd stubs,
    // so that sceCdSearchFile/sceCdLayerSearchFile return the LSNs the disc image really uses.
    class Iso9660Reader
    {
    public:
        explicit Iso9660Reader(Iso9660SectorReader reader);

        // Reads the primary volume descriptor at LSN 16. Returns false for anything that is not ISO9660.
        bool open();
        [[nodiscard]] bool valid() const noexcept { return m_valid; }
        [[nodiscard]] uint32_t volumeSectors() const noexcept { return m_volumeSectors; }

        // path: disc-relative, '\\' or '/' separated, optional ";1" version suffix, case-insensitive.
        [[nodiscard]] std::optional<Iso9660Entry> find(std::string_view path);

        // Every entry below the root as "DIR/SUB/NAME" (normalized, no version), for tools and tests.
        [[nodiscard]] std::vector<std::pair<std::string, Iso9660Entry>> listAll();

    private:
        struct Named
        {
            std::string name;
            Iso9660Entry entry;
        };
        const std::vector<Named> *directory(uint32_t lsn, uint64_t size);
        void listInto(const std::string &prefix, uint32_t lsn, uint64_t size,
                      std::vector<std::pair<std::string, Iso9660Entry>> &out, int depth);

        Iso9660SectorReader m_reader;
        bool m_valid = false;
        uint32_t m_volumeSectors = 0u;
        uint32_t m_rootLsn = 0u;
        uint64_t m_rootSize = 0u;
        std::unordered_map<uint32_t, std::vector<Named>> m_directories;
    };

    // Upper-case, without a ";N" version and without the trailing '.' of an extension-less ISO name.
    [[nodiscard]] std::string iso9660NormalizeName(std::string_view name);
}
