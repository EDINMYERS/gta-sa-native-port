// Hand-written (not generated): native weapon wheel and radio wheel for GTA San Andreas (SLUS-20946 v3.00).
//
// Behaviour is inspired by "Void Weapon Wheel" / "Void Radio Wheel" by VoidTheMage. This is a clean
// reimplementation of the observed behaviour (slot order, angle maths, timings, lockouts). No code, text,
// textures or sounds from the mods are used.
//
// Design:  Documentation\void-wheels-native-design_2026-11-29.md
// Offsets: Documentation\void-wheels-ps2-offsets_2026-11-29.md (+ checks in Analysis\agent-reports\wheels_2026-12-02.md)
//
// PS2X_GTA_WHEELS=1 forces it on, =0 off. Unset: on only when the PC keyboard/mouse mode is on
// (gta_sa_pcinput.inc ran first and called ps2x::input::setPcKeysEnabled(true)). Other environment variables:
//   PS2X_GTA_WHEELS_MODE=classic     classic quick-swap: wheels fully off, L1/L2/R2/D-pad/Select exactly as PS2
//   PS2X_GTA_WHEELS_RADIO=0          weapon wheel only
//   PS2X_GTA_WHEELS_SLOWMO=0.25      time scale while the weapon wheel is open (1 = no slow motion)
//   PS2X_GTA_WHEELS_RADIO_SLOWMO=1   time scale while the radio wheel is open (default 1 = none, see design 4.6)
//   PS2X_GTA_WHEELS_HOLD_MS=150      hold time before a wheel opens; a shorter press is a "tap"
//   PS2X_GTA_WHEELS_TAP=passthrough  tap = the trigger's vanilla meaning (L1 / radio key), "fist" = fist <-> last weapon
//   PS2X_GTA_WHEELS_LOG=1            log state changes and lock reasons to stderr
//
// Triggers (read from the guest pad after the host mapping, so pad and keyboard share them):
//   On foot, weapon wheel: hold L1. PC keys: Tab (PED_ANSWER_PHONE = L1); pad: L1/LB. A tap (< hold delay) is
//     replayed as L1, so the action/phone key still works.
//   Driver, radio wheel: hold D-pad Up or Down (the PS2 radio next/prev buttons). PC keys: Ins/4 (station up) or
//     Del/R (station down) = VEHICLE_RADIO_STATION_UP/DOWN; pad: D-pad Up/Down. A tap is replayed, so a short
//     press still changes the station by one (like GTA V's hold-for-wheel radio key). In vehicles L1 (LCtrl,
//     secondary fire) and Select (V, camera) are left alone.
// Selection: right stick, or raw mouse motion (read on the window thread, works with or without the F2 lock).
// Release commits. Lockouts cancel; a locked trigger behaves exactly as vanilla (no withholding).
//
// Threading:
//   * Every guest RAM access happens in tick(), which runs on the EE (game) thread inside a wrapper of
//     CPad::UpdatePads (0x2479A0). That is the first call of CGame::Process (0x2433D0), so the filtered pad
//     state is what the whole frame sees, and ProcessWeaponSwitch (0x1A3210, later in the same frame) applies
//     the weapon we write to m_nChosenWeapon.
//   * drawOverlay() runs on the window thread. It only reads a snapshot copied under a mutex, and hands mouse
//     motion and window focus back through the same mutex.
//
// The pure logic (namespace logic) has no runtime dependency: define GTA_SA_WHEELS_LOGIC_ONLY before including
// this file to unit-test it on its own.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>

#ifndef GTA_SA_WHEELS_LOGIC_ONLY
#include "runtime/ee_checkpoint_hold.h"
#if __has_include("raylib.h")
#include "raylib.h"
#define GTA_WHEELS_HAVE_RAYLIB 1
#endif
#if __has_include("runtime/input_manager.h") // branch gta-sa-input2 (activeDevice)
#include "runtime/input_manager.h"
#define GTA_WHEELS_HAVE_INPUT_MANAGER 1
#endif
#if __has_include("runtime/pc_keymap.h") // pcKeysEnabled() decides the default
#include "runtime/pc_keymap.h"
#define GTA_WHEELS_HAVE_PC_KEYMAP 1
#endif
// Optional runtime hook (see the wheels report): a header-only callback the presentation loop calls right after
// DrawTexturePro(frameTex, ..., dstRect) with the letterbox rectangle. Expected API:
//   namespace ps2x::overlay { using Fn = void (*)(PS2Runtime &, float x, float y, float w, float h);
//                             void setCallback(Fn); Fn callback(); }
#if __has_include("runtime/host_overlay.h")
#include "runtime/host_overlay.h"
#define GTA_WHEELS_HAVE_OVERLAY_HOOK 1
#endif
#endif

namespace gta_sa_wheels
{
namespace logic
{
    constexpr float kPi = 3.14159265358979323846f;

    // ---- Selection maths ---------------------------------------------------------------------------------

    // (x, y) in screen space (+y is down). Angle is measured clockwise from the top; position 0 is centred on the
    // top, position k is centred on k * 360/n degrees. Returns -1 for a zero vector or n <= 0.
    inline int angleToSlot(float x, float y, int n)
    {
        if (n <= 0 || (x == 0.0f && y == 0.0f))
            return -1;
        float a = std::atan2(x, -y); // 0 at top, +pi/2 at right
        if (a < 0.0f)
            a += 2.0f * kPi;
        const float step = 2.0f * kPi / static_cast<float>(n);
        int s = static_cast<int>(std::floor(a / step + 0.5f));
        s %= n;
        if (s < 0)
            s += n;
        return s;
    }

    // Nearest occupied position by angular distance, searching both directions (clockwise first on a tie).
    // Returns pos itself if occupied, -1 if none is occupied.
    inline int nearestOccupied(int pos, const bool *occupied, int n)
    {
        if (n <= 0 || pos < 0 || pos >= n)
            return -1;
        for (int d = 0; d <= n / 2; ++d)
        {
            const int cw = (pos + d) % n;
            if (occupied[cw])
                return cw;
            const int ccw = ((pos - d) % n + n) % n;
            if (occupied[ccw])
                return ccw;
        }
        return -1;
    }

    // Virtual cursor fed by mouse motion: clamped to the unit circle. Returns the vector length.
    inline float cursorAdd(float &cx, float &cy, float dx, float dy)
    {
        cx += dx;
        cy += dy;
        const float len = std::sqrt(cx * cx + cy * cy);
        if (len > 1.0f)
        {
            cx /= len;
            cy /= len;
            return 1.0f;
        }
        return len;
    }

    // ---- Lockouts ----------------------------------------------------------------------------------------

