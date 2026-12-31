#ifndef PS2X_INPUT_MANAGER_H
#define PS2X_INPUT_MANAGER_H

// Host-side input manager: merges gamepad and keyboard+mouse into the one virtual PS2 pad the game reads,
// and tracks which device the player is using right now (for cursor show/hide and, later, button glyphs).
//
// Not included by ps2_runtime.h or any header that generated code includes. The core (merge, active-device
// tracking, mouse-to-stick) has no raylib dependency so it can be unit tested; the raylib glue lives in
// ps2_pad.cpp.

#include <atomic>
#include <cstdint>
#include <mutex>

namespace ps2x::input
{
    enum class Device : uint8_t
    {
        Pad = 0,
        KeyboardMouse = 1,
    };

    // PS2 button bits as the game sees them in data[2..3], but active-HIGH (1 = pressed).
    namespace btn
    {
        constexpr uint16_t Select = 0x0001u;
        constexpr uint16_t L3 = 0x0002u;
        constexpr uint16_t R3 = 0x0004u;
        constexpr uint16_t Start = 0x0008u;
        constexpr uint16_t Up = 0x0010u;
        constexpr uint16_t Right = 0x0020u;
        constexpr uint16_t Down = 0x0040u;
        constexpr uint16_t Left = 0x0080u;
        constexpr uint16_t L2 = 0x0100u;
        constexpr uint16_t R2 = 0x0200u;
        constexpr uint16_t L1 = 0x0400u;
        constexpr uint16_t R1 = 0x0800u;
        constexpr uint16_t Triangle = 0x1000u;
        constexpr uint16_t Circle = 0x2000u;
        constexpr uint16_t Cross = 0x4000u;
        constexpr uint16_t Square = 0x8000u;
    }

    constexpr uint8_t kStickCenter = 0x80u;

    // One device's contribution, in the PS2's own units (raw 0..255 stick bytes, 0x80 = centre).
    struct VirtualPad
    {
        uint16_t pressed = 0; // active-high btn:: bits
        uint8_t lx = kStickCenter;
        uint8_t ly = kStickCenter;
        uint8_t rx = kStickCenter;
        uint8_t ry = kStickCenter;
    };

    struct Config
    {
        // Detection only (never applied to what the game reads): a stick counts as "in use" when it is this
        // far from 0x80. 40/128 ~ 31 %, above typical pad drift and above GTA's own walk threshold.
        int stickDetectThreshold = 40;
        // Detection only: the mouse counts as "in use" when it moved this many pixels since the last pad read.
        float mouseDetectPixels = 6.0f;
        // The other device must be significant while the active one has been quiet this long before we switch.
        uint32_t hysteresisMs = 150;
        // Mouse look: stick offset (0..127) per pixel moved per 1/60 s. PS2X_MOUSE_SENS.
        float mouseSensitivity = 3.0f;
        bool mouseInvertY = false; // PS2X_MOUSE_INVERT_Y=1
    };

    // Larger magnitude per axis (ties keep a), buttons OR'd. Values pass through untouched: no deadzone, no curve.
    uint8_t mergeAxis(uint8_t a, uint8_t b);
    VirtualPad merge(const VirtualPad &a, const VirtualPad &b);

    // Pad has significant input: any button, or any stick beyond threshold from centre.
    bool padIsSignificant(const VirtualPad &pad, int stickThreshold);

    // Mouse delta (pixels) over dtSeconds -> stick byte. Normalised to 60 Hz so the feel does not depend on how
    // often the game polls. Zero movement gives 0x80.
    uint8_t mouseToStick(float deltaPixels, float dtSeconds, float sensitivity);

    class ActiveDeviceTracker
    {
    public:
        explicit ActiveDeviceTracker(Device initial = Device::KeyboardMouse, uint32_t hysteresisMs = 150)
            : m_active(initial), m_hysteresisMs(hysteresisMs) {}

