#include "runtime/input_manager.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ps2x::input
{
    namespace
    {
        int axisMagnitude(uint8_t v)
        {
            return std::abs(static_cast<int>(v) - static_cast<int>(kStickCenter));
        }
    }

    uint8_t mergeAxis(uint8_t a, uint8_t b)
    {
        return axisMagnitude(b) > axisMagnitude(a) ? b : a;
    }

    VirtualPad merge(const VirtualPad &a, const VirtualPad &b)
    {
        VirtualPad out;
        out.pressed = static_cast<uint16_t>(a.pressed | b.pressed);
        out.lx = mergeAxis(a.lx, b.lx);
        out.ly = mergeAxis(a.ly, b.ly);
        out.rx = mergeAxis(a.rx, b.rx);
        out.ry = mergeAxis(a.ry, b.ry);
        return out;
    }

    bool padIsSignificant(const VirtualPad &pad, int stickThreshold)
    {
        if (pad.pressed != 0)
            return true;
        return axisMagnitude(pad.lx) >= stickThreshold || axisMagnitude(pad.ly) >= stickThreshold ||
               axisMagnitude(pad.rx) >= stickThreshold || axisMagnitude(pad.ry) >= stickThreshold;
    }

    uint8_t mouseToStick(float deltaPixels, float dtSeconds, float sensitivity)
    {
        if (deltaPixels == 0.0f || !(dtSeconds > 0.0f))
            return kStickCenter;
        const float dt = std::max(dtSeconds, 1.0f / 1000.0f);
        const float offset = deltaPixels * sensitivity * ((1.0f / 60.0f) / dt);
        const long rounded = std::lround(std::clamp(offset, -128.0f, 127.0f));
        return static_cast<uint8_t>(std::clamp<long>(128 + rounded, 0, 255));
    }

    Device ActiveDeviceTracker::update(uint64_t nowMs, bool padSignificant, bool kbmSignificant)
    {
        if (padSignificant)
        {
            m_lastPadMs = nowMs;
            m_seenPad = true;
        }
        if (kbmSignificant)
        {
            m_lastKbmMs = nowMs;
            m_seenKbm = true;
        }

        const bool activeIsPad = (m_active == Device::Pad);
        const bool otherSignificant = activeIsPad ? kbmSignificant : padSignificant;
        const bool activeSignificant = activeIsPad ? padSignificant : kbmSignificant;
        if (otherSignificant && !activeSignificant)
        {
            const bool activeSeen = activeIsPad ? m_seenPad : m_seenKbm;
            const uint64_t activeLast = activeIsPad ? m_lastPadMs : m_lastKbmMs;
            if (!activeSeen || nowMs - activeLast >= m_hysteresisMs)
                m_active = activeIsPad ? Device::KeyboardMouse : Device::Pad;
        }
        return m_active;
    }

    PlayerSlots splitControllers(const bool (&ready)[PadSelector::kSlots])
    {
        PlayerSlots slots;
        for (int i = 0; i < PadSelector::kSlots; ++i)
        {
            if (!ready[i])
                continue;
            slots.first = slots.second; // the one found before; a third and fourth are not used
            slots.second = i;
            if (slots.first >= 0)
                break;
        }
        return slots;
    }

    PlayerSlots PlayerSplit::update(bool on, const PadSelector &pads)
    {
        if (!on)
            return m_held = PlayerSlots{};

        const auto there = [&pads](int slot) { return slot >= 0 && pads.ready(slot); };
        bool spare[PadSelector::kSlots] = {}; // used, and nobody's
        int readyCount = 0, lastReady = -1;
        for (int i = 0; i < PadSelector::kSlots; ++i)
        {
            if (!pads.ready(i))
                continue;
            ++readyCount;
            lastReady = i;
            spare[i] = pads.used(i) && i != m_held.first && i != m_held.second;
        }
        if (m_held.first < 0 && m_held.second < 0)
            m_held = splitControllers(spare);
        else
        {
            for (int i = 0; i < PadSelector::kSlots; ++i)
            {
                if (!spare[i])
                    continue;
                if (!there(m_held.second))
                    m_held.second = i;
                else if (!there(m_held.first))
                    m_held.first = i;
            }
        }

        PlayerSlots now;
        now.first = there(m_held.first) ? m_held.first : -1;
        now.second = there(m_held.second) ? m_held.second : -1;
        if (readyCount == 1 && now.first < 0 && now.second < 0)
            now.second = lastReady;
        return now;
    }

    int PadSelector::update(const bool (&connected)[kSlots], const bool (&significant)[kSlots])
    {
        int started = -1;
        int firstUsable = -1;
        for (int i = 0; i < kSlots; ++i)
        {
            if (!connected[i])
                m_seenIdle[i] = m_used[i] = false; // plugged in again later: it must go quiet once more
            else if (!significant[i])
                m_seenIdle[i] = true;
            else if (m_seenIdle[i])
                m_used[i] = true;
            const bool now = connected[i] && significant[i];
            const bool start = now && !m_wasSignificant[i] && m_seenIdle[i];
            m_wasSignificant[i] = now;
            if (m_seenIdle[i] && firstUsable < 0)
                firstUsable = i;
            if (start && i != m_current && started < 0)
                started = i;
        }
        const bool currentUsable = connected[m_current] && m_seenIdle[m_current];
        // A held input on the controller in use keeps the pad: a bumped second pad or a drifting stick
        // elsewhere must not drop the accelerator mid-drive.
        const bool currentBusy = currentUsable && significant[m_current];
        if (started >= 0 && !currentBusy)
            m_current = started;
        else if (!currentUsable && firstUsable >= 0)
            m_current = firstUsable;
        m_usable = connected[m_current] && m_seenIdle[m_current];
        return m_current;
    }

    void MouseAccumulator::add(float dx, float dy, float dtSeconds)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_dx += dx;
        m_dy += dy;
        m_dt += std::max(dtSeconds, 0.0f);
    }

    void MouseAccumulator::consume(const Config &cfg, uint8_t &rx, uint8_t &ry, float &movedPixels)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_dt > 0.0f)
        {
            const float dy = cfg.mouseInvertY ? -m_dy : m_dy;
            m_lastRx = mouseToStick(m_dx, m_dt, cfg.mouseSensitivity);
            m_lastRy = mouseToStick(dy, m_dt, cfg.mouseSensitivity);
            movedPixels = std::sqrt(m_dx * m_dx + m_dy * m_dy);
            m_dx = m_dy = m_dt = 0.0f;
        }
        else
        {
            movedPixels = 0.0f;
        }
        rx = m_lastRx;
        ry = m_lastRy;
    }

    void MouseAccumulator::reset()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_dx = m_dy = m_dt = 0.0f;
        m_lastRx = m_lastRy = kStickCenter;
    }

    void MouseLook::add(float dx, float dy)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_dx += dx;
        m_dy += dy;
    }

    bool MouseLook::take(uint64_t nowMs, float &dx, float &dy)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const bool fresh = m_taken && nowMs - m_lastTakeMs < kIdleMs;
        dx = fresh ? m_dx : 0.0f;
        dy = fresh ? m_dy : 0.0f;
        m_dx = m_dy = 0.0f;
        m_lastTakeMs = nowMs;
        m_taken = true;
        return dx != 0.0f || dy != 0.0f;
    }

    bool MouseLook::active(uint64_t nowMs) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_taken && nowMs - m_lastTakeMs < kIdleMs;
    }

    void MouseLook::reset()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_dx = m_dy = 0.0f;
    }

    const Config &config()
    {
        static const Config cfg = []
        {
            Config c;
            if (const char *s = std::getenv("PS2X_MOUSE_SENS"))
            {
                const float v = static_cast<float>(std::atof(s));
                if (v > 0.0f && v < 1000.0f)
                    c.mouseSensitivity = v;
            }
            if (const char *s = std::getenv("PS2X_MOUSE_INVERT_Y"))
                c.mouseInvertY = (s[0] == '1');
            std::printf("[input] mouse sensitivity=%.2f invertY=%d (F2 = lock mouse for mouse-look)\n",
                        c.mouseSensitivity, c.mouseInvertY ? 1 : 0);
            return c;
        }();
        return cfg;
    }

    // ---- Vibration ----------------------------------------------------------------------------------------

    namespace
    {
        std::mutex g_vibMutex;
        int g_vibSmall = -1;
        int g_vibLarge = -1;

        bool rumbleEnabled()
        {
            static const bool enabled = []
            {
                const char *s = std::getenv("PS2X_RUMBLE");
                return !(s && s[0] == '0');
            }();
            return enabled;
        }

#ifdef _WIN32
        struct XInputVibrationLocal
        {
            WORD left;
            WORD right;
        };
        struct XInputGamepadLocal
        {
            WORD buttons;
            BYTE lt, rt;
            SHORT lx, ly, rx, ry;
        };
        struct XInputStateLocal
        {
            DWORD packet;
            XInputGamepadLocal pad;
        };
        using SetStateFn = DWORD(WINAPI *)(DWORD, XInputVibrationLocal *);
        using GetStateFn = DWORD(WINAPI *)(DWORD, XInputStateLocal *);

        struct XInputApi
        {
            SetStateFn setState = nullptr;
            GetStateFn getState = nullptr;
        };

        const XInputApi &xinput()
        {
            static const XInputApi api = []
            {
                XInputApi a;
                const char *dlls[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
                for (const char *name : dlls)
                {
                    if (HMODULE mod = LoadLibraryA(name))
                    {
                        a.setState = reinterpret_cast<SetStateFn>(GetProcAddress(mod, "XInputSetState"));
                        a.getState = reinterpret_cast<GetStateFn>(GetProcAddress(mod, "XInputGetState"));
                        if (a.setState && a.getState)
                            break;
                        a = XInputApi{};
                    }
                }
                return a;
            }();
            return api;
        }

        // Sends to every connected XInput pad: the player may be on any of them (the pad in use can be in any slot,
        // and raylib slot numbers are not XInput user numbers), and an idle pad shaking does no harm.
        // XInput is slow for an empty slot (it looks for a new device) and the game changes the motors up to once per
        // frame on its own thread, so the slots are looked at only every few seconds. Callers hold g_vibMutex.
        void sendXInput(int smallMotor, int largeMotor)
        {
            const XInputApi &api = xinput();
            if (!api.setState)
                return;
            static bool s_connected[4] = {};
            static std::chrono::steady_clock::time_point s_nextLook{};
            const auto now = std::chrono::steady_clock::now();
            const bool look = now >= s_nextLook;
            if (look)
                s_nextLook = now + std::chrono::seconds(3);
            for (DWORD user = 0; user < 4; ++user)
            {
                if (look)
                {
                    XInputStateLocal st{};
                    s_connected[user] = api.getState(user, &st) == 0;
                }
                if (!s_connected[user])
                    continue;
                XInputVibrationLocal vib{};
                vib.left = static_cast<WORD>(largeMotor * 257);        // low-frequency, variable
                vib.right = static_cast<WORD>(smallMotor ? 0xFFFF : 0); // high-frequency, on/off
                if (api.setState(user, &vib) != 0)
                    s_connected[user] = false; // unplugged
            }
        }
#endif
    }

    void setVibration(int port, uint8_t smallMotor, uint8_t largeMotor)
    {
        if (port != 0 || !rumbleEnabled())
            return;
        const int small = smallMotor ? 1 : 0;
        const int large = largeMotor;
        std::lock_guard<std::mutex> lock(g_vibMutex);
        if (small == g_vibSmall && large == g_vibLarge)
            return;
        g_vibSmall = small;
        g_vibLarge = large;
#ifdef _WIN32
        sendXInput(small, large);
#endif
    }

    void stopVibration()
    {
        std::lock_guard<std::mutex> lock(g_vibMutex);
        g_vibSmall = 0;
        g_vibLarge = 0;
#ifdef _WIN32
        sendXInput(0, 0);
#endif
    }
}
