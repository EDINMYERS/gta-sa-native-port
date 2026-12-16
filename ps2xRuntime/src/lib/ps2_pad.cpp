#include "runtime/ps2_pad.h"
#include "runtime/input_manager.h"
#include "runtime/pc_keymap.h"
#include "ps2_host_backend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <vector>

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
//
// PC key mode (pc_keymap.h; turned on by game glue, e.g. gta_sa_pcinput.inc, kill switch PS2X_GTA_PCKEYS=0):
// the keyboard and mouse use the GTA SA PC 1.0 default bindings, mapped per game context (on foot / vehicle /
// menu) to the PS2 button the PS2 game uses for the same action. The table above is then unused. The gamepad
// is unchanged. Mouse buttons and the wheel still need the F2 lock.

namespace
{
    using namespace ps2x::input;

    constexpr uint8_t kPadAnalogMarker = 0x73;
    constexpr int kGamepad = 0;

    // Typed letters and digits: the main thread fills, game glue pops (popTypedLetter).
    constexpr size_t kTypedMax = 64;
    std::mutex g_typedMutex;
    std::vector<char> g_typed;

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
    std::atomic<bool> g_mouseFlipY{false}; // F3 toggle: invert the mouse's vertical axis everywhere

    // PS2X_PAD_SCRIPT=<file>: scripted pad for unattended play tests. Times count from the first frame the game
    // context is on foot (gameplay start; a game without a context source starts at the first pad read).
    // Each line: <start_s> <duration_s> <token>...   tokens: CROSS SQUARE TRIANGLE CIRCLE L1 R1 L2 R2 L3 R3
    // START SELECT UP DOWN LEFT RIGHT, LX=n LY=n RX=n RY=n (0..255, 128 = centre). '#' starts a comment.
    // Steps may overlap (buttons OR together, the later step's sticks win). Merged on top of the real devices.
    class PadScript
    {
    public:
        PadScript()
        {
            // PS2X_PAD_LIVE=<file>: interactive play. The file is re-read whenever it changes and its clock restarts at
            // 0 at that moment (no on-foot gate), so a driver outside the game can send one move at a time.
            if (const char *live = std::getenv("PS2X_PAD_LIVE"); live && *live)
            {
                m_livePath = live;
                m_enabled = true;
                std::printf("[padscript] live mode on %s\n", live);
                return;
            }
            const char *path = std::getenv("PS2X_PAD_SCRIPT");
            if (!path || !*path)
                return;
            load(path);
            m_enabled = !m_steps.empty();
            std::printf("[padscript] %zu steps from %s (clock starts on foot)\n", m_steps.size(), path);
        }

        void load(const char *path)
        {
            m_steps.clear();
            std::FILE *f = std::fopen(path, "r");
            if (!f)
            {
                std::printf("[padscript] cannot open %s\n", path);
                return;
            }
            char line[512];
            while (std::fgets(line, sizeof(line), f))
            {
                if (char *hash = std::strchr(line, '#'))
                    *hash = '\0';
                Step s;
                char *save = nullptr;
                char *tok = strtok_s(line, " \t\r\n", &save);
                if (!tok)
                    continue;
                s.start = std::atof(tok);
                tok = strtok_s(nullptr, " \t\r\n", &save);
                if (!tok)
                    continue;
                s.end = s.start + std::atof(tok);
                while ((tok = strtok_s(nullptr, " \t\r\n", &save)) != nullptr)
                    parseToken(tok, s);
                m_steps.push_back(s);
            }
            std::fclose(f);
        }

        bool enabled() const { return m_enabled; }