    enum LockBit : uint32_t
    {
        kLockControls = 1u << 0,    // Pad0+0x6E != 0 (script/cutscene disabled player controls)  W1/R4
        kLockCycle = 1u << 1,       // Pad0+0x7D != 0 (0992 SET_PLAYER_CYCLE_WEAPON_BUTTON off)     W5 (weapon)
        kLockCutscene = 1u << 2,    // CCutsceneMgr::ms_running 0x66C7F8
        kLockWidescreen = 1u << 3,  // TheCamera.m_bWideScreenOn 0x6FF0CD
        kLockPaused = 1u << 4,      // user/code pause 0x66C1BC / 0x66C1C0, or no game tick for a while
        kLockNotPlaying = 1u << 5,  // Players[0].m_nPlayerState != 0                                 W2/R5
        kLockDead = 1u << 6,        // ped state die/dead/arrested
        kLockNoPed = 1u << 7,       // no player ped
        kLockInVehicle = 1u << 8,   // weapon: in a vehicle                                           W3
        kLockOnFoot = 1u << 9,      // radio: not in a vehicle                                        R1
        kLockAttached = 1u << 10,   // ped+0xFC m_pAttachedTo                                        W4
        kLockJetpack = 1u << 11,    // task 0x517                                                    W6
        kLockSwim = 1u << 12,       // task 0x518
        kLockClimb = 1u << 13,      // task 0xFE
        kLockPhone = 1u << 14,      // task 0x640                                                    W7
        kLockGoggles = 1u << 15,    // task 0x644                                                    W8
        kLockCarTask = 1u << 16,    // entering/leaving a vehicle (task 700..712)
        kLockCamAim = 1u << 17,     // active camera mode is an aim/sniper/rocket/photo view         W12/R6
        kLockNotDriver = 1u << 18,  // radio: passenger                                              R2
        kLockRadioType = 1u << 19,  // radio: vehicle has no civilian radio                          R3
        kLockUnfocused = 1u << 20,  // host window lost focus
        kLockDevice = 1u << 21,     // active input device changed while the wheel was open
        kLockTaskWalk = 1u << 22,   // diagnostic only, never set as a lock (task vtable not decodable)
    };

    // Everything the lock evaluation needs, filled by the game tick from guest RAM (or by a test).
    struct LockSnapshot
    {
        uint16_t controlsDisabled = 0;
        uint8_t cycleLock = 0;
        bool cutscene = false;
        bool widescreen = false;
        bool paused = false;
        uint8_t playerState = 0;
        uint32_t pedState = 0;
        bool hasPed = true;
        bool inVehicle = false;
        bool attached = false;
        bool jetpack = false, swim = false, climb = false, phone = false, goggles = false, carTask = false;
        int16_t camMode = 0;
        bool isDriver = false;
        bool civilianRadio = false;
        bool windowFocused = true;
        bool deviceChanged = false;
        bool allowPassengerRadio = false;
    };

    inline bool isAimCamMode(int mode)
    {
        // Community eCamMode names: 7 sniper, 8 rocket, 46 camera, 51 heli cannon, 53 aim weapon, 65 aim attached.
        switch (mode)
        {
        case 5: case 7: case 8: case 46: case 51: case 53: case 65:
            return true;
        default:
            return false;
        }
    }

    inline uint32_t commonLocks(const LockSnapshot &s)
    {
        uint32_t l = 0;
        if (s.controlsDisabled != 0) l |= kLockControls;
        if (s.cutscene) l |= kLockCutscene;
        if (s.widescreen) l |= kLockWidescreen;
        if (s.paused) l |= kLockPaused;
        if (!s.hasPed) l |= kLockNoPed;
        if (s.playerState != 0) l |= kLockNotPlaying;
        if (s.pedState == 0x36u || s.pedState == 0x37u || s.pedState == 0x3Fu) l |= kLockDead;
        if (isAimCamMode(s.camMode)) l |= kLockCamAim;
        if (!s.windowFocused) l |= kLockUnfocused;
        if (s.deviceChanged) l |= kLockDevice;
        return l;
    }

    inline uint32_t evalWeaponLocks(const LockSnapshot &s)
    {
        uint32_t l = commonLocks(s);
        if (s.cycleLock != 0) l |= kLockCycle;
        if (s.inVehicle) l |= kLockInVehicle;
        if (s.attached) l |= kLockAttached;
        if (s.jetpack) l |= kLockJetpack;
        if (s.swim) l |= kLockSwim;
        if (s.climb) l |= kLockClimb;
        if (s.phone) l |= kLockPhone;
        if (s.goggles) l |= kLockGoggles;
        if (s.carTask) l |= kLockCarTask;
        return l;
    }

    inline uint32_t evalRadioLocks(const LockSnapshot &s)
    {
        uint32_t l = commonLocks(s);
        if (!s.inVehicle) l |= kLockOnFoot;
        if (s.inVehicle && !s.isDriver && !s.allowPassengerRadio) l |= kLockNotDriver;
        if (s.inVehicle && !s.civilianRadio) l |= kLockRadioType;
        if (s.carTask) l |= kLockCarTask;
        return l;
    }

    inline const char *lockName(uint32_t bit)
    {
        switch (bit)
        {
        case kLockControls: return "controls-disabled";
        case kLockCycle: return "mission-cycle-lock";
        case kLockCutscene: return "cutscene";
        case kLockWidescreen: return "widescreen";
        case kLockPaused: return "paused";
        case kLockNotPlaying: return "not-playing";
        case kLockDead: return "dead/arrested";
        case kLockNoPed: return "no-ped";
        case kLockInVehicle: return "in-vehicle";
        case kLockOnFoot: return "on-foot";
        case kLockAttached: return "attached";
        case kLockJetpack: return "jetpack";
        case kLockSwim: return "swimming";
        case kLockClimb: return "climbing";
        case kLockPhone: return "phone";
        case kLockGoggles: return "goggles";
        case kLockCarTask: return "enter/exit-car";
        case kLockCamAim: return "aim-camera";
        case kLockNotDriver: return "passenger";
        case kLockRadioType: return "no-civilian-radio";
        case kLockUnfocused: return "window-unfocused";
        case kLockDevice: return "device-changed";
        case kLockTaskWalk: return "task-walk-unknown";
        default: return "?";
        }
    }

    // ---- State machine (design 4.2) ----------------------------------------------------------------------

    enum class State : uint8_t
    {
        Idle,
        HoldPending,
        Opening,
        Open,
        Closing,
    };

    enum class Action : uint8_t
    {
        None,
        Tap,    // released before the hold delay: weapon = TapAction, radio = vanilla trigger
        Open,   // hold delay passed: store the time scale, start the ramp
        Commit, // released while open: apply the selection on this tick
        Cancel, // a lock became true: no change
    };

    struct Machine
    {
        State state = State::Idle;
        uint64_t t0 = 0;       // HoldPending start
        uint64_t tPhase = 0;   // Opening / Closing start
        bool needRelease = false; // after closing, the trigger must be released before the next open
        float closeFrom = 0.0f;   // open amount when Closing started
    };

    struct MachineInput
    {
        uint64_t nowMs = 0;
        bool trigger = false;
        bool locked = false;      // cancels at any time
        bool openBlocked = false; // refuses only a new open (aim held)
        uint32_t holdDelayMs = 150;
        uint32_t openRampMs = 120;
        uint32_t closeRampMs = 80;
    };

    inline Action stepMachine(Machine &m, const MachineInput &in)
    {
        switch (m.state)
        {
        case State::Idle:
            if (m.needRelease)
            {
                if (!in.trigger)
                    m.needRelease = false;
                return Action::None;
            }
            if (in.trigger && !in.locked && !in.openBlocked)
            {
                m.state = State::HoldPending;
                m.t0 = in.nowMs;
            }
            return Action::None;
        case State::HoldPending:
            if (in.locked)
            {
                m.state = State::Idle;
                m.needRelease = in.trigger;
                return Action::Cancel;
            }
            if (!in.trigger)
            {
                m.state = State::Idle;
                return Action::Tap;
            }
            if (in.nowMs - m.t0 >= in.holdDelayMs)
            {
                m.state = State::Opening;
                m.tPhase = in.nowMs;
                return Action::Open;
            }
            return Action::None;
        case State::Opening:
        case State::Open:
        {
            if (m.state == State::Opening && in.nowMs - m.tPhase >= in.openRampMs)
                m.state = State::Open;
            if (in.locked || !in.trigger)
            {
                const uint64_t el = in.nowMs - m.tPhase;
                m.closeFrom = (m.state == State::Open || in.openRampMs == 0)
                                  ? 1.0f
                                  : std::min(1.0f, static_cast<float>(el) / static_cast<float>(in.openRampMs));
                m.state = State::Closing;
                m.tPhase = in.nowMs;
                return in.locked ? Action::Cancel : Action::Commit;
            }
            return Action::None;
        }
        case State::Closing:
            if (in.nowMs - m.tPhase >= in.closeRampMs)
            {
                m.state = State::Idle;
                m.needRelease = in.trigger;
            }
            return Action::None;
        }
        return Action::None;
    }

