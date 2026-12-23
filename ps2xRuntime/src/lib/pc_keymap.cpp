#include "runtime/pc_keymap.h"

// GTA SA PC 1.0 default bindings -> PS2 pad. See pc_keymap.h and Analysis/pc-keybinds_2026-12-03.md.
// PC action names (e_ControllerAction) are given per line; "[x]" = the PC key is the OPTIONAL_EXTRA binding.

namespace ps2x::input::pckeys
{
    namespace
    {
        constexpr uint16_t kNone = 0;

        // On foot. PS2 targets verified from the PS2 CPad getters (see the analysis note).
        constexpr Binding kOnFoot[] = {
            {Up, kNone, LUp}, {W, kNone, LUp},             // GO_FORWARD: Up, [W]
            {Down, kNone, LDown}, {S, kNone, LDown},       // GO_BACK: Down, [S]
            {Left, kNone, LLeft}, {A, kNone, LLeft},       // GO_LEFT: Left, [A]
            {Right, kNone, LRight}, {D, kNone, LRight},    // GO_RIGHT: Right, [D]
            {Kp0, btn::Circle, NoStick}, {LCtrl, btn::Circle, NoStick}, {MouseLeft, btn::Circle, NoStick}, // PED_FIREWEAPON
            {E, btn::R2, NoStick}, {KpEnter, btn::R2, NoStick},       // PED_CYCLE_WEAPON_RIGHT: E, [Num Enter], wheel down
            {Q, btn::L2, NoStick}, {KpDecimal, btn::L2, NoStick},     // PED_CYCLE_WEAPON_LEFT: Q, [Num .], wheel up
            {PageUp, btn::Square, NoStick}, {X, btn::Square, NoStick},  // PED_SNIPER_ZOOM_IN: PgUp, [X], wheel up
            {PageDown, btn::Cross, NoStick}, {Z, btn::Cross, NoStick},  // PED_SNIPER_ZOOM_OUT: PgDn, [Z], wheel down
            {Enter, btn::Triangle, NoStick}, {F, btn::Triangle, NoStick}, // VEHICLE_ENTER_EXIT: Enter, [F]
            {V, btn::Select, NoStick}, {Home, btn::Select, NoStick},  // CAMERA_CHANGE_VIEW_ALL_SITUATIONS: V, [Home]
            {Space, btn::Square, NoStick}, {RCtrl, btn::Square, NoStick}, // PED_JUMPING: Space, [RCtrl] (PC default: LShift; swapped with sprint for the owner, 12-23)
            {LShift, btn::Cross, NoStick},                             // PED_SPRINT: LShift (PC default: Space)
            {Kp1, btn::R3, NoStick}, {MouseMiddle, btn::R3, NoStick}, // PED_LOOKBEHIND: Num 1, MMB
            {C, btn::L3, NoStick},                                    // PED_DUCK: C
            {Tab, btn::L1, NoStick},                                  // PED_ANSWER_PHONE (action): Tab
            {Delete, btn::R1, NoStick}, {CapsLock, btn::R1, NoStick}, {MouseRight, btn::R1, NoStick}, // PED_LOCK_TARGET
            {Y, btn::Right, NoStick},                                 // CONVERSATION_YES: Y
            {N, btn::Left, NoStick},                                  // CONVERSATION_NO: N
            {G, btn::Up, NoStick},                                    // GROUP_CONTROL_FWD: G
            {H, btn::Down, NoStick},                                  // GROUP_CONTROL_BWD: H
            {LBracket, btn::L2, NoStick},                             // PED_CYCLE_TARGET_LEFT: [
            {RBracket, btn::R2, NoStick},                             // PED_CYCLE_TARGET_RIGHT: ]
            {Kp4, kNone, RLeft}, {Kp6, kNone, RRight},                // PED_1RST_PERSON_LOOK_LEFT/RIGHT: Num 4/6
            {Kp2, kNone, RUp}, {Kp8, kNone, RDown},                   // PED_1RST_PERSON_LOOK_UP/DOWN: Num 2/8
            {Esc, btn::Start, NoStick},                               // menu (not a remappable PC action)
            // Not mapped (no PS2 control): PED_FIREWEAPON_ALT '\', PED_CENTER_CAMERA_BEHIND_PLAYER '#'.
            // PED_WALK (Left Alt) is a stick modifier, handled in map().
        };

