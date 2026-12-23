#ifndef PS2X_PC_KEYMAP_H
#define PS2X_PC_KEYMAP_H

// GTA San Andreas PC 1.0 default keyboard/mouse bindings, translated to the PS2 pad, per game context.
//
// The PC defaults come from CControllerConfigManager::InitDefaultControlConfiguration (0x530640) and
// ...InitDefaultControlConfigMouse (0x52F6F0) of gta_sa.exe 1.0 US (English layout path). The PS2 targets come
// from the PS2 CPad getters (SLUS-20946). Full tables and evidence:
// GTA-SAN-ANDREAS/Analysis/pc-keybinds_2026-12-03.md
//
// Raylib-free: the caller fills a KeyState (ps2_pad.cpp) so the mapping can be unit tested (ps2xTest/input).
// Not included by ps2_runtime.h or any header generated code includes.

#include "runtime/input_manager.h"

#include <cstdint>

namespace ps2x::input
{
    // What the player is doing right now, published by game glue (gta_sa_pcinput.inc) every frame.
    enum class GameContext : uint8_t
    {
        Unknown = 0, // nothing published yet: on-foot table
        OnFoot = 1,
        Vehicle = 2,
        Menu = 3, // frontend / pause menu / no player ped
    };

    namespace pckeys
    {
        // Physical keys and mouse buttons the PC defaults use (plus Esc/Backspace for menus).
        enum Key : uint8_t
        {
            W, A, S, D, Q, E, F, V, C, X, Z, Y, N, G, H, R, Num2Row, Num4Row,
            Up, Down, Left, Right, Space, LShift, LCtrl, RCtrl, LAlt, Tab, CapsLock, Enter, Esc, Backspace,
            Insert, Delete, Home, End, PageUp, PageDown, LBracket, RBracket,
            Kp0, Kp1, Kp2, Kp4, Kp6, Kp8, KpDecimal, KpEnter, KpAdd,
            MouseLeft, MouseRight, MouseMiddle,
            Count
        };

        struct KeyState
        {
            uint64_t bits = 0;
            void set(Key k, bool down = true)
            {
                if (down)
                    bits |= (uint64_t{1} << k);
                else
                    bits &= ~(uint64_t{1} << k);
            }
            bool down(Key k) const { return (bits >> k) & 1u; }
        };
        static_assert(Count <= 64, "KeyState holds 64 keys");

        // Output target of one binding: PS2 button bits (btn::*) and/or a stick direction.
        enum Stick : uint8_t
        {
            NoStick = 0, LUp, LDown, LLeft, LRight, RUp, RDown, RLeft, RRight
        };

        struct Binding
        {
            Key key;
            uint16_t buttons;
            Stick stick;
        };

        struct MapperConfig
        {
            // PED_WALK (Left Alt) caps the left stick at this offset from centre (PS2 walks on a small tilt).
            int walkOffset = 40;
            // Mouse wheel: each notch becomes one button pulse held for holdReads pad reads, then released for
            // gapReads reads, so the game's JustDown fires once per notch.
            int pulseHoldReads = 2;
            int pulseGapReads = 2;
            int maxQueuedPulses = 4;
        };

        // Pure mapping state machine (game thread). Not thread-safe; one instance per pad.
        class Mapper
        {
        public:
            explicit Mapper(MapperConfig cfg = {}) : m_cfg(cfg) {}

            // keys: held keys/buttons. wheelNotches: mouse-wheel notches since the last call (+ = up/away).
            // zoomWeapon: the player holds a sniper rifle or camera (wheel zooms while aiming, as on PC).
            VirtualPad map(const KeyState &keys, GameContext ctx, bool zoomWeapon, int wheelNotches);

            void reset();

        private:
            void queuePulse(uint16_t button);

            MapperConfig m_cfg;
            uint16_t m_queue[8] = {};
            int m_queued = 0;
            int m_phase = 0; // >0: holding the head pulse; <0: gap after it
        };

        // The per-context tables (exposed for tests/docs).
        const Binding *table(GameContext ctx, int &count);
    }

    // ---- Runtime glue (implemented in ps2_pad.cpp) ------------------------------------------------------
    // Off by default (the generic one-key-per-button map stays); game glue turns it on. Thread-safe.
    void setPcKeysEnabled(bool on);
    bool pcKeysEnabled();
    // Game thread, once per frame before the game reads the pad.
    void publishGameContext(GameContext ctx, bool zoomWeapon);
    GameContext gameContext();
    // Game glue test driver (autopilot): while active, its sticks replace the left stick and its buttons are ORed in.
    void setAutopilotPad(bool active, uint16_t buttons, uint8_t lx, uint8_t ly);
    // True when Enter, Num Enter or Space went down in the last pad read (PC key mode), whatever they are mapped to in
    // the current context: the cutscene skip keys. Same lifetime as the game's own "just pressed": one game frame.
#define PS2X_PC_KEYMAP_HAS_SKIP_KEY 1
    bool skipKeyJustPressed();
}

#endif
