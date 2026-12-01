#include "runtime/ps2_pad.h"
#include "runtime/input_manager.h"
#include "ps2_host_backend.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>

// Live PS2 pad mapping (Pad.cpp's own keyboard/gamepad mapping is only a fallback that is never reached).
//
// Gamepad (raylib pad 0) and keyboard+mouse are BOTH always read and merged into one virtual DualShock 2:
// buttons OR'd, each stick axis takes whichever device is deflected further. Pad stick bytes are passed
// through raw (128 + axis*127): no host deadzone or curve, so the game's own stick handling is untouched.
//
// Every key drives exactly one PS2 input (fix for OI-23: movement keys no longer also press the D-pad):
//   Left stick  : W A S D                 Right stick : Arrow keys (and the mouse while locked)
//   D-pad       : I K J L (up/down/left/right) or Numpad 8 2 4 6
//   Cross       : X or Space              Circle      : C (Esc is not a game button)
//   Square      : Z or Numpad 0           Triangle    : V or Numpad 1
//   L1 / R1     : Q / E                   L2 / R2     : Left Shift / Right Shift
//   L3 / R3     : F / R                   Start       : Enter        Select : Tab
//   F2          : lock/unlock the mouse (runtime hotkey, not a game button). While locked the cursor is
//                 captured, mouse motion drives the right stick, left button = Circle, right button = R1.
// Port 1 reads as a connected pad with nothing pressed (it used to mirror port 0).

namespace
{
    using namespace ps2x::input;

    constexpr uint8_t kPadAnalogMarker = 0x73;
    constexpr int kGamepad = 0;

    struct KeyBinding
    {
        int key;
        uint16_t button;
    };

    constexpr KeyBinding kKeyButtons[] = {
        {KEY_I, btn::Up},
        {KEY_KP_8, btn::Up},
        {KEY_K, btn::Down},
        {KEY_KP_2, btn::Down},
        {KEY_J, btn::Left},
        {KEY_KP_4, btn::Left},
        {KEY_L, btn::Right},
        {KEY_KP_6, btn::Right},
        {KEY_X, btn::Cross},
        {KEY_SPACE, btn::Cross},
        {KEY_C, btn::Circle},
        {KEY_Z, btn::Square},
        {KEY_KP_0, btn::Square},
        {KEY_V, btn::Triangle},
        {KEY_KP_1, btn::Triangle},
        {KEY_Q, btn::L1},
        {KEY_E, btn::R1},
        {KEY_LEFT_SHIFT, btn::L2},
        {KEY_RIGHT_SHIFT, btn::R2},
        {KEY_F, btn::L3},
        {KEY_R, btn::R3},
        {KEY_ENTER, btn::Start},
        {KEY_TAB, btn::Select},
    };

    struct PadBinding
    {
        int button;
        uint16_t ps2;
    };

    constexpr PadBinding kPadButtons[] = {
        {GAMEPAD_BUTTON_LEFT_FACE_UP, btn::Up},
        {GAMEPAD_BUTTON_LEFT_FACE_DOWN, btn::Down},
        {GAMEPAD_BUTTON_LEFT_FACE_LEFT, btn::Left},
        {GAMEPAD_BUTTON_LEFT_FACE_RIGHT, btn::Right},
        {GAMEPAD_BUTTON_RIGHT_FACE_DOWN, btn::Cross},
        {GAMEPAD_BUTTON_RIGHT_FACE_RIGHT, btn::Circle},
        {GAMEPAD_BUTTON_RIGHT_FACE_LEFT, btn::Square},
        {GAMEPAD_BUTTON_RIGHT_FACE_UP, btn::Triangle},
        {GAMEPAD_BUTTON_LEFT_TRIGGER_1, btn::L1},
        {GAMEPAD_BUTTON_RIGHT_TRIGGER_1, btn::R1},
        {GAMEPAD_BUTTON_LEFT_TRIGGER_2, btn::L2},
        {GAMEPAD_BUTTON_RIGHT_TRIGGER_2, btn::R2},
        {GAMEPAD_BUTTON_MIDDLE_RIGHT, btn::Start},
        {GAMEPAD_BUTTON_MIDDLE_LEFT, btn::Select},
        {GAMEPAD_BUTTON_LEFT_THUMB, btn::L3},
        {GAMEPAD_BUTTON_RIGHT_THUMB, btn::R3},
    };

    std::atomic<uint8_t> g_activeDevice{static_cast<uint8_t>(Device::KeyboardMouse)};
    std::atomic<bool> g_mouseLocked{false};
    std::atomic<bool> g_kbmPulse{false}; // a runtime hotkey (F2) counts as keyboard use
    std::mutex g_trackerMutex;
    ActiveDeviceTracker g_tracker{Device::KeyboardMouse};
    MouseAccumulator g_mouse;

    uint64_t nowMs()
    {
        using namespace std::chrono;
        return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    }

    // Keyboard digital axis -> PS2 stick byte (full deflection, opposite keys cancel to centre).
    uint8_t keyAxis(bool negative, bool positive)
    {
        if (negative == positive)
            return kStickCenter;
        return negative ? 0x00u : 0xFFu;
    }

    uint8_t padAxis(int axis)
    {
        return static_cast<uint8_t>(128 + GetGamepadAxisMovement(kGamepad, axis) * 127);
    }

