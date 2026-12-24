#pragma once

#include <atomic>
#include <filesystem>
#include <string>

// The program as a Windows process: one game per save folder, and an end that comes even when the game hangs.
namespace ps2_process
{
    // Two games on one memory-card folder would write over each other's saves. True: this process has the folder until it
    // ends (waits up to waitMs for a copy that is just closing). False: another copy has it. Copies with different folders
    // do not know of each other. PS2X_SINGLE=0, or anything but Windows: always true.
    bool claimSaveFolder(const std::filesystem::path &folder, unsigned int waitMs);

    // Tells the player that the game is open already. Without a window (log only) in scripted runs (PS2X_PAD_SCRIPT_ONLY=1).
    void showAlreadyRunning(const std::string &title, const std::filesystem::path &folder);

    // Closing the window: waits until the game thread has finished, at most PS2X_EXIT_LIMIT seconds (5; 0 = without end).
    bool waitForGame(const std::atomic<bool> &finished);

    // Ends the process at once, whatever its other threads are doing.
    [[noreturn]] void endNow(int code);
}