    // 0 = closed, 1 = fully open; drives both the time-scale ramp and the overlay fade.
    inline float openAmount(const Machine &m, uint64_t nowMs, uint32_t openRampMs, uint32_t closeRampMs)
    {
        switch (m.state)
        {
        case State::Opening:
            return openRampMs == 0 ? 1.0f : std::min(1.0f, static_cast<float>(nowMs - m.tPhase) / static_cast<float>(openRampMs));
        case State::Open:
            return 1.0f;
        case State::Closing:
            if (closeRampMs == 0)
                return 0.0f;
            return m.closeFrom * (1.0f - std::min(1.0f, static_cast<float>(nowMs - m.tPhase) / static_cast<float>(closeRampMs)));
        default:
            return 0.0f;
        }
    }

    // ---- Time scale lease (design 4.6) -------------------------------------------------------------------
    // Never writes 1.0 blindly: the guest's own value is stored on open and written back on every exit. If a
    // script changes the scale while we hold it, we adopt the new value and stop writing (hand control back).

    struct TimeScaleLease
    {
        bool held = false;
        bool handedBack = false;
        float stored = 1.0f;
        float lastWritten = 0.0f;
    };

    inline void leaseBegin(TimeScaleLease &l, float guest)
    {
        l.held = true;
        l.handedBack = false;
        l.stored = guest;
        l.lastWritten = guest;
    }

    // Value for this tick: stored -> min(stored, slowScale) by amount (0..1). Returns true and sets out when the
    // guest value must be written.
    inline bool leaseTick(TimeScaleLease &l, float guest, float slowScale, float amount, float &out)
    {
        if (!l.held || l.handedBack)
            return false;
        if (guest != l.lastWritten)
        {
            l.stored = guest; // a mission/script changed it
            l.handedBack = true;
            return false;
        }
        const float target = std::min(l.stored, slowScale);
        const float v = l.stored + (target - l.stored) * std::max(0.0f, std::min(1.0f, amount));
        l.lastWritten = v;
        out = v;
        return v != guest;
    }

    // Returns true and sets out when the stored value must be written back.
    inline bool leaseEnd(TimeScaleLease &l, float guest, float &out)
    {
        if (!l.held)
            return false;
        l.held = false;
        if (l.handedBack || guest != l.lastWritten)
            return false; // someone else owns the value now
        out = l.stored;
        return guest != l.stored;
    }

    // ---- Wheel layouts -----------------------------------------------------------------------------------

    constexpr int kWheelPositions = 12;
    // Position (0 = top, clockwise) -> weapon slot group. Default order of the original mod's ini:
    // pistol, melee, shotgun, SMG, thrown(+detonator), special2, fist, gifts, heavy, assault, rifle, special.
    constexpr int kWeaponPosSlot[kWheelPositions] = {2, 1, 3, 4, 8, 11, 0, 10, 7, 5, 6, 9};
    constexpr int kThrownPos = 4;
    constexpr int kDetonatorSlot = 12;
    // Position -> PS2 internal station ID (script ID + 1; 12 = radio off). Mod ini order, OFF at position 6.
    constexpr int kRadioPosStation[kWheelPositions] = {1, 2, 3, 4, 5, 6, 12, 7, 8, 9, 10, 11};

    inline int weaponSlotToPos(int slot)
    {
        if (slot == kDetonatorSlot)
            return kThrownPos;
        for (int p = 0; p < kWheelPositions; ++p)
            if (kWeaponPosSlot[p] == slot)
                return p;
        return -1;
    }

    inline int stationToPos(int station)
    {
        if (station < 0 || station > 12)
            station = 12;
        for (int p = 0; p < kWheelPositions; ++p)
            if (kRadioPosStation[p] == station)
                return p;
        return -1;
    }

    // Slots whose weapons have no ammo count (fist/melee, gifts, goggles/parachute).
    inline bool slotNeedsNoAmmo(int slot) { return slot == 0 || slot == 1 || slot == 10 || slot == 11 || slot == 12; }

    inline bool weaponOccupied(int slot, int32_t type, int32_t totalAmmo)
    {
        if (slot == 0)
            return true; // fist is always available
        if (type <= 0)
            return false;
        return slotNeedsNoAmmo(slot) || totalAmmo > 0;
    }

    // Ammo text per design 4.8: "clip - total", total only when clip == total, hidden at >= 10000,
    // flamethrower /10, nothing for melee-type slots.
    inline std::string ammoText(int slot, int32_t type, int32_t clip, int32_t total)
    {
        if (slotNeedsNoAmmo(slot) || type <= 0 || total >= 10000)
            return std::string();
        if (type == 37)
        {
            clip /= 10;
            total /= 10;
        }
        char buf[48];
        if (clip > 0 && clip < total)
            std::snprintf(buf, sizeof(buf), "%d - %d", static_cast<int>(clip), static_cast<int>(total - clip));
        else
            std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(total));
        return buf;
    }

    inline const char *weaponName(int32_t type)
    {
        static const char *const kNames[47] = {
            "Fist", "Brass Knuckles", "Golf Club", "Nightstick", "Knife", "Baseball Bat", "Shovel", "Pool Cue",
            "Katana", "Chainsaw", "Purple Dildo", "Dildo", "Vibrator", "Silver Vibrator", "Flowers", "Cane",
            "Grenade", "Tear Gas", "Molotov Cocktail", "?", "?", "?", "9mm", "Silenced 9mm", "Desert Eagle",
            "Shotgun", "Sawn-off Shotgun", "Combat Shotgun", "Micro SMG", "SMG", "AK-47", "M4", "Tec-9",
            "Country Rifle", "Sniper Rifle", "Rocket Launcher", "Heat-Seeking RPG", "Flamethrower", "Minigun",
            "Satchel Charge", "Detonator", "Spraycan", "Fire Extinguisher", "Camera", "Night Vision Goggles",
            "Thermal Goggles", "Parachute"};
        return (type >= 0 && type < 47) ? kNames[type] : "?";
    }

    inline const char *stationName(int station)
    {
        static const char *const kNames[13] = {"?", "Playback FM", "K-Rose", "K-DST", "Bounce FM", "SF-UR",
                                               "Radio Los Santos", "Radio X", "CSR 103.9", "K-Jah West",
                                               "Master Sounds 98.3", "WCTR", "Radio Off"};
        return (station >= 1 && station <= 12) ? kNames[station] : "?";
    }

    // Decoders for tiny task virtuals (so the host can walk the task tree without guest calls).
    // GetTaskType (vtable+0x18):  jr ra ; addiu/ori v0, zero, TYPE        -> TYPE
    // GetSubTask  (vtable+0x10):  jr ra ; daddu v0, zero, zero            -> null (simple task)
    //                             jr ra ; lw v0, OFF(a0)                   -> *(task + OFF) (complex task)
    // Returns false when the code has another shape.
    inline bool decodeConstReturn(uint32_t w0, uint32_t w1, int32_t &value)
    {
        if (w0 != 0x03E00008u)
            return false;
        if ((w1 & 0xFFFF0000u) == 0x24020000u) // addiu v0, zero, imm (sign-extended)
        {
            value = static_cast<int16_t>(w1 & 0xFFFFu);
            return true;
        }
        if ((w1 & 0xFFFF0000u) == 0x34020000u) // ori v0, zero, imm
        {
            value = static_cast<int32_t>(w1 & 0xFFFFu);
            return true;
        }
        return false;
    }