        void apply(VirtualPad &pad, bool gameplay)
        {
            using clock = std::chrono::steady_clock;
            if (!m_livePath.empty())
            {
                const auto now = clock::now();
                if (now - m_lastPoll >= std::chrono::milliseconds(100))
                {
                    m_lastPoll = now;
                    std::error_code ec;
                    const auto stamp = std::filesystem::last_write_time(m_livePath, ec);
                    if (!ec && stamp != m_liveStamp)
                    {
                        m_liveStamp = stamp;
                        load(m_livePath.c_str());
                        m_started = true;
                        m_t0 = now;
                        m_logged = 0;
                        std::printf("[padscript] live: %zu steps loaded\n", m_steps.size());
                    }
                }
                if (!m_started)
                    return;
            }
            if (!m_started)
            {
                if (!gameplay)
                    return;
                m_started = true;
                m_t0 = clock::now();
                std::printf("[padscript] clock started\n");
            }
            const double t = std::chrono::duration<double>(clock::now() - m_t0).count();
            for (size_t i = 0; i < m_steps.size(); ++i)
            {
                const Step &s = m_steps[i];
                if (t < s.start || t >= s.end)
                    continue;
                if (i >= m_logged)
                {
                    m_logged = i + 1;
                    std::printf("[padscript] t=%.1f step %zu\n", t, i);
                }
                pad.pressed |= s.buttons;
                if (s.lx >= 0) pad.lx = static_cast<uint8_t>(s.lx);
                if (s.ly >= 0) pad.ly = static_cast<uint8_t>(s.ly);
                if (s.rx >= 0) pad.rx = static_cast<uint8_t>(s.rx);
                if (s.ry >= 0) pad.ry = static_cast<uint8_t>(s.ry);
            }
        }

    private:
        struct Step
        {
            double start = 0.0, end = 0.0;
            uint16_t buttons = 0;
            int lx = -1, ly = -1, rx = -1, ry = -1;
        };

        static void parseToken(const char *tok, Step &s)
        {
            static const struct { const char *name; uint16_t bit; } kNames[] = {
                {"CROSS", btn::Cross}, {"SQUARE", btn::Square}, {"TRIANGLE", btn::Triangle}, {"CIRCLE", btn::Circle},
                {"L1", btn::L1}, {"R1", btn::R1}, {"L2", btn::L2}, {"R2", btn::R2}, {"L3", btn::L3}, {"R3", btn::R3},
                {"START", btn::Start}, {"SELECT", btn::Select}, {"UP", btn::Up}, {"DOWN", btn::Down},
                {"LEFT", btn::Left}, {"RIGHT", btn::Right}};
            for (const auto &n : kNames)
                if (std::strcmp(tok, n.name) == 0)
                {
                    s.buttons |= n.bit;
                    return;
                }
            int *axis = nullptr;
            if (std::strncmp(tok, "LX=", 3) == 0) axis = &s.lx;
            else if (std::strncmp(tok, "LY=", 3) == 0) axis = &s.ly;
            else if (std::strncmp(tok, "RX=", 3) == 0) axis = &s.rx;
            else if (std::strncmp(tok, "RY=", 3) == 0) axis = &s.ry;
            if (axis)
                *axis = std::clamp(std::atoi(tok + 3), 0, 255);
            else
                std::printf("[padscript] unknown token '%s'\n", tok);
        }

        std::vector<Step> m_steps;
        bool m_enabled = false;
        bool m_started = false;
        size_t m_logged = 0;
        std::chrono::steady_clock::time_point m_t0;
        std::string m_livePath;
        std::filesystem::file_time_type m_liveStamp{};
        std::chrono::steady_clock::time_point m_lastPoll{};
    };

    PadScript &padScript()
    {
        static PadScript s;
        return s;
    }
    std::atomic<bool> g_kbmPulse{false}; // a runtime hotkey (F2) counts as keyboard use
    std::mutex g_trackerMutex;
    ActiveDeviceTracker g_tracker{Device::KeyboardMouse};
    MouseAccumulator g_mouse;

    // PC key mode
    std::atomic<bool> g_pcKeys{false};
    std::atomic<uint8_t> g_gameCtx{static_cast<uint8_t>(GameContext::Unknown)};
    std::atomic<bool> g_zoomWeapon{false};
    std::atomic<int> g_wheelNotches{0}; // main thread adds, game thread consumes
    pckeys::Mapper g_pcMapper;          // game thread (port 0 reads) only

    struct PcKeyBinding
    {
        int key;
        pckeys::Key pc;
    };

