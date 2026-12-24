// Hand-written (not generated). The frame rate as a small number in the top left corner of the picture: the frames the game
// itself makes (steps of CTimer::m_FrameCounter), not how often the window is drawn. Included by gta_sa_pcinput.inc.
// Display > Advanced > "FPS Counter" or F5 turns it off and on; PS2X_GTA_SHOW_FPS=0/1 decides it for one run.
#if __has_include("raylib.h") && __has_include("runtime/host_overlay.h")
#include "raylib.h"
#include "runtime/host_overlay.h"
#define GTA_FPS_COUNTER 1
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace gta_sa_fps
{
#if defined(GTA_FPS_COUNTER)
namespace detail
{
    constexpr uint32_t kFrameCounter = 0x0066C1B8u;
    inline std::atomic<float> s_fps{0.0f}, s_goal{60.0f};
    inline std::atomic<int64_t> s_measuredNs{0};
    inline ps2x::overlay::Fn s_next = nullptr; // the weapon wheel's drawing; set before our callback is

    inline int64_t nowNs()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // Window thread, after the picture.
    inline void overlay(PS2Runtime &rt, float x, float y, float w, float h)
    {
        if (s_next != nullptr)
            s_next(rt, x, y, w, h);
        if (IsKeyPressed(KEY_F5))
            gta_sa_pcmenu::g_showFps.store(gta_sa_pcmenu::g_showFps.load(std::memory_order_relaxed) ? 0 : 1, std::memory_order_relaxed);
        // Nothing while the game makes no frames (movies, loading).
        if (gta_sa_pcmenu::g_showFps.load(std::memory_order_relaxed) == 0 || nowNs() - s_measuredNs.load(std::memory_order_acquire) > 1'500'000'000)
            return;
        const float fps = s_fps.load(std::memory_order_relaxed), goal = s_goal.load(std::memory_order_relaxed);
        const Color colour = fps >= 0.95f * goal ? Color{120, 230, 120, 255} : fps >= 0.75f * goal ? Color{250, 215, 90, 255} : Color{250, 110, 90, 255};
        char text[16];
        std::snprintf(text, sizeof(text), "%.0f", static_cast<double>(fps));
        const int unit = std::max(1, static_cast<int>(h / 450.0f + 0.5f)), size = 10 * unit; // the font's pixels stay square
        const int left = static_cast<int>(x) + 4 * unit, top = static_cast<int>(y) + 3 * unit;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (dx != 0 || dy != 0)
                    DrawText(text, left + dx * unit, top + dy * unit, size, Color{0, 0, 0, 200});
        DrawText(text, left, top, size, colour);
    }
}
#endif

// Once per frame, before gta_sa_tour::tick (its pictures go on top of our callback, which is set only once). goal: the rate
// the game can reach at most, for the colour.
inline void tick(const uint8_t *rdram, float goal)
{
#if defined(GTA_FPS_COUNTER)
    using namespace detail;
    static bool s_hooked = false;
    if (!s_hooked)
    {
        s_hooked = true;
        s_next = ps2x::overlay::callback();
        ps2x::overlay::setCallback(&overlay);
    }
    static uint32_t s_last = 0u, s_frames = 0u;
    static int64_t s_from = 0;
    uint32_t counter = 0u;
    std::memcpy(&counter, rdram + kFrameCounter, sizeof(counter));
    if (counter == s_last)
        return;
    s_last = counter;
    ++s_frames;
    const int64_t now = nowNs(), passed = now - s_from;
    if (passed < 500'000'000)
        return;
    if (passed < 2'000'000'000) // else a load or a movie lies in between
    {
        s_fps.store(static_cast<float>(s_frames * 1e9 / static_cast<double>(passed)), std::memory_order_relaxed);
        s_goal.store(goal, std::memory_order_relaxed);
        s_measuredNs.store(now, std::memory_order_release);
    }
    s_from = now;
    s_frames = 0u;
#else
    (void)rdram;
    (void)goal;
#endif
}
} // namespace gta_sa_fps