    enum class SubTaskKind { Null, Field, Unknown };
    inline SubTaskKind decodeSubTask(uint32_t w0, uint32_t w1, int32_t &fieldOffset)
    {
        if (w0 != 0x03E00008u)
            return SubTaskKind::Unknown;
        if (w1 == 0x0000102Du || w1 == 0x00001021u || w1 == 0x00001025u) // daddu/addu/or v0, zero, zero
            return SubTaskKind::Null;
        if ((w1 & 0xFFFF0000u) == 0x8C820000u) // lw v0, off(a0)
        {
            fieldOffset = static_cast<int16_t>(w1 & 0xFFFFu);
            return SubTaskKind::Field;
        }
        return SubTaskKind::Unknown;
    }
} // namespace logic

#ifndef GTA_SA_WHEELS_LOGIC_ONLY

// ======================================================================================================
// Runtime part
// ======================================================================================================

namespace detail
{
    using namespace logic;

    // ---- Guest addresses (SLUS-20946 v3.00) --------------------------------------------------------------
    constexpr uint32_t kUpdatePads = 0x002479A0u;   // CPad::UpdatePads (calls CPad::Update 0x2479E0 for pads 0/1)
    constexpr uint32_t kPad0 = 0x007016C0u;         // CPad::Pads[0]; NewState +0x00, OldState +0x28 (20 shorts)
    constexpr uint32_t kPadDisabled = 0x6Eu;        // u16 DisablePlayerControls
    constexpr uint32_t kPadCycleLock = 0x7Du;       // u8, 1 = weapon cycling disabled (opcode 0992)
    constexpr uint32_t kTimeScale = 0x0066C1A8u;    // CTimer::ms_fTimeScale
    constexpr uint32_t kTimeMs = 0x0066C19Cu;       // gp+0x92C (CTimer ms, used by the paused retune path)
    constexpr uint32_t kUserPause = 0x0066C1BCu;    // gp+0x94C
    constexpr uint32_t kCodePause = 0x0066C1C0u;    // gp+0x950
    constexpr uint32_t kCutsceneRunning = 0x0066C7F8u;
    constexpr uint32_t kWideScreenOn = 0x006FF0CDu;
    constexpr uint32_t kTheCamera = 0x006FF090u;    // ActiveCam u8 @+0x59, Cams[] @+0x174 stride 0x238, Mode s16 @+0xC
    constexpr uint32_t kPlayers = 0x0070A160u;      // CWorld::Players[n], stride 0x1BC; ped @+0, state u8 @+0x108
    constexpr uint32_t kPlayerStride = 0x1BCu;
    constexpr uint32_t kPlayerInFocus = 0x0066C1F4u; // u8 gp+0x984 (FindPlayerPed/FindPlayerVehicle 0x263F40)
    constexpr uint32_t kPedState = 0x568u, kPedInVehFlag = 0x4A5u, kPedVehicle = 0x5CCu, kPedAttached = 0xFCu;
    constexpr uint32_t kPedIntel = 0x4B4u, kPedPlayerData = 0x4B8u, kPedWeapons = 0x5E0u, kPedActiveSlot = 0x758u;
    constexpr uint32_t kPlayerDataChosen = 0x20u;   // u8 m_nChosenWeapon
    constexpr uint32_t kVehDriver = 0x468u;
    constexpr uint32_t kRadioSettingsPtr = 0x0066D124u; // gp+0x18B4 -> player-vehicle audio settings; +0x17 radio type
    constexpr uint32_t kRadioMgr = 0x008824C0u;     // CAERadioTrackManager
    constexpr uint32_t kRadioCurStation = 0x008825A1u; // s8 mgr+0xE1, -1 = off (reported as 12)
    constexpr uint32_t kRadioGuardObj = 0x00880DE0u;   // 0x581BD0 -> 0x55A180(this): state @+8, 0..7 = no retune

    // Pad field indices (shorts) in CControllerState.
    enum Field : int
    {
        fLSX, fLSY, fRSX, fRSY, fL1, fL2, fR1, fR2, fDUp, fDDown, fDLeft, fDRight,
        fStart, fSelect, fSquare, fTriangle, fCross, fCircle, fL3, fR3, kFieldCount
    };
    constexpr uint32_t bit(Field f) { return 1u << static_cast<int>(f); }
    // Per-wheel trigger fields (see the file header for the PC key / pad mapping).
    constexpr uint32_t kWeaponTrigMask = bit(fL1);
    constexpr uint32_t kRadioTrigMask = bit(fDUp) | bit(fDDown);
    constexpr uint32_t kWeaponOpenMask = bit(fRSX) | bit(fRSY) | bit(fL1) | bit(fL2) | bit(fR1) | bit(fR2) |
                                         bit(fCircle) | bit(fSelect) | bit(fDUp) | bit(fDDown) | bit(fDLeft) |
                                         bit(fDRight) | bit(fSquare);
    constexpr uint32_t kRadioOpenMask = bit(fRSX) | bit(fRSY) | bit(fL1) | bit(fSelect) | bit(fL2) | bit(fR2) |
                                        bit(fDUp) | bit(fDDown);
    constexpr uint32_t kStickMask = bit(fLSX) | bit(fLSY) | bit(fRSX) | bit(fRSY);

    // ---- Guest memory helpers (game thread only) --------------------------------------------------------
    inline bool validPtr(uint32_t p) { return p >= 0x00100000u && p < 0x01FFFFF0u; }
    inline uint8_t rd8(const uint8_t *m, uint32_t a) { return m[a & 0x01FFFFFFu]; }
    inline uint16_t rd16(const uint8_t *m, uint32_t a) { uint16_t v; std::memcpy(&v, m + (a & 0x01FFFFFEu), 2); return v; }
    inline uint32_t rd32(const uint8_t *m, uint32_t a) { uint32_t v; std::memcpy(&v, m + (a & 0x01FFFFFCu), 4); return v; }
    inline float rdF(const uint8_t *m, uint32_t a) { float v; std::memcpy(&v, m + (a & 0x01FFFFFCu), 4); return v; }
    inline void wr8(uint8_t *m, uint32_t a, uint8_t v) { m[a & 0x01FFFFFFu] = v; }
    inline void wr16(uint8_t *m, uint32_t a, uint16_t v) { std::memcpy(m + (a & 0x01FFFFFEu), &v, 2); }
    inline void wr32(uint8_t *m, uint32_t a, uint32_t v) { std::memcpy(m + (a & 0x01FFFFFCu), &v, 4); }
    inline void wrF(uint8_t *m, uint32_t a, float v) { std::memcpy(m + (a & 0x01FFFFFCu), &v, 4); }

    // ---- Config -------------------------------------------------------------------------------------------
    struct Config
    {
        bool enabled = false;
        bool classic = false;
        bool radio = true;
        float slowScale = 0.25f;
        float radioSlowScale = 1.0f;
        uint32_t holdMs = 150;
        bool tapFist = false;
        bool log = false;
    };

    inline float envFloat(const char *n, float d)
    {
        const char *v = std::getenv(n);
        if (!v || !*v) return d;
        const float f = static_cast<float>(std::atof(v));
        return (f > 0.0f && f <= 1.0f) ? f : d;
    }