        constexpr Binding kVehicle[] = {
            {A, kNone, LLeft}, {Left, kNone, LLeft},       // VEHICLE_STEERLEFT: A, [Left]
            {D, kNone, LRight}, {Right, kNone, LRight},    // VEHICLE_STEERRIGHT: D, [Right]
            {Up, kNone, LUp},                              // VEHICLE_STEERUP: Up
            {Down, kNone, LDown},                          // VEHICLE_STEERDOWN: Down
            {W, btn::Cross, NoStick},                      // VEHICLE_ACCELERATE: W
            {S, btn::Square, NoStick},                     // VEHICLE_BRAKE: S
            {Space, btn::R1, NoStick}, {RCtrl, btn::R1, NoStick},     // VEHICLE_HANDBRAKE: Space, [RCtrl]
            {RCtrl, btn::Circle, NoStick}, {LAlt, btn::Circle, NoStick}, {MouseLeft, btn::Circle, NoStick}, // VEHICLE_FIREWEAPON
            {LCtrl, btn::L1, NoStick}, {Kp0, btn::L1, NoStick},       // VEHICLE_FIREWEAPON_ALT: LCtrl, [Num 0]
            {CapsLock, btn::L3, NoStick}, {H, btn::L3, NoStick},      // VEHICLE_HORN: CapsLock, [H]
            {Q, btn::L2, NoStick},                                    // VEHICLE_LOOKLEFT: Q
            {E, btn::R2, NoStick},                                    // VEHICLE_LOOKRIGHT: E
            {MouseMiddle, static_cast<uint16_t>(btn::L2 | btn::R2), NoStick}, // VEHICLE_LOOKBEHIND: MMB
            {Insert, btn::Up, NoStick}, {Num4Row, btn::Up, NoStick},  // VEHICLE_RADIO_STATION_UP: Ins, [4], wheel up
            {Delete, btn::Down, NoStick}, {R, btn::Down, NoStick},    // VEHICLE_RADIO_STATION_DOWN: Del, [R], wheel down
            {Num2Row, btn::R3, NoStick}, {KpAdd, btn::R3, NoStick},   // TOGGLE_SUBMISSIONS: 2, [Num +]
            {Kp4, kNone, RLeft}, {Kp6, kNone, RRight},                // VEHICLE_TURRETLEFT/RIGHT: Num 4/6
            {Kp2, kNone, RUp}, {End, kNone, RUp},                     // VEHICLE_TURRETUP: Num 2, [End]
            {Kp8, kNone, RDown}, {Delete, kNone, RDown},              // VEHICLE_TURRETDOWN: Num 8, [Del]
            {Enter, btn::Triangle, NoStick}, {F, btn::Triangle, NoStick}, // VEHICLE_ENTER_EXIT: Enter, [F]
            {V, btn::Select, NoStick}, {Home, btn::Select, NoStick},  // CAMERA_CHANGE_VIEW_ALL_SITUATIONS: V, [Home]
            {Y, btn::Right, NoStick},                                 // CONVERSATION_YES: Y
            {N, btn::Left, NoStick},                                  // CONVERSATION_NO: N
            {Esc, btn::Start, NoStick},                               // menu
            // Not mapped: VEHICLE_RADIO_TRACK_SKIP F5 (no PS2 user tracks), VEHICLE_MOUSELOOK RMB (the mouse
            // always drives the camera). GROUP_CONTROL G/H is on-foot only on PS2 (0x1A6660), and D-pad up/down
            // is the radio in a vehicle.
        };

