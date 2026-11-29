#pragma once

#include <filesystem>
#include <optional>
#include <string>

// Where the emulated memory card in slot 1 (mc0) lives on the host.
//
// Precedence:
//   1. PS2X_MC0_DIR environment variable (must be an absolute path; anything else is ignored)
//   2. Windows only: <Documents>\<PS2X_MC0_DOCUMENTS_SUBDIR> (default "GTA San Andreas User Files\PS2"),
//      with Documents resolved through SHGetKnownFolderPath(FOLDERID_Documents) so OneDrive
//      redirection and non-ASCII user names work
//   3. The legacy location passed in by the caller (normally <ELF folder>\mc0)
//
// Resolution never creates anything; the memory card HLE creates the folder on first use.
namespace ps2_mc_root
{
    enum class Source
    {
        Environment,
        Documents,
        Legacy,
    };

    struct Resolution
    {
        std::filesystem::path path;
        Source source = Source::Legacy;
    };

    inline constexpr const char *kEnvVar = "PS2X_MC0_DIR";

    // Sub folder below Documents (generic separators). Empty disables the Documents default.
    std::filesystem::path documentsSubdirectory();

    // Pure precedence rule, used by resolve() and by the unit tests.
    // envValue: raw PS2X_MC0_DIR (nullopt when unset). documentsDir: empty when unknown.
    Resolution choose(const std::optional<std::filesystem::path> &envValue,
                      const std::filesystem::path &documentsDir,
                      const std::filesystem::path &legacyDir);

    // PS2X_MC0_DIR as a wide/UTF-8 safe path, or nullopt when unset or empty.
    std::optional<std::filesystem::path> environmentOverride();

    // FOLDERID_Documents on Windows; empty elsewhere or on failure.
    std::filesystem::path knownDocumentsFolder();

    Resolution resolve(const std::filesystem::path &legacyDir);

    const char *sourceName(Source source);

    // UTF-8 text for logs (never throws, unlike path::string() on Windows).
    std::string displayString(const std::filesystem::path &path);
}