    inline Config readConfig()
    {
        Config c;
        const char *e = std::getenv("PS2X_GTA_WHEELS");
        if (e && *e)
            c.enabled = e[0] != '0';
        else
        {
#if defined(GTA_WHEELS_HAVE_PC_KEYMAP)
            c.enabled = ps2x::input::pcKeysEnabled(); // default on only in PC-keys mode
#else
            c.enabled = false;
#endif
        }
        const char *mode = std::getenv("PS2X_GTA_WHEELS_MODE");
        c.classic = mode && (mode[0] == 'c' || mode[0] == 'C');
        const char *r = std::getenv("PS2X_GTA_WHEELS_RADIO");
        c.radio = !(r && r[0] == '0');
        c.slowScale = envFloat("PS2X_GTA_WHEELS_SLOWMO", 0.25f);
        c.radioSlowScale = envFloat("PS2X_GTA_WHEELS_RADIO_SLOWMO", 1.0f);
        if (const char *h = std::getenv("PS2X_GTA_WHEELS_HOLD_MS"))
        {
            const long v = std::atol(h);
            if (v >= 0 && v <= 2000) c.holdMs = static_cast<uint32_t>(v);
        }
        const char *t = std::getenv("PS2X_GTA_WHEELS_TAP");
        c.tapFist = t && (t[0] == 'f' || t[0] == 'F');
        const char *l = std::getenv("PS2X_GTA_WHEELS_LOG");
        c.log = l && l[0] == '1';
        return c;
    }