    constexpr PcKeyBinding kPcKeys[] = {
        {KEY_W, pckeys::W}, {KEY_A, pckeys::A}, {KEY_S, pckeys::S}, {KEY_D, pckeys::D},
        {KEY_Q, pckeys::Q}, {KEY_E, pckeys::E}, {KEY_F, pckeys::F}, {KEY_V, pckeys::V},
        {KEY_C, pckeys::C}, {KEY_X, pckeys::X}, {KEY_Z, pckeys::Z}, {KEY_Y, pckeys::Y},
        {KEY_N, pckeys::N}, {KEY_G, pckeys::G}, {KEY_H, pckeys::H}, {KEY_R, pckeys::R},
        {KEY_TWO, pckeys::Num2Row}, {KEY_FOUR, pckeys::Num4Row},
        {KEY_UP, pckeys::Up}, {KEY_DOWN, pckeys::Down}, {KEY_LEFT, pckeys::Left}, {KEY_RIGHT, pckeys::Right},
        {KEY_SPACE, pckeys::Space}, {KEY_LEFT_SHIFT, pckeys::LShift}, {KEY_LEFT_CONTROL, pckeys::LCtrl},
        {KEY_RIGHT_CONTROL, pckeys::RCtrl}, {KEY_LEFT_ALT, pckeys::LAlt}, {KEY_TAB, pckeys::Tab},
        {KEY_CAPS_LOCK, pckeys::CapsLock}, {KEY_ENTER, pckeys::Enter}, {KEY_ESCAPE, pckeys::Esc},
        {KEY_BACKSPACE, pckeys::Backspace}, {KEY_INSERT, pckeys::Insert}, {KEY_DELETE, pckeys::Delete},
        {KEY_HOME, pckeys::Home}, {KEY_END, pckeys::End}, {KEY_PAGE_UP, pckeys::PageUp},
        {KEY_PAGE_DOWN, pckeys::PageDown}, {KEY_LEFT_BRACKET, pckeys::LBracket},
        {KEY_RIGHT_BRACKET, pckeys::RBracket}, {KEY_KP_0, pckeys::Kp0}, {KEY_KP_1, pckeys::Kp1},
        {KEY_KP_2, pckeys::Kp2}, {KEY_KP_4, pckeys::Kp4}, {KEY_KP_6, pckeys::Kp6}, {KEY_KP_8, pckeys::Kp8},
        {KEY_KP_DECIMAL, pckeys::KpDecimal}, {KEY_KP_ENTER, pckeys::KpEnter}, {KEY_KP_ADD, pckeys::KpAdd},
    };

    // Tap latch. The game reads the pad once per game frame (20-30 per second in heavy scenes), the host polls input
    // once per host frame (60). A tap that starts and ends between two game reads was lost: the cutscene skip, which
    // checks "just pressed", missed short taps (audit 12-12, A4). onHostFrame records every key seen down; the next
    // game read reports it as down too, then the latch is cleared. Held keys are unchanged; a release can show one
    // game frame late. PS2X_PAD_TAP_LATCH=0 turns it off.
    constexpr size_t kPcKeyCount = sizeof(kPcKeys) / sizeof(kPcKeys[0]);
    constexpr size_t kLatchWords = (kPcKeyCount + 3u + 63u) / 64u; // + 3 mouse buttons
    std::atomic<uint64_t> g_keyLatch[kLatchWords]{};

    bool tapLatchEnabled()
    {
        static const bool on = []() { const char *e = std::getenv("PS2X_PAD_TAP_LATCH"); return !(e && e[0] == '0'); }();
        return on;
    }

    void latchKeysDown(bool mouseLocked) // main thread, once per host frame
    {
        if (!tapLatchEnabled())
            return;
        uint64_t words[kLatchWords]{};
        for (size_t i = 0; i < kPcKeyCount; ++i)
            if (IsKeyDown(kPcKeys[i].key))
                words[i / 64u] |= 1ull << (i % 64u);
        if (mouseLocked)
        {
            const int buttons[3] = {MOUSE_BUTTON_LEFT, MOUSE_BUTTON_RIGHT, MOUSE_BUTTON_MIDDLE};
            for (size_t m = 0; m < 3u; ++m)
                if (IsMouseButtonDown(buttons[m]))
                    words[(kPcKeyCount + m) / 64u] |= 1ull << ((kPcKeyCount + m) % 64u);
        }
        for (size_t w = 0; w < kLatchWords; ++w)
            if (words[w])
                g_keyLatch[w].fetch_or(words[w], std::memory_order_relaxed);
    }