    VirtualPad readGamepad()
    {
        VirtualPad pad;
        for (const PadBinding &b : kPadButtons)
        {
            if (IsGamepadButtonDown(kGamepad, b.button))
                pad.pressed |= b.ps2;
        }
        pad.lx = padAxis(GAMEPAD_AXIS_LEFT_X);
        pad.ly = padAxis(GAMEPAD_AXIS_LEFT_Y);
        pad.rx = padAxis(GAMEPAD_AXIS_RIGHT_X);
        pad.ry = padAxis(GAMEPAD_AXIS_RIGHT_Y);
        return pad;
    }

    VirtualPad readKeyboard()
    {
        VirtualPad kb;
        for (const KeyBinding &b : kKeyButtons)
        {
            if (IsKeyDown(b.key))
                kb.pressed |= b.button;
        }
        kb.lx = keyAxis(IsKeyDown(KEY_A), IsKeyDown(KEY_D));
        kb.ly = keyAxis(IsKeyDown(KEY_W), IsKeyDown(KEY_S)); // up = 0x00
        kb.rx = keyAxis(IsKeyDown(KEY_LEFT), IsKeyDown(KEY_RIGHT));
        kb.ry = keyAxis(IsKeyDown(KEY_UP), IsKeyDown(KEY_DOWN));
        return kb;
    }

    void writeNeutral(uint8_t *data)
    {
        std::memset(data, 0, 32);
        data[0] = 0x01;
        data[1] = kPadAnalogMarker;
        data[2] = 0xFF;
        data[3] = 0xFF;
        data[4] = data[5] = data[6] = data[7] = kStickCenter;
    }
}

namespace ps2x::input
{
    Device activeDevice()
    {
        return static_cast<Device>(g_activeDevice.load(std::memory_order_relaxed));
    }

    bool mouseLocked()
    {
        return g_mouseLocked.load(std::memory_order_relaxed);
    }

    void onHostFrame()
    {
        // Main thread only: GLFW cursor calls are not thread-safe. Input state was just refreshed by EndDrawing().
        static int s_skipFrames = 0;
        static bool s_hiddenForPad = false;

        bool locked = g_mouseLocked.load(std::memory_order_relaxed);
        if (IsKeyPressed(KEY_F2))
        {
            locked = !locked;
            g_mouseLocked.store(locked, std::memory_order_relaxed);
            g_kbmPulse.store(true, std::memory_order_relaxed);
            if (locked)
                DisableCursor();
            else
                EnableCursor();
            s_hiddenForPad = false;
            s_skipFrames = 2; // DisableCursor recentres the cursor; drop that jump
            g_mouse.reset();
            std::printf("[input] mouse %s\n", locked ? "locked (mouse-look on, F2 to release)" : "released");
        }
        else if (locked && !IsCursorHidden())
        {
            // Something (e.g. the debug UI changing cursor shape) showed the cursor again; recapture it.
            DisableCursor();
            s_skipFrames = 2;
        }

        const Vector2 delta = GetMouseDelta();
        if (s_skipFrames > 0)
            --s_skipFrames;
        else
            g_mouse.add(delta.x, delta.y, GetFrameTime());

        if (!locked)
        {
            const bool wantHidden = (activeDevice() == Device::Pad);
            if (wantHidden != s_hiddenForPad)
            {
                if (wantHidden)
                    HideCursor();
                else
                    ShowCursor();
                s_hiddenForPad = wantHidden;
            }
        }
    }
}

bool PSPadBackend::readState(int port, int /*slot*/, uint8_t *data, size_t size)
{
    if (!data || size < 32)
        return false;

    writeNeutral(data);
    if (port != 0)
        return true;

    const Config &cfg = config();

    const bool padConnected = IsGamepadAvailable(kGamepad);
    const VirtualPad pad = padConnected ? readGamepad() : VirtualPad{};
    VirtualPad kbm = readKeyboard();

    uint8_t mouseRx = kStickCenter, mouseRy = kStickCenter;
    float mouseMoved = 0.0f;
    g_mouse.consume(cfg, mouseRx, mouseRy, mouseMoved);
    if (g_mouseLocked.load(std::memory_order_relaxed))
    {
        kbm.rx = mergeAxis(kbm.rx, mouseRx);
        kbm.ry = mergeAxis(kbm.ry, mouseRy);
        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT))
            kbm.pressed |= btn::Circle;
        if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT))
            kbm.pressed |= btn::R1;
    }

    const bool kbmSignificant = kbm.pressed != 0 || kbm.lx != kStickCenter || kbm.ly != kStickCenter ||
                                kbm.rx != kStickCenter || kbm.ry != kStickCenter ||
                                mouseMoved >= cfg.mouseDetectPixels ||
                                g_kbmPulse.exchange(false, std::memory_order_relaxed);
    const bool padSignificant = padConnected && padIsSignificant(pad, cfg.stickDetectThreshold);
    {
        std::lock_guard<std::mutex> lock(g_trackerMutex);
        g_tracker.setHysteresis(cfg.hysteresisMs);
        const Device active = g_tracker.update(nowMs(), padSignificant, kbmSignificant);
        g_activeDevice.store(static_cast<uint8_t>(active), std::memory_order_relaxed);
    }

    const VirtualPad merged = merge(pad, kbm);
    const uint16_t btns = static_cast<uint16_t>(~merged.pressed); // active-low on the wire
    data[2] = static_cast<uint8_t>(btns & 0xFF);
    data[3] = static_cast<uint8_t>(btns >> 8);
    data[4] = merged.rx;
    data[5] = merged.ry;
    data[6] = merged.lx;
    data[7] = merged.ly;
    return true;
}