    inline uint64_t hostMs()
    {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    // ---- Shared state -----------------------------------------------------------------------------------
    enum class Kind : uint8_t { None, Weapon, Radio };

    struct Entry
    {
        bool occupied = false;
        int8_t slot = -1;      // weapon slot (weapon wheel)
        int16_t id = 0;        // weapon type or station ID
        int32_t clip = 0, total = 0;
    };

    // What the overlay draws (copied under g_mutex).
    struct Snapshot
    {
        uint64_t tickMs = 0;
        uint64_t ticks = 0;
        State state = State::Idle;
        Kind kind = Kind::None;
        float amount = 0.0f;
        int highlighted = -1;
        int current = -1;
        Entry entries[kWheelPositions];
        uint32_t locks = 0;
        float tsStored = 1.0f, tsGuest = 1.0f;
        bool cursorValid = false;
        float cursorX = 0.0f, cursorY = 0.0f;
    };

    // Host -> game (window thread writes, game thread consumes).
    struct HostInput
    {
        float mouseDx = 0.0f, mouseDy = 0.0f;
        bool focused = true;
        uint64_t lastFrameMs = 0;
    };

    std::mutex g_mutex;
    Snapshot g_snap;
    HostInput g_host;

    // Game-thread-only state.
    struct GameState
    {
        Config cfg;
        Machine machine;
        Kind kind = Kind::None;
        TimeScaleLease lease;
        uint32_t trigMask = 0;     // trigger field(s) that started the current press
        uint32_t latch = 0;        // fields kept at zero until released
        int injectFrames = 0;
        uint32_t injectMask = 0;
        int highlighted = -1;
        float cx = 0.0f, cy = 0.0f;
        bool detonatorAlt = false;
        bool prevSquare = false;
        int lastNonFistSlot = -1;
        uint64_t lastTickMs = 0;
        uint64_t ticks = 0;
        uint32_t lastLocks = 0;
        int openDevice = -1;
        Entry entries[kWheelPositions];
        int current = -1;
        uint32_t taskWalkUnknown = 0;
    };
    GameState g;

    // ---- Task-tree walk (host-side FindActiveTaskByType, 0x45FEF0) --------------------------------------
    struct TaskFlags
    {
        bool jetpack = false, swim = false, climb = false, phone = false, goggles = false, carTask = false;
        bool unknown = false;
    };

    inline void noteTask(TaskFlags &f, int32_t type)
    {
        switch (type)
        {
        case 0x517: f.jetpack = true; break;
        case 0x518: f.swim = true; break;
        case 0xFE: f.climb = true; break;
        case 0x640: f.phone = true; break;
        case 0x644: f.goggles = true; break;
        default:
            // PC eTaskType numbering (unchanged on PS2): 700..712 are the enter/leave-car complex tasks.
            if (type >= 700 && type <= 712)
                f.carTask = true;
            break;
        }
    }

    inline void walkChain(const uint8_t *m, uint32_t task, TaskFlags &f)
    {
        for (int depth = 0; depth < 16 && validPtr(task); ++depth)
        {
            const uint32_t vt = rd32(m, task);
            if (!validPtr(vt))
            {
                f.unknown = true;
                return;
            }
            const uint32_t typeFn = rd32(m, vt + 0x18u), subFn = rd32(m, vt + 0x10u);
            if (!validPtr(typeFn) || !validPtr(subFn))
            {
                f.unknown = true;
                return;
            }
            int32_t type = 0;
            if (decodeConstReturn(rd32(m, typeFn), rd32(m, typeFn + 4u), type))
                noteTask(f, type);
            else
                f.unknown = true;
            int32_t off = 0;
            switch (decodeSubTask(rd32(m, subFn), rd32(m, subFn + 4u), off))
            {
            case SubTaskKind::Null:
                return;
            case SubTaskKind::Field:
                task = rd32(m, task + static_cast<uint32_t>(off));
                break;
            default:
                f.unknown = true;
                return;
            }
        }
    }

    inline TaskFlags walkTasks(const uint8_t *m, uint32_t ped)
    {
        TaskFlags f;
        const uint32_t intel = rd32(m, ped + kPedIntel);
        if (!validPtr(intel))
            return f;
        const uint32_t tm = intel + 4u;
        // Same order as 0x45FEF0: the first non-null primary chain, then the 6 secondary chains.
        for (uint32_t i = 0; i < 5; ++i)
        {
            const uint32_t t = rd32(m, tm + i * 4u);
            if (t != 0)
            {
                walkChain(m, t, f);
                break;
            }
        }
        for (uint32_t i = 0; i < 6; ++i)
            walkChain(m, rd32(m, tm + 0x14u + i * 4u), f);
        return f;
    }

    // ---- Per-tick helpers --------------------------------------------------------------------------------
    inline void readPad(const uint8_t *m, int16_t raw[kFieldCount])
    {
        for (int i = 0; i < kFieldCount; ++i)
            raw[i] = static_cast<int16_t>(rd16(m, kPad0 + static_cast<uint32_t>(i) * 2u));
    }

    inline bool fieldHeld(int i, int16_t v)
    {
        if ((kStickMask >> i) & 1u)
            return v > 32 || v < -32;
        return v != 0;
    }

    inline int activeDeviceId()
    {
#if defined(GTA_WHEELS_HAVE_INPUT_MANAGER)
        return static_cast<int>(ps2x::input::activeDevice());
#else
        return -1;
#endif
    }

    inline void fillWeaponEntries(const uint8_t *m, uint32_t ped)
    {
        int32_t type[13], clip[13], total[13];
        bool occ[13];
        for (int s = 0; s < 13; ++s)
        {
            const uint32_t w = ped + kPedWeapons + static_cast<uint32_t>(s) * 0x1Cu;
            type[s] = static_cast<int32_t>(rd32(m, w));
            clip[s] = static_cast<int32_t>(rd32(m, w + 8u));
            total[s] = static_cast<int32_t>(rd32(m, w + 0xCu));
            occ[s] = weaponOccupied(s, type[s], total[s]);
        }
        for (int p = 0; p < kWheelPositions; ++p)
        {
            int s = kWeaponPosSlot[p];
            if (p == kThrownPos)
            {
                if ((g.detonatorAlt && occ[kDetonatorSlot]) || (!occ[8] && occ[kDetonatorSlot]))
                    s = kDetonatorSlot;
            }
            Entry &e = g.entries[p];
            e.slot = static_cast<int8_t>(s);
            e.occupied = occ[s];
            e.id = static_cast<int16_t>(occ[s] ? type[s] : 0);
            e.clip = clip[s];
            e.total = total[s];
        }
        const int active = static_cast<int8_t>(rd8(m, ped + kPedActiveSlot));
        g.current = weaponSlotToPos(active);
        if (active > 0 && active < 13)
            g.lastNonFistSlot = active;
    }

    inline void fillRadioEntries(const uint8_t *m)
    {
        for (int p = 0; p < kWheelPositions; ++p)
        {
            Entry &e = g.entries[p];
            e.occupied = true;
            e.slot = -1;
            e.id = static_cast<int16_t>(kRadioPosStation[p]);
            e.clip = e.total = 0;
        }
        const int8_t cur = static_cast<int8_t>(rd8(m, kRadioCurStation));
        g.current = stationToPos(cur == -1 ? 12 : cur);
    }

    // Same body as 0x581640 -> 0x581BD0 guard -> 0x566390 (CAudioEngine::RetuneRadio on PS2).
    inline bool retuneRadio(uint8_t *m, int station)
    {
        const uint32_t guardState = rd32(m, kRadioGuardObj + 8u);
        if (guardState <= 7u)
            return false; // 0x55A180 returns non-zero: the game refuses the retune as well
        if (rd8(m, kUserPause) == 0 && rd8(m, kCodePause) == 0)
            wr32(m, kRadioMgr + 0x78u, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(station))));
        else
        {
            wr32(m, kRadioMgr + 0x74u, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(station))));
            wr32(m, kRadioMgr + 0x58u, rd32(m, kTimeMs));
        }
        return true;
    }

    inline void logLocks(uint32_t locks)
    {
        std::cerr << "[gta_sa:wheels] locks:";
        if (locks == 0) std::cerr << " none";
        for (uint32_t b = 1; b != 0 && b <= kLockTaskWalk; b <<= 1)
            if (locks & b) std::cerr << " " << lockName(b);
        std::cerr << std::endl;
    }

    void endLease(uint8_t *m)
    {
        float v = 0.0f;
        const float guest = rdF(m, kTimeScale);
        if (leaseEnd(g.lease, guest, v))
            wrF(m, kTimeScale, v);
    }

    // ---- The game tick ----------------------------------------------------------------------------------
    void tick(uint8_t *m)
    {
        const uint64_t now = hostMs();
        const bool stale = g.lastTickMs != 0 && now - g.lastTickMs > 500u; // frontend/loading: no ticks for a while
        g.lastTickMs = now;
        ++g.ticks;

        HostInput host;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            host = g_host;
            g_host.mouseDx = g_host.mouseDy = 0.0f;
        }
        // Without the overlay hook nothing reports focus; treat the window as focused.
        const bool focused = host.lastFrameMs == 0 || host.focused;

        int16_t raw[kFieldCount];
        readPad(m, raw);

        // -- Gather the lock snapshot.
        LockSnapshot s;
        const uint32_t pad = kPad0;
        s.controlsDisabled = rd16(m, pad + kPadDisabled);
        s.cycleLock = rd8(m, pad + kPadCycleLock);
        s.cutscene = rd8(m, kCutsceneRunning) != 0;
        s.widescreen = rd8(m, kWideScreenOn) != 0;
        s.paused = rd8(m, kUserPause) != 0 || rd8(m, kCodePause) != 0 || stale;
        uint32_t focus = rd8(m, kPlayerInFocus);
        if (focus > 1u)
            focus = 0u;
        const uint32_t player = kPlayers + focus * kPlayerStride;
        s.playerState = rd8(m, player + 0x108u);
        const uint32_t ped = rd32(m, player);
        s.hasPed = validPtr(ped);
        s.windowFocused = focused;
        s.deviceChanged = g.machine.state != State::Idle && g.openDevice >= 0 && activeDeviceId() != g.openDevice;
        {
            const uint8_t activeCam = rd8(m, kTheCamera + 0x59u);
            if (activeCam < 3)
                s.camMode = static_cast<int16_t>(rd16(m, kTheCamera + 0x174u + activeCam * 0x238u + 0xCu));
        }
        uint32_t veh = 0;
        if (s.hasPed)
        {
            s.pedState = rd32(m, ped + kPedState);
            s.attached = rd32(m, ped + kPedAttached) != 0;
            veh = rd32(m, ped + kPedVehicle);
            // Same test as FindPlayerVehicle 0x263F40 (and gta_sa_pcinput's context): bInVehicle && m_pVehicle.
            s.inVehicle = (rd8(m, ped + kPedInVehFlag) & 1u) != 0 && validPtr(veh);
            s.isDriver = s.inVehicle && rd32(m, veh + kVehDriver) == ped;
            const uint32_t rs = rd32(m, kRadioSettingsPtr);
            s.civilianRadio = validPtr(rs) && rd8(m, rs + 0x17u) == 0;
            const TaskFlags tf = walkTasks(m, ped);
            s.jetpack = tf.jetpack;
            s.swim = tf.swim;
            s.climb = tf.climb;
            s.phone = tf.phone;
            s.goggles = tf.goggles;
            s.carTask = tf.carTask;
            if (tf.unknown)
                ++g.taskWalkUnknown;
        }

        // -- Which wheel applies. Once engaged, the kind stays fixed until Idle.
        if (g.machine.state == State::Idle)
            g.kind = s.inVehicle ? (g.cfg.radio ? Kind::Radio : Kind::None) : Kind::Weapon;
        uint32_t locks = 0;
        if (g.kind == Kind::Weapon)
            locks = evalWeaponLocks(s);
        else if (g.kind == Kind::Radio)
            locks = evalRadioLocks(s);
        else
            locks = kLockInVehicle;
        if (g.cfg.log && locks != g.lastLocks)
            logLocks(locks);
        g.lastLocks = locks;

        // -- Trigger.
        // The fields that count for this press: the wheel kind's trigger fields while Idle, then only the
        // field(s) that started it (so a tap replays exactly what was pressed).
        const uint32_t kindTrig = g.kind == Kind::Weapon ? kWeaponTrigMask : g.kind == Kind::Radio ? kRadioTrigMask : 0u;
        uint32_t pressed = 0;
        for (int i = 0; i < kFieldCount; ++i)
            if (((kindTrig >> i) & 1u) && raw[i] != 0)
                pressed |= 1u << i;
        bool trigger;
        if (g.machine.state == State::Idle)
        {
            trigger = pressed != 0;
            if (trigger && !g.machine.needRelease)
                g.trigMask = pressed;
        }
        else
            trigger = (pressed & g.trigMask) != 0;

        MachineInput in;
        in.nowMs = now;
        in.trigger = trigger;
        in.locked = locks != 0;
        in.openBlocked = g.kind == Kind::Weapon && raw[fR1] != 0; // aiming (W11); R1 is the handbrake in a car
        in.holdDelayMs = g.cfg.holdMs;
        const State before = g.machine.state;
        const Action act = stepMachine(g.machine, in);

        // -- Wheel contents (only while engaged, so idle frames stay cheap).
        if (g.machine.state != State::Idle || act != Action::None)
        {
            if (g.kind == Kind::Weapon && s.hasPed)
                fillWeaponEntries(m, ped);
            else if (g.kind == Kind::Radio)
                fillRadioEntries(m);
        }

        switch (act)
        {
        case Action::Open:
        {
            g.highlighted = g.current;
            g.cx = g.cy = 0.0f;
            g.detonatorAlt = false;
            g.prevSquare = raw[fSquare] != 0;
            g.openDevice = activeDeviceId();
            leaseBegin(g.lease, rdF(m, kTimeScale));
            if (g.cfg.log) std::cerr << "[gta_sa:wheels] open " << (g.kind == Kind::Weapon ? "weapon" : "radio") << std::endl;
            break;
        }
        case Action::Tap:
            if (g.kind == Kind::Weapon && g.cfg.tapFist && s.hasPed)
            {
                const uint32_t pd = rd32(m, ped + kPedPlayerData);
                const int active = static_cast<int8_t>(rd8(m, ped + kPedActiveSlot));
                int target = active != 0 ? 0 : g.lastNonFistSlot;
                if (validPtr(pd) && target >= 0 && target < 13)
                {
                    const uint32_t w = ped + kPedWeapons + static_cast<uint32_t>(target) * 0x1Cu;
                    if (weaponOccupied(target, static_cast<int32_t>(rd32(m, w)), static_cast<int32_t>(rd32(m, w + 0xCu))))
                        wr8(m, pd + kPlayerDataChosen, static_cast<uint8_t>(target));
                }
            }
            else
            {
                // Give the game the press it did not see: 2 frames of the trigger, so its JustDown fires once.
                g.injectMask = g.trigMask;
                g.injectFrames = 2;
            }
            break;
        case Action::Commit:
            if (g.highlighted >= 0 && g.highlighted < kWheelPositions && g.entries[g.highlighted].occupied)
            {
                const Entry &e = g.entries[g.highlighted];
                if (g.kind == Kind::Weapon && s.hasPed)
                {
                    // Let ProcessWeaponSwitch (0x1A3210, later this frame) apply it: it calls RemoveWeaponAnims and
                    // MakeChangesForNewWeapon when m_nChosenWeapon != the active slot. Never write ped+0x758.
                    const uint32_t pd = rd32(m, ped + kPedPlayerData);
                    if (validPtr(pd) && e.slot >= 0)
                        wr8(m, pd + kPlayerDataChosen, static_cast<uint8_t>(e.slot));
                    if (g.cfg.log) std::cerr << "[gta_sa:wheels] commit slot " << int(e.slot) << " (" << weaponName(e.id) << ")" << std::endl;
                }
                else if (g.kind == Kind::Radio && g.highlighted != g.current)
                {
                    const bool ok = retuneRadio(m, e.id);
                    if (g.cfg.log) std::cerr << "[gta_sa:wheels] retune " << stationName(e.id) << (ok ? "" : " (refused by game)") << std::endl;
                }
            }
            break;
        case Action::Cancel:
            if (g.cfg.log) { std::cerr << "[gta_sa:wheels] cancel, "; logLocks(locks); }
            break;
        default:
            break;
        }

        // -- Selection while open.
        const bool engaged = g.machine.state == State::Opening || g.machine.state == State::Open;
        gta_sa_mouselook::detail::s_wheelOpen = engaged; // or the mouse would turn the camera while it picks
        if (engaged)
        {
            const bool mouseMoved = host.mouseDx != 0.0f || host.mouseDy != 0.0f;
            constexpr float kMouseRadiusPx = 120.0f;
            if (mouseMoved)
                cursorAdd(g.cx, g.cy, host.mouseDx / kMouseRadiusPx, host.mouseDy / kMouseRadiusPx);
            else
            {
                const float rx = static_cast<float>(raw[fRSX]), ry = static_cast<float>(raw[fRSY]);
                if (std::sqrt(rx * rx + ry * ry) > 100.0f) // raw bytes, no extra host deadzone
                {
                    const float len = std::sqrt(rx * rx + ry * ry);
                    g.cx = rx / len;
                    g.cy = ry / len;
                }
            }
            if (std::sqrt(g.cx * g.cx + g.cy * g.cy) > 0.25f)
            {
                bool occ[kWheelPositions];
                for (int p = 0; p < kWheelPositions; ++p)
                    occ[p] = g.entries[p].occupied;
                const int pos = angleToSlot(g.cx, g.cy, kWheelPositions);
                const int snapped = nearestOccupied(pos, occ, kWheelPositions);
                if (snapped >= 0)
                    g.highlighted = snapped;
            }
            // Square flips the thrown position between explosive and detonator.
            const bool sq = raw[fSquare] != 0;
            if (g.kind == Kind::Weapon && sq && !g.prevSquare)
                g.detonatorAlt = !g.detonatorAlt;
            g.prevSquare = sq;
        }

        // -- Time scale.
        {
            const float slow = g.kind == Kind::Radio ? g.cfg.radioSlowScale : g.cfg.slowScale;
            const float amount = openAmount(g.machine, now, in.openRampMs, in.closeRampMs);
            if (g.lease.held)
            {
                // Cancel restores at once (pause, death, cutscene...); a commit ramps back during Closing.
                // Idle with the lease still held is the watchdog case: restore unconditionally.
                if (g.machine.state == State::Idle || act == Action::Cancel)
                    endLease(m);
                else
                {
                    float v = 0.0f;
                    if (leaseTick(g.lease, rdF(m, kTimeScale), slow, amount, v))
                        wrF(m, kTimeScale, v);
                }
            }
        }

        // -- Pad filter. Fields we suppress stay at zero until the player releases them (no stray shot or
        //    JustDown edge on close).
        uint32_t active = 0;
        switch (g.machine.state)
        {
        case State::HoldPending: active = g.trigMask; break;
        case State::Opening:
        case State::Open:
        case State::Closing: active = g.kind == Kind::Radio ? kRadioOpenMask : kWeaponOpenMask; break;
        default: break;
        }
        if (before != State::Idle && g.machine.state == State::Idle)
            g.openDevice = -1;
        uint32_t held = 0;
        for (int i = 0; i < kFieldCount; ++i)
            if (fieldHeld(i, raw[i]))
                held |= 1u << i;
        g.latch = (g.latch | active) & held;
        const uint32_t suppress = active | g.latch;
        for (int i = 0; i < kFieldCount; ++i)
            if ((suppress >> i) & 1u)
                wr16(m, kPad0 + static_cast<uint32_t>(i) * 2u, 0);
        if (g.injectFrames > 0)
        {
            for (int i = 0; i < kFieldCount; ++i)
                if ((g.injectMask >> i) & 1u)
                    wr16(m, kPad0 + static_cast<uint32_t>(i) * 2u, 0xFFu);
            --g.injectFrames;
        }

        // -- Publish the snapshot for the overlay.
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            g_snap.tickMs = now;
            g_snap.ticks = g.ticks;
            g_snap.state = g.machine.state;
            g_snap.kind = g.kind;
            g_snap.amount = openAmount(g.machine, now, in.openRampMs, in.closeRampMs);
            g_snap.highlighted = g.highlighted;
            g_snap.current = g.current;
            std::memcpy(g_snap.entries, g.entries, sizeof(g.entries));
            g_snap.locks = locks | (g.taskWalkUnknown ? kLockTaskWalk : 0u);
            g_snap.tsStored = g.lease.held ? g.lease.stored : rdF(m, kTimeScale);
            g_snap.tsGuest = rdF(m, kTimeScale);
            g_snap.cursorValid = engaged && std::sqrt(g.cx * g.cx + g.cy * g.cy) > 0.25f;
            g_snap.cursorX = g.cx;
            g_snap.cursorY = g.cy;
        }
    }

    PS2Runtime::RecompiledFunction s_origUpdatePads = nullptr;

    void updatePadsWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        const uint32_t sp = getRegU32(ctx, 29);
        {
            // Without a tick the game would see the buttons the open wheel hides, for one frame.
            const ps2x_checkpoint::Hold hold;
            s_origUpdatePads(rdram, ctx, rt);
        }
        // The original may still unwind to the scheduler and resume later without coming back through here; only
        // tick when it really returned to its caller.
        if (ctx->pc != ra || getRegU32(ctx, 29) != sp)
            return;
        tick(rdram);
    }

    // ---- Overlay (window thread) ------------------------------------------------------------------------
    void drawIn(float x, float y, float w, float h)
    {
        Snapshot snap;
        const uint64_t now = hostMs();
        {
            std::lock_guard<std::mutex> lk(g_mutex);
#if defined(GTA_WHEELS_HAVE_RAYLIB)
            const Vector2 d = GetMouseDelta();
            if (IsWindowFocused())
            {
                g_host.mouseDx += d.x;
                g_host.mouseDy += d.y;
            }
            g_host.focused = IsWindowFocused();
#endif
            g_host.lastFrameMs = now;
            snap = g_snap;
        }
#if defined(GTA_WHEELS_HAVE_RAYLIB)
        if (snap.kind == Kind::None || snap.state == State::Idle || snap.state == State::HoldPending)
            return;
        if (now - snap.tickMs > 200u) // game not ticking (pause menu, loading): draw nothing
            return;
        const float a = std::max(0.0f, std::min(1.0f, snap.amount));
        if (a <= 0.01f)
            return;
        const float minDim = std::min(w, h);
        const Vector2 c{x + w * 0.5f, y + h * 0.5f};
        const float rOuter = minDim * 0.36f, rInner = minDim * 0.17f, rLabel = (rOuter + rInner) * 0.5f;
        const auto alpha = [a](int v) { return static_cast<unsigned char>(std::max(0, std::min(255, static_cast<int>(v * a)))); };
        const Color bg{0, 0, 0, alpha(150)};
        const Color seg{20, 20, 20, alpha(170)};
        const Color segEmpty{20, 20, 20, alpha(90)};
        const Color hl{159, 207, 114, alpha(220)};  // close to the SA HUD green
        const Color cur{230, 230, 230, alpha(90)};
        const Color txt{235, 235, 235, alpha(255)};
        const Color dim{140, 140, 140, alpha(255)};

        DrawCircleV(c, rOuter + minDim * 0.01f, bg);
        const float step = 360.0f / static_cast<float>(kWheelPositions);
        for (int p = 0; p < kWheelPositions; ++p)
        {
            const Entry &e = snap.entries[p];
            // raylib angles: 0 = +x, clockwise on screen. Position p is centred at p*step from the top.
            const float mid = p * step - 90.0f;
            const float gap = 1.5f;
            Color col = e.occupied ? seg : segEmpty;
            if (p == snap.highlighted)
                col = hl;
            DrawRing(c, rInner, rOuter, mid - step * 0.5f + gap, mid + step * 0.5f - gap, 16, col);
            if (p == snap.current && p != snap.highlighted)
                DrawRing(c, rOuter - minDim * 0.012f, rOuter, mid - step * 0.5f + gap, mid + step * 0.5f - gap, 16, cur);

            const char *label = snap.kind == Kind::Weapon ? (e.occupied ? weaponName(e.id) : "") : stationName(e.id);
            if (!*label)
                continue;
            const float rad = (p * step) * kPi / 180.0f;
            const int fs = std::max(10, static_cast<int>(minDim * 0.022f));
            const int tw = MeasureText(label, fs);
            const float lx = c.x + rLabel * std::sin(rad) - tw * 0.5f;
            const float ly = c.y - rLabel * std::cos(rad) - fs * 0.5f;
            DrawText(label, static_cast<int>(lx), static_cast<int>(ly), fs, e.occupied ? txt : dim);
        }

        // Centre: highlighted (or current) item name and ammo.
        const int show = snap.highlighted >= 0 ? snap.highlighted : snap.current;
        if (show >= 0 && show < kWheelPositions)
        {
            const Entry &e = snap.entries[show];
            const int fs = std::max(12, static_cast<int>(minDim * 0.032f));
            const char *name = snap.kind == Kind::Weapon ? (e.occupied ? weaponName(e.id) : "") : stationName(e.id);
            int tw = MeasureText(name, fs);
            DrawText(name, static_cast<int>(c.x - tw * 0.5f), static_cast<int>(c.y - fs), fs, txt);
            if (snap.kind == Kind::Weapon && e.occupied)
            {
                const std::string ammo = ammoText(e.slot, e.id, e.clip, e.total);
                if (!ammo.empty())
                {
                    const int fs2 = std::max(10, static_cast<int>(minDim * 0.026f));
                    tw = MeasureText(ammo.c_str(), fs2);
                    DrawText(ammo.c_str(), static_cast<int>(c.x - tw * 0.5f), static_cast<int>(c.y + fs * 0.2f), fs2, dim);
                }
            }
        }
        if (snap.cursorValid)
            DrawCircleV(Vector2{c.x + snap.cursorX * rInner * 0.8f, c.y + snap.cursorY * rInner * 0.8f}, minDim * 0.008f, hl);
#else
        (void)x; (void)y; (void)w; (void)h; (void)snap;
#endif
    }
} // namespace detail

