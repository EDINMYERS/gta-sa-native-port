#include "runtime/ps2_mc_root.h"

#include <cstdlib>
#include <iostream>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shlobj.h>
#if defined(_MSC_VER)
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#endif
#endif

#ifndef PS2X_MC0_DOCUMENTS_SUBDIR
#define PS2X_MC0_DOCUMENTS_SUBDIR "GTA San Andreas User Files/PS2"
#endif

namespace ps2_mc_root
{
    std::filesystem::path documentsSubdirectory()
    {
        const std::string value = PS2X_MC0_DOCUMENTS_SUBDIR;
        if (value.empty())
        {
            return {};
        }
        // The configured value is ASCII/UTF-8; build the path from UTF-8 so it survives any code page.
        return std::filesystem::path(std::u8string(value.begin(), value.end())).lexically_normal();
    }

    Resolution choose(const std::optional<std::filesystem::path> &envValue,
                      const std::filesystem::path &documentsDir,
                      const std::filesystem::path &legacyDir)
    {
        if (envValue && !envValue->empty() && envValue->is_absolute())
        {
            return {envValue->lexically_normal(), Source::Environment};
        }

        const std::filesystem::path subdir = documentsSubdirectory();
        if (!documentsDir.empty() && !subdir.empty())
        {
            return {(documentsDir / subdir).lexically_normal(), Source::Documents};
        }

        return {legacyDir, Source::Legacy};
    }

    std::optional<std::filesystem::path> environmentOverride()
    {
#if defined(_WIN32)
        const wchar_t *name = L"PS2X_MC0_DIR";
        const DWORD needed = ::GetEnvironmentVariableW(name, nullptr, 0);
        if (needed == 0u)
        {
            return std::nullopt;
        }
        std::vector<wchar_t> buffer(static_cast<size_t>(needed) + 1u, L'\0');
        const DWORD written = ::GetEnvironmentVariableW(name, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (written == 0u || written >= buffer.size())
        {
            return std::nullopt;
        }
        std::wstring value(buffer.data(), written);
#else
        const char *raw = std::getenv(kEnvVar);
        if (!raw)
        {
            return std::nullopt;
        }
        std::string value(raw);
#endif
        if (value.empty())
        {
            return std::nullopt;
        }
        return std::filesystem::path(value);
    }

    std::filesystem::path knownDocumentsFolder()
    {
#if defined(_WIN32)
        PWSTR raw = nullptr;
        const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &raw);
        std::filesystem::path result;
        if (SUCCEEDED(hr) && raw && raw[0] != L'\0')
        {
            result = std::filesystem::path(raw);
        }
        if (raw)
        {
            ::CoTaskMemFree(raw);
        }
        return result;
#else
        return {};
#endif
    }

    Resolution resolve(const std::filesystem::path &legacyDir)
    {
        const std::optional<std::filesystem::path> env = environmentOverride();
        if (env && !env->is_absolute())
        {
            std::cerr << "[mc] ignoring " << kEnvVar << "='" << displayString(*env)
                      << "': it must be an absolute path" << std::endl;
        }
        return choose(env, knownDocumentsFolder(), legacyDir);
    }

    const char *sourceName(Source source)
    {
        switch (source)
        {
        case Source::Environment:
            return "PS2X_MC0_DIR";
        case Source::Documents:
            return "Documents";
        case Source::Legacy:
        default:
            return "legacy";
        }
    }

    std::string displayString(const std::filesystem::path &path)
    {
        try
        {
            const std::u8string utf8 = path.u8string();
            return std::string(utf8.begin(), utf8.end());
        }
        catch (...)
        {
            return "<unprintable path>";
        }
    }
}