        // Feed one sample; returns the (possibly new) active device.
        Device update(uint64_t nowMs, bool padSignificant, bool kbmSignificant);
        Device active() const { return m_active; }
        void setHysteresis(uint32_t ms) { m_hysteresisMs = ms; }

    private:
        Device m_active;
        uint32_t m_hysteresisMs;
        uint64_t m_lastPadMs = 0;
        uint64_t m_lastKbmMs = 0;
        bool m_seenPad = false;
        bool m_seenKbm = false;
    };

    // Which host controller slot is the player's pad. Windows gives a controller any of the slots, and virtual ones
    // (Steam, ViGEm/DS4Windows) often hold the first, so reading only slot 0 could miss the real one. The slot whose
    // input just started takes over, but only while the current controller is idle, and only a slot that has been seen idle since it was
    // connected counts at all: a device with a stuck axis or button is ignored until it goes quiet.
    class PadSelector
    {
    public:
        static constexpr int kSlots = 4;
        // Feed every slot once per pad read; returns the slot to use (the last one if none is connected).
        int update(const bool (&connected)[kSlots], const bool (&significant)[kSlots]);
        int current() const { return m_current; }
        // False when the chosen slot is not connected or has not been idle yet (read it as a neutral pad).
        bool usable() const { return m_usable; }
        // Connected at the last update and seen idle since.
        bool ready(int slot) const { return m_seenIdle[slot]; }
        // Ready, and somebody has played on it since it was connected.
        bool used(int slot) const { return m_used[slot]; }

    private:
        int m_current = 0;
        bool m_wasSignificant[kSlots] = {};
        bool m_seenIdle[kSlots] = {};
        bool m_used[kSlots] = {};
        bool m_usable = false;
    };

    // Button presses between two reads by the game. The host sees the controller once per host frame, the game reads it once
    // per game frame (20-30 per second in heavy scenes): a press that began and ended in between was lost. It now lasts for
    // one read. A press the last read has reported ends at once when it is let go.
    class TapLatch
    {
    public:
        void seen(uint16_t down) // every host frame
        {
            if (down != 0u)
                m_seen.fetch_or(down, std::memory_order_relaxed);
        }
        // Every read by the game: the buttons to report. fresh = false: long after the last read (a loading screen), what
        // was pressed meanwhile is forgotten.
        uint16_t read(uint16_t down, bool fresh)
        {
            const uint16_t taps = static_cast<uint16_t>(m_seen.exchange(0u, std::memory_order_relaxed) & ~m_reported);
            m_reported = static_cast<uint16_t>(fresh ? down | taps : down);
            return m_reported;
        }

    private:
        std::atomic<uint16_t> m_seen{0};
        uint16_t m_reported = 0; // game thread only
    };

    // One key as the game sees it. `down`: held right now, asked at this moment. `tapped`: the window thread saw it down since
    // the last read; it runs up to a frame behind, so right after a release it can still report the old press. Without the
    // pause that came back as a second press: a weapon too far, the menu opened and closed.
    class KeyTap
    {
    public:
        static constexpr uint64_t kPauseMs = 60u; // no finger presses the same key again that fast

        bool read(bool down, bool tapped, uint64_t nowMs)
        {
            const bool tap = tapped && !m_reported && (!m_released || nowMs - m_releasedMs >= kPauseMs);
            const bool report = down || tap;
            if (m_reported && !report)
            {
                m_released = true;
                m_releasedMs = nowMs;
            }
            return m_reported = report;
        }

    private:
        bool m_reported = false, m_released = false;
        uint64_t m_releasedMs = 0u;
    };

    // Two players (F4): which controller belongs to whom, -1 = none. With one controller it is player 2's, and player 1 has
    // the keyboard and mouse; with more, the first is player 1's (next to the keyboard and mouse) and the second player 2's.
    struct PlayerSlots
    {
        int first = -1, second = -1;
    };
    PlayerSlots splitControllers(const bool (&ready)[PadSelector::kSlots]);