// ---- Public API ---------------------------------------------------------------------------------------

// Registers the game-thread tick (wrapper of CPad::UpdatePads 0x2479A0). No-op unless PS2X_GTA_WHEELS=1 and the
// mode is not "classic".
void apply(PS2Runtime &runtime)
{
    using namespace detail;
    g.cfg = readConfig();
    if (!g.cfg.enabled)
        return;
    if (g.cfg.classic)
    {
        std::cerr << "[gta_sa:wheels] classic mode: wheels off" << std::endl;
        return;
    }
    s_origUpdatePads = runtime.lookupFunction(kUpdatePads);
    const bool ok = s_origUpdatePads != nullptr && runtime.replaceFunction(kUpdatePads, &updatePadsWrap);
#if defined(GTA_WHEELS_HAVE_OVERLAY_HOOK)
    ps2x::overlay::setCallback([](PS2Runtime &, float x, float y, float w, float h) { detail::drawIn(x, y, w, h); });
#endif
    std::cerr << "[gta_sa:wheels] " << (ok ? "enabled (hold L1/Tab on foot = weapons, hold D-pad Up/Down or Ins/Del/4/R driving = radio)"
                                           : "FAILED to hook CPad::UpdatePads 0x2479A0")
              << " slowmo=" << g.cfg.slowScale << " radio=" << (g.cfg.radio ? 1 : 0) << " radioSlowmo=" << g.cfg.radioSlowScale
              << " holdMs=" << g.cfg.holdMs << " tap=" << (g.cfg.tapFist ? "fist" : "passthrough")
#if defined(GTA_WHEELS_HAVE_OVERLAY_HOOK)
              << " overlay=hook"
#else
              << " overlay=none (call gta_sa_wheels::drawOverlay from the present loop)"
#endif
              << std::endl;
}

// Window thread, between BeginDrawing/EndDrawing, after the game frame is drawn. Uses the same letterbox
// rectangle as the presentation loop when the hook passes it; this fallback assumes a 4:3 picture.
void drawOverlay(PS2Runtime &runtime)
{
    (void)runtime;
    if (!detail::g.cfg.enabled || detail::g.cfg.classic)
        return;
#if defined(GTA_WHEELS_HAVE_RAYLIB)
    const float sw = static_cast<float>(GetScreenWidth()), sh = static_cast<float>(GetScreenHeight());
    const float h = std::min(sh, sw * 3.0f / 4.0f), w = h * 4.0f / 3.0f;
    detail::drawIn((sw - w) * 0.5f, (sh - h) * 0.5f, w, h);
#endif
}

#endif // GTA_SA_WHEELS_LOGIC_ONLY
} // namespace gta_sa_wheels

#if !defined(GTA_SA_WHEELS_LOGIC_ONLY)
#if defined(GTA_WHEELS_HAVE_RAYLIB)
#include "gta_sa_start.inc" // the start screen on Linux and handhelds (called by gta_sa_pcmenu::apply)
#else
namespace gta_sa_start { void run() {} }
#endif
#endif