    pckeys::KeyState readPcKeys(bool mouseLocked)
    {
        uint64_t latch[kLatchWords]{};
        if (tapLatchEnabled())
        {
            for (size_t w = 0; w < kLatchWords; ++w)
                latch[w] = g_keyLatch[w].exchange(0u, std::memory_order_relaxed);
            // After a long gap without reads (loading screens), drop the latch instead of delivering stale taps.
            static uint64_t s_lastReadMs = 0;
            const uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                           std::chrono::steady_clock::now().time_since_epoch())
                                                           .count());
            if (now - s_lastReadMs > 250u)
                std::fill(std::begin(latch), std::end(latch), 0u);
            s_lastReadMs = now;
        }
        auto latched = [&latch](size_t i) { return (latch[i / 64u] >> (i % 64u)) & 1u; };

        pckeys::KeyState ks;
        for (size_t i = 0; i < kPcKeyCount; ++i)
        {
            if (IsKeyDown(kPcKeys[i].key) || latched(i))
                ks.set(kPcKeys[i].pc);
        }
        if (mouseLocked)
        {
            ks.set(pckeys::MouseLeft, IsMouseButtonDown(MOUSE_BUTTON_LEFT) || latched(kPcKeyCount));
            ks.set(pckeys::MouseRight, IsMouseButtonDown(MOUSE_BUTTON_RIGHT) || latched(kPcKeyCount + 1u));
            ks.set(pckeys::MouseMiddle, IsMouseButtonDown(MOUSE_BUTTON_MIDDLE) || latched(kPcKeyCount + 2u));
        }
        return ks;
    }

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
    void setPcKeysEnabled(bool on)
    {
        g_pcKeys.store(on, std::memory_order_relaxed);
        std::printf("[input] keyboard/mouse: %s\n", on ? "GTA SA PC default bindings (context-aware)" : "generic PS2 map");
    }

    bool pcKeysEnabled()
    {
        return g_pcKeys.load(std::memory_order_relaxed);
    }

    void publishGameContext(GameContext ctx, bool zoomWeapon)
    {
        g_gameCtx.store(static_cast<uint8_t>(ctx), std::memory_order_relaxed);
        g_zoomWeapon.store(zoomWeapon, std::memory_order_relaxed);
    }

    std::atomic<uint32_t> g_autopilot{0}; // bit 31 active, bits 16..23 lx, 0..15 buttons (ly in g_autopilotLy)
    std::atomic<uint16_t> g_autopilotLy{128};
    void setAutopilotPad(bool active, uint16_t buttons, uint8_t lx, uint8_t ly)
    {
        g_autopilotLy.store(ly, std::memory_order_relaxed);
        g_autopilot.store(active ? (0x80000000u | (static_cast<uint32_t>(lx) << 16) | buttons) : 0u, std::memory_order_release);
    }

    GameContext gameContext()
    {
        return static_cast<GameContext>(g_gameCtx.load(std::memory_order_relaxed));
    }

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

        // PC key mode: capture the mouse automatically like the PC version (PS2X_MOUSE_AUTOLOCK=0 disables).
        // Captured while the window has focus; released when focus is lost (Alt+Tab); re-captured on focus
        // or on a click inside the window. F2 releases it manually until the next click in the window.
        static const bool s_autoLockEnv = []() {
            const char *v = std::getenv("PS2X_MOUSE_AUTOLOCK");
            return !(v && v[0] == '0');
        }();
        static bool s_userReleased = false;
        static bool s_wasFocused = false;
        const bool focused = IsWindowFocused();
        if (s_autoLockEnv && g_pcKeys.load(std::memory_order_relaxed))
        {
            if (!focused && locked)
            {
                locked = false;
                g_mouseLocked.store(false, std::memory_order_relaxed);
                EnableCursor();
                g_mouse.reset();
            }
            else if (focused && !locked && !IsKeyPressed(KEY_F2) &&
                     ((!s_userReleased && !s_wasFocused) || IsMouseButtonPressed(MOUSE_BUTTON_LEFT)))
            {
                locked = true;
                s_userReleased = false;
                g_mouseLocked.store(true, std::memory_order_relaxed);
                g_kbmPulse.store(true, std::memory_order_relaxed);
                DisableCursor();
                s_hiddenForPad = false;
                s_skipFrames = 2;
                g_mouse.reset();
                std::printf("[input] mouse captured (F2 releases, click to re-capture)\n");
            }
        }
        s_wasFocused = focused;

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
            s_userReleased = !locked;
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

        if (IsKeyPressed(KEY_F3))
        {
            const bool flip = !g_mouseFlipY.load(std::memory_order_relaxed);
            g_mouseFlipY.store(flip, std::memory_order_relaxed);
            std::printf("[input] F3: mouse vertical %s\n", flip ? "inverted" : "normal");
        }

        const Vector2 delta = GetMouseDelta();
        if (s_skipFrames > 0)
            --s_skipFrames;
        else
            g_mouse.add(delta.x, delta.y, GetFrameTime());

        // PC key mode: mouse-wheel notches (only while locked, so scrolling the debug panel is safe).
        static float s_wheelAcc = 0.0f;
        const float wheel = GetMouseWheelMove();
        if (locked && g_pcKeys.load(std::memory_order_relaxed))
        {
            s_wheelAcc += wheel;
            const int notches = static_cast<int>(s_wheelAcc);
            if (notches != 0)
            {
                s_wheelAcc -= static_cast<float>(notches);
                g_wheelNotches.fetch_add(notches, std::memory_order_relaxed);
                g_kbmPulse.store(true, std::memory_order_relaxed);
            }
        }
        else
        {
            s_wheelAcc = 0.0f;
        }

        if (g_pcKeys.load(std::memory_order_relaxed))
            latchKeysDown(locked); // keys down this host frame reach the next game read (tap latch)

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

        // Typed letters for game glue (typed cheats, 12-16): raylib's key queue, in press order. It was refilled by
        // EndDrawing()'s PollInputEvents; nothing else reads it (rlImGui reads the separate char queue).
        {
            std::lock_guard<std::mutex> lock(g_typedMutex);
            for (int key = GetKeyPressed(); key != 0; key = GetKeyPressed())
            {
                char c = 0;
                if (key >= KEY_A && key <= KEY_Z)
                    c = static_cast<char>('A' + (key - KEY_A));
                else if (key >= KEY_ZERO && key <= KEY_NINE) // number row (one PC cheat word has digits: 18HOLES)
                    c = static_cast<char>('0' + (key - KEY_ZERO));
                if (c != 0)
                {
                    if (g_typed.size() >= kTypedMax)
                        g_typed.erase(g_typed.begin());
                    g_typed.push_back(c);
                }
            }
        }
    }

    char popTypedLetter()
    {
        std::lock_guard<std::mutex> lock(g_typedMutex);
        if (g_typed.empty())
            return 0;
        const char c = g_typed.front();
        g_typed.erase(g_typed.begin());
        return c;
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
    const bool locked = g_mouseLocked.load(std::memory_order_relaxed);
    const bool pcKeys = g_pcKeys.load(std::memory_order_relaxed);
    const GameContext ctx = gameContext();
    VirtualPad kbm = pcKeys ? g_pcMapper.map(readPcKeys(locked), ctx, g_zoomWeapon.load(std::memory_order_relaxed),
                                             g_wheelNotches.exchange(0, std::memory_order_relaxed))
                            : readKeyboard();

    uint8_t mouseRx = kStickCenter, mouseRy = kStickCenter;
    float mouseMoved = 0.0f;
    g_mouse.consume(cfg, mouseRx, mouseRy, mouseMoved);
    if (locked && !(pcKeys && ctx == GameContext::Menu)) // mouse = camera (right stick), on foot and in vehicles
    {
        // F3 (g_mouseFlipY) inverts the mouse's vertical axis, for players who want the other feel.
        if (g_mouseFlipY.load(std::memory_order_relaxed))
            mouseRy = static_cast<uint8_t>(255u - mouseRy);
        kbm.rx = mergeAxis(kbm.rx, mouseRx);
        kbm.ry = mergeAxis(kbm.ry, mouseRy);
    }
    if (locked && !pcKeys) // PC key mode maps the mouse buttons through its tables
    {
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

    VirtualPad merged = merge(pad, kbm);
    if (padScript().enabled())
        padScript().apply(merged, !pcKeys || ctx != GameContext::Menu);
    if (const uint32_t ap = g_autopilot.load(std::memory_order_acquire); ap & 0x80000000u)
    {
        merged.pressed |= static_cast<uint16_t>(ap & 0xFFFFu);
        merged.lx = static_cast<uint8_t>((ap >> 16) & 0xFFu);
        merged.ly = static_cast<uint8_t>(g_autopilotLy.load(std::memory_order_relaxed));
    }
    const uint16_t btns = static_cast<uint16_t>(~merged.pressed); // active-low on the wire
    data[2] = static_cast<uint8_t>(btns & 0xFF);
    data[3] = static_cast<uint8_t>(btns >> 8);
    data[4] = merged.rx;
    data[5] = merged.ry;
    data[6] = merged.lx;
    data[7] = merged.ly;
    return true;
}