        // Frontend / pause menu: PC menu keys -> PS2 menu buttons.
        constexpr Binding kMenu[] = {
            {Up, btn::Up, NoStick}, {Down, btn::Down, NoStick}, {Left, btn::Left, NoStick}, {Right, btn::Right, NoStick},
            {Enter, btn::Cross, NoStick}, {KpEnter, btn::Cross, NoStick}, // select
            {Space, btn::Cross, NoStick},                                 // select / skip a movie (boot movies read Cross)
            {Backspace, btn::Triangle, NoStick},                         // back
            {Esc, btn::Start, NoStick},                                  // resume / open
        };

        template <size_t N>
        constexpr int countOf(const Binding (&)[N]) { return static_cast<int>(N); }

        uint8_t axis(bool negative, bool positive, int offset)
        {
            if (negative == positive)
                return kStickCenter;
            return static_cast<uint8_t>(negative ? kStickCenter - offset : kStickCenter + offset - 1);
        }
    }

    const Binding *table(GameContext ctx, int &count)
    {
        switch (ctx)
        {
        case GameContext::Vehicle:
            count = countOf(kVehicle);
            return kVehicle;
        case GameContext::Menu:
            count = countOf(kMenu);
            return kMenu;
        default:
            count = countOf(kOnFoot);
            return kOnFoot;
        }
    }

    void Mapper::reset()
    {
        m_queued = 0;
        m_phase = 0;
    }

    void Mapper::queuePulse(uint16_t button)
    {
        const int cap = m_cfg.maxQueuedPulses < 8 ? m_cfg.maxQueuedPulses : 8;
        if (m_queued < cap)
            m_queue[m_queued++] = button;
    }

    VirtualPad Mapper::map(const KeyState &keys, GameContext ctx, bool zoomWeapon, int wheelNotches)
    {
        int count = 0;
        const Binding *t = table(ctx, count);
        bool dir[9] = {};
        VirtualPad out;
        for (int i = 0; i < count; ++i)
        {
            if (!keys.down(t[i].key))
                continue;
            out.pressed |= t[i].buttons;
            dir[t[i].stick] = true;
        }

        const bool onFoot = ctx == GameContext::OnFoot || ctx == GameContext::Unknown;
        const int leftOffset = (onFoot && keys.down(LAlt)) ? m_cfg.walkOffset : 128; // PED_WALK: Left Alt
        out.lx = axis(dir[LLeft], dir[LRight], leftOffset);
        out.ly = axis(dir[LUp], dir[LDown], leftOffset);
        out.rx = axis(dir[RLeft], dir[RRight], 128);
        out.ry = axis(dir[RUp], dir[RDown], 128);

        // Mouse wheel (InitDefaultControlConfigMouse): up = CYCLE_WEAPON_LEFT / SNIPER_ZOOM_IN / RADIO_STATION_UP,
        // down = CYCLE_WEAPON_RIGHT / SNIPER_ZOOM_OUT / RADIO_STATION_DOWN.
        if (wheelNotches != 0)
        {
            uint16_t upBtn, downBtn;
            if (onFoot)
            {
                const bool aiming = (out.pressed & btn::R1) != 0;
                upBtn = (aiming && zoomWeapon) ? btn::Square : btn::L2;
                downBtn = (aiming && zoomWeapon) ? btn::Cross : btn::R2;
            }
            else
            {
                upBtn = btn::Up; // vehicle: radio; menu: list up/down
                downBtn = btn::Down;
            }
            for (int n = wheelNotches; n > 0; --n)
                queuePulse(upBtn);
            for (int n = wheelNotches; n < 0; ++n)
                queuePulse(downBtn);
        }

        if (m_queued > 0)
        {
            if (m_phase == 0)
                m_phase = m_cfg.pulseHoldReads > 0 ? m_cfg.pulseHoldReads : 1;
            if (m_phase > 0)
            {
                out.pressed |= m_queue[0];
                if (--m_phase == 0)
                    m_phase = -(m_cfg.pulseGapReads > 0 ? m_cfg.pulseGapReads : 1);
            }
            else if (++m_phase == 0)
            {
                for (int i = 1; i < m_queued; ++i)
                    m_queue[i - 1] = m_queue[i];
                --m_queued;
            }
        }
        return out;
    }
}
