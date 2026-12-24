#include "runtime/ps2_process.h"
#include "runtime/ps2_mc_root.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <iostream>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#if defined(_MSC_VER)
#pragma comment(lib, "user32.lib")
#endif
#endif

namespace ps2_process
{
    namespace
    {
        bool isSetTo(const char *name, char value)
        {
            const char *text = std::getenv(name);
            return text && text[0] == value;
        }
    }

    bool claimSaveFolder(const std::filesystem::path &folder, unsigned int waitMs)
    {
#if defined(_WIN32)
        if (isSetTo("PS2X_SINGLE", '0'))
            return true;
        // The folder need not exist yet; the same folder written in another way must give the same name.
        std::error_code ec;
        std::filesystem::path real = std::filesystem::weakly_canonical(folder, ec);
        if (ec)
            real = folder.lexically_normal();
        std::wstring text = real.wstring();
        while (!text.empty() && (text.back() == L'\\' || text.back() == L'/'))
            text.pop_back();
        uint64_t hash = 14695981039346656037ull; // FNV-1a: a mutex name may hold neither backslashes nor a long path
        for (const wchar_t c : text)
        {
            hash ^= static_cast<uint64_t>(std::towlower(c));
            hash *= 1099511628211ull;
        }
        wchar_t name[64];
        std::swprintf(name, 64, L"Local\\ps2x_mc0_%016llx", static_cast<unsigned long long>(hash));
        // Never closed: Windows frees it with the process, however that ends.
        const HANDLE mutex = ::CreateMutexW(nullptr, FALSE, name);
        if (!mutex)
            return true; // no protection is better than no game
        const DWORD result = ::WaitForSingleObject(mutex, waitMs);
        if (result != WAIT_TIMEOUT)
            return true; // also WAIT_ABANDONED: the other copy ended without letting go
        ::CloseHandle(mutex);
        return false;
#else
        (void)folder;
        (void)waitMs;
        return true;
#endif
    }

    void showAlreadyRunning(const std::string &title, const std::filesystem::path &folder)
    {
        std::cerr << "[main] another copy of the game is running with this save folder: "
                  << ps2_mc_root::displayString(folder) << std::endl;
#if defined(_WIN32)
        if (isSetTo("PS2X_PAD_SCRIPT_ONLY", '1'))
            return;
        const std::wstring text = L"The game is already running.\n\nTwo copies would write over each other's saves in\n" +
                                  folder.wstring() +
                                  L"\n\nGo back to the open game, or close it and start again. If you see no other window, wait a few "
                                  L"seconds: it is still closing.";
        ::MessageBoxW(nullptr, text.c_str(), std::wstring(title.begin(), title.end()).c_str(),
                      MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
#else
        (void)title;
#endif
    }

    bool waitForGame(const std::atomic<bool> &finished)
    {
        const char *setting = std::getenv("PS2X_EXIT_LIMIT");
        const double seconds = setting ? std::atof(setting) : 5.0;
        const auto start = std::chrono::steady_clock::now();
        while (!finished.load(std::memory_order_acquire))
        {
            if (seconds > 0.0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    }

    void endNow(int code)
    {
#if defined(_WIN32)
        // Not exit(): it runs code that may wait for the thread that hangs.
        ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(code));
#endif
        std::_Exit(code);
    }
}