    // Keeps who has which controller while two-player mode is on. One that is plugged in or drops out changes nothing for
    // the other player, and one that comes back to its slot is its player's again. Switching the mode off forgets it all.
    // Only a used controller gets a player: a virtual one (see PadSelector) lies idle next to the real one and would push
    // it to the other player. If there is just one, it is player 2's at once, but it keeps that place only once used.
    class PlayerSplit
    {
    public:
        // After every PadSelector::update. No controllers for anybody while the mode is off.
        PlayerSlots update(bool on, const PadSelector &pads);

    private:
        PlayerSlots m_held;
    };

    // Accumulates host-frame mouse motion (main thread) until the game's next pad read (game thread).
    class MouseAccumulator
    {
    public:
        void add(float dx, float dy, float dtSeconds);
        // Returns the right-stick bytes for the motion since the last call. If no host frame ran since the last
        // call (the game polled twice in one frame), the previous value is repeated so the camera does not stutter.
        void consume(const Config &cfg, uint8_t &rx, uint8_t &ry, float &movedPixels);
        void reset();

    private:
        std::mutex m_mutex;
        float m_dx = 0.0f, m_dy = 0.0f, m_dt = 0.0f;
        uint8_t m_lastRx = kStickCenter, m_lastRy = kStickCenter;
    };

    // Mouse motion for a game that turns its camera by the motion itself, with no stick in between (a stick is a
    // speed with a maximum, and games curve and smooth it). The main thread adds, the game's camera takes.
    class MouseLook
    {
    public:
        static constexpr uint64_t kIdleMs = 250;
        void add(float dx, float dy);
        // Motion since the last call. False with 0, 0 when there was none, and on the first call after kIdleMs
        // without one (menu, cutscene, loading): that motion was not meant for the camera and is dropped.
        bool take(uint64_t nowMs, float &dx, float &dy);
        // The camera took motion within the last kIdleMs: the mouse must not drive the right stick as well.
        bool active(uint64_t nowMs) const;
        void reset();

    private:
        mutable std::mutex m_mutex;
        float m_dx = 0.0f, m_dy = 0.0f;
        uint64_t m_lastTakeMs = 0;
        bool m_taken = false;
    };

    // ---- Runtime glue (implemented in ps2_pad.cpp / input_manager.cpp) ----------------------------------

    const Config &config();               // read once from the environment
    Device activeDevice();                // thread-safe
    bool twoPlayers();                    // F4 toggles: a controller plays on the game's second port. Thread-safe
    bool secondPlayerPresent();           // player 2 has a controller now (or its test script). Thread-safe
    bool mouseLocked();                   // F2 toggles: cursor captured, mouse drives the right stick + buttons
    // Mouse motion since the last call for a camera hook, scaled so that 1.0 = one pixel at the default sensitivity
    // (3.0), vertical inversion applied, dy > 0 = the mouse moved down. False if there was none. Thread-safe.
    bool takeMouseLook(float &dx, float &dy);
    void onHostFrame();                   // call on the main (window) thread once per frame, after EndDrawing()

    // Typed letters A-Z and number-row digits 0-9 in press order (0 = none), for game glue such as typed cheats.
    // Thread-safe.
    char popTypedLetter();

    // The key went down since the last host picture, also when it is up again already: a picture that takes long swallows both, and raylib's
    // IsKeyPressed() then says no. The same picture as IsKeyPressed(). Main (window) thread only.
    bool keyWentDown(int key);

    // Vibration. DualShock 2: small motor on/off, large motor 0..255. Thread-safe; sends only on change.
    // Windows: XInput (left = large/low-frequency motor, right = small/high-frequency). Elsewhere: no-op.
    void setVibration(int port, uint8_t smallMotor, uint8_t largeMotor);
    void stopVibration();
}

#endif
