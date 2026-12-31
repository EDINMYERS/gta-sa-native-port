// gta_sa_mouselook.inc - the mouse turns the camera directly, as in the PC version.
//
// Included by gta_sa_pcinput.inc; its apply() turns this on together with the PC keyboard controls.
// PS2X_GTA_MOUSE_DIRECT=0 keeps the old way (mouse motion as right-stick deflection).
//
// Why: the PS2 camera reads the right stick as a speed. It squares the value (small motions almost vanish), stops at
// full deflection (about 140 degrees per second) and blends the speed over several frames, so a mouse on the stick
// lags behind the hand. The PC version adds mouse motion to the camera angles instead; so does this.
//
// How: each CCam::Process_* of the player's views is wrapped. Before it runs, the camera's state is turned by the mouse
// motion since the last frame, as if the last frame had already ended there; the game's own code then follows,
// clamps and collides as usual. The follow cameras derive their angles from the stored camera positions, so those turn
// around the target together with the angles.
//
// On foot the PS2 camera also swings back behind the player on its own, up to 25 degrees per second. That fights the
// mouse, and the PC version does not do it: for View::holdMs after the mouse moved, the view stays where the mouse left
// it. In a vehicle it stays relative to the vehicle, and goes back behind it soon after.
// PS2X_GTA_MOUSE_HOLD=0 keeps the swing.
//
// First person (F10, gta_sa_mods.inc): the views of a man on foot stay as they are, with the mouse and everything else; only
// the place of the finished camera is moved to his eyes, and the game gets its own back before the next frame. That cannot
// be done after Process_*: its collision code leaves through the dispatcher, so a wrapper never sees its end. CCamera::Process
// calls 0x226D20 (a zoom in progress) in every frame, between CCam::Process and its first look at the result.
//
// CCam (SLUS_209.46 v3.00): +0xAC vertical angle, +0xB0 its speed, +0xB4 FOV, +0xBC horizontal angle, +0xC0 its speed,
// +0x148 target of the last frame, +0x190 front, +0x19C source, +0x1D8 and +0x1E4 stored positions (follow cameras).
// front = (-cos(h)cos(v), -sin(h)cos(v), sin(v)); Process_*(this a0, const CVector &target a1, ...).

#include "runtime/input_manager.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace gta_sa_mouselook
{
inline bool s_firstPerson = false; // wanted now (gta_sa_mods.inc sets it every frame)
inline bool s_swimming = false;   // CJ swims: his eyes are ahead of him, not above (gta_sa_mods2.inc)
inline float s_water = -1000.0f;  // how high the water is where he swims, without the waves; -1000 = not known
enum Seat { kCar, kTwoWheels, kBoat, kPlane, kHelicopter }; // two wheels: motorcycles, the quad and bicycles
inline int s_seat = kCar; // what CJ sits in (gta_sa_mods2.inc)
namespace detail
{
    constexpr float kRadPerPixel = 0.0025f; // at MouseSensitivity 3.0 and FOV 80
    constexpr float kVerticalRatio = 0.8f;
    constexpr float kMaxPitch = 1.5f;
    constexpr long long kGapMs = 250;
    // A larger change than the swing makes in one frame is the game's own doing (a limit, a wall, a new place).
    constexpr float kMaxSwingH = 0.25f, kMaxSwingV = 0.05f;
    constexpr uint32_t kPad0 = 0x007016C0u, kPadDisabled = 0x6Eu; // CPad::DisablePlayerControls (u16)
    constexpr uint32_t kInvertLookY = 0x0066C038u;                // the game's own "invert look" (u8)
    constexpr uint32_t kVert = 0xACu, kFov = 0xB4u, kHorz = 0xBCu, kVertSpeed = 0xB0u, kHorzSpeed = 0xC0u, kInit = 0x0Au;
    constexpr uint32_t kEntity = 0x21Cu, kMatrix = 0x14u, kForward = 0x10u; // CCam target, its matrix, forward axis
    constexpr uint32_t kTarget = 0x148u, kFront = 0x190u, kSource = 0x19Cu, kStored0 = 0x1D8u, kStored1 = 0x1E4u;

    struct View
    {
        uint32_t pc;
        bool follows; // keeps its position between frames
        bool onVehicle; // the view is held relative to it
        int holdMs;     // how long the view stays after the mouse moved
        const char *name;
        PS2Runtime::RecompiledFunction orig;
    };
    inline View s_views[] = {
        {0x00207F30u, true, false, 5000, "on foot", nullptr},
        {0x00209CF0u, true, true, 2000, "vehicle", nullptr},
        {0x00204D40u, false, false, 0, "aiming", nullptr},
        {0x0020C690u, false, false, 0, "first person", nullptr}, // sniper, camera, M16
        {0x0020DEE0u, false, false, 0, "rocket scope", nullptr},
    };
    inline bool s_log = false, s_direct = true, s_hold = true;
    inline bool s_wheelOpen = false; // the weapon or radio wheel is open: the mouse picks there, the camera stays (gta_sa_wheels.inc)
    inline float s_lastTargetZ = 0.0f;
    inline uint32_t s_lastCam = 0u, s_lastEntity = 0u;
    inline const View *s_lastView = nullptr;
    inline long long s_lastMs = 0, s_movedMs = -100000; // the last frame, the last one with mouse motion
    inline float s_eyePitch = 0.0f; // first person: up and down from the mouse alone. The follow camera looks down when a wall is near it
    inline float s_eyeSide = 0.0f; // the same to the side in a vehicle, from its own direction; both go back when the mouse rests
    inline float s_heldH = 0.0f, s_heldV = 0.0f;         // where the view pointed after the last frame's turn

    inline long long nowMs()
    {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }
    inline float wrapped(float a) { return std::remainder(a, 6.28318531f); }

    inline bool validPtr(uint32_t p) { return p >= 0x00100000u && p < 0x01FFFFF0u; }
    inline float rdf(const uint8_t *m, uint32_t a)
    {
        float v;
        std::memcpy(&v, m + (a & 0x01FFFFFCu), 4);
        return v;
    }
    inline uint32_t rd32(const uint8_t *m, uint32_t a)
    {
        uint32_t v;
        std::memcpy(&v, m + (a & 0x01FFFFFCu), 4);
        return v;
    }
    inline float heading(const uint8_t *m, uint32_t entity)
    {
        const uint32_t matrix = validPtr(entity) ? rd32(m, entity + kMatrix) : 0u;
        return validPtr(matrix) ? std::atan2(rdf(m, matrix + kForward + 4u), rdf(m, matrix + kForward)) : 0.0f;
    }
    inline void wrf(uint8_t *m, uint32_t a, float v) { std::memcpy(m + (a & 0x01FFFFFCu), &v, 4); }

    // Turns the vector d (camera towards target) by dh around z and dv up; returns the vertical turn that fitted.
    inline float turn(float (&d)[3], float dh, float dv)
    {
        const float h = std::sqrt(d[0] * d[0] + d[1] * d[1]);
        const float len = std::sqrt(h * h + d[2] * d[2]);
        if (!(len > 1.0e-3f) || !(h > 1.0e-4f) || !std::isfinite(len))
            return 0.0f;
        const float v = std::atan2(d[2], h);
        const float v2 = std::fmin(std::fmax(v + dv, -kMaxPitch), kMaxPitch);
        const float k = len * std::cos(v2) / h, c = std::cos(dh), s = std::sin(dh);
        const float x = d[0] * k, y = d[1] * k;
        d[0] = x * c - y * s;
        d[1] = x * s + y * c;
        d[2] = len * std::sin(v2);
        return v2 - v;
    }

    inline float turnPoint(uint8_t *m, uint32_t at, const float (&centre)[3], float dh, float dv)
    {
        float d[3];
        for (uint32_t i = 0; i < 3u; ++i)
            d[i] = centre[i] - rdf(m, at + i * 4u);
        const float fitted = turn(d, dh, dv);
        for (uint32_t i = 0; i < 3u; ++i)
            if (std::isfinite(d[i]))
                wrf(m, at + i * 4u, centre[i] - d[i]);
        return fitted;
    }

    inline void look(uint8_t *m, uint32_t cam, uint32_t target, const View &view)
    {
        float dx = 0.0f, dy = 0.0f;
        const bool moved = s_direct && ps2x::input::takeMouseLook(dx, dy) && !s_wheelOpen; // always taken: motion made while blocked is not kept
        const float targetZ = rdf(m, target + 8u);
        // The game looks at a point above the target; last frame's height above it is close enough.
        const bool sameCam = s_lastCam == cam;
        float height = sameCam ? rdf(m, cam + kTarget + 8u) - s_lastTargetZ : 0.0f;
        if (!(std::fabs(height) < 5.0f))
            height = 0.0f;
        const long long now = nowMs();
        const uint32_t entity = rd32(m, cam + kEntity);
        const bool nextFrame = sameCam && s_lastEntity == entity && s_lastView == &view && now - s_lastMs < kGapMs;
        s_lastEntity = entity;
        s_lastCam = cam;
        s_lastView = &view;
        s_lastTargetZ = targetZ;
        s_lastMs = now;
        const bool controls = m[kPad0 + kPadDisabled] == 0 && m[kPad0 + kPadDisabled + 1u] == 0;
        const bool ready = controls && m[cam + kInit] == 0;
        if (moved && ready)
            s_movedMs = now;

        float dh = 0.0f, dv = 0.0f;
        if (moved && ready)
        {
            const float scale = kRadPerPixel * std::fmin(std::fmax(rdf(m, cam + kFov), 5.0f), 120.0f) / 80.0f;
            dh = -dx * scale;
            // Up looks up, with the mouse as with the right stick. On the PS2 stick up looks down; the game's own option
            // "Invert Look" turns that over, so here it is on from the start (keepStick below). F3 and InvertMouseY are for the mouse only.
            dv = (m[kInvertLookY] != 0 ? -dy : dy) * scale * kVerticalRatio;
            s_eyePitch = std::fmin(std::fmax(s_eyePitch + dv, -1.35f), 1.35f);
            if (view.onVehicle)
                s_eyeSide = std::fmin(std::fmax(s_eyeSide + dh, -2.8f), 2.8f);
        }
        const float centre[3] = {rdf(m, target), rdf(m, target + 4u), targetZ + height};
        if (view.follows)
        {
            // Where the game will see the view point: from the stored position to the player as he stands now.
            const float vx = centre[0] - rdf(m, cam + kStored0), vy = centre[1] - rdf(m, cam + kStored0 + 4u),
                        vz = centre[2] - rdf(m, cam + kStored0 + 8u);
            const float h = std::atan2(-vy, -vx), v = std::atan2(vz, std::sqrt(vx * vx + vy * vy));
            const float base = view.onVehicle ? heading(m, entity) : 0.0f;
            if (s_hold && ready && nextFrame && now - s_movedMs < view.holdMs)
            {
                const float backH = wrapped(s_heldH + base - h), backV = s_heldV - v;
                if (std::fabs(backH) < kMaxSwingH)
                {
                    dh += backH;
                    wrf(m, cam + kHorz, h); // the turn below brings both to the held direction
                    wrf(m, cam + kHorzSpeed, 0.0f);
                }
                if (std::fabs(backV) < kMaxSwingV)
                {
                    dv += backV;
                    wrf(m, cam + kVertSpeed, 0.0f);
                }
            }
            s_heldH = wrapped(h + dh - base);
            s_heldV = std::fmin(std::fmax(v + dv, -kMaxPitch), kMaxPitch);
        }
        if (dh != 0.0f || dv != 0.0f)
        {
            if (view.follows)
            {
                dv = turnPoint(m, cam + kStored0, centre, dh, dv);
                turnPoint(m, cam + kStored1, centre, dh, dv);
                turnPoint(m, cam + kSource, centre, dh, dv);
            }
            float front[3] = {rdf(m, cam + kFront), rdf(m, cam + kFront + 4u), rdf(m, cam + kFront + 8u)};
            turn(front, dh, dv);
            for (uint32_t i = 0; i < 3u; ++i)
                wrf(m, cam + kFront + i * 4u, front[i]);
            wrf(m, cam + kHorz, wrapped(rdf(m, cam + kHorz) + dh));
            wrf(m, cam + kVert, rdf(m, cam + kVert) + dv);
        }
        if (s_log)
            std::printf("[mouselook] %s ms=%lld dx=%.1f dy=%.1f h=%.4f v=%.4f fov=%.1f up=%.2f\n", view.name,
                        nowMs(),
                        dx, dy, rdf(m, cam + kHorz), std::asin(std::fmin(std::fmax(rdf(m, cam + kFront + 8u), -1.0f), 1.0f)),
                        rdf(m, cam + kFov), height);
    }

    // ---- first person ----
    constexpr uint32_t kZoomStep = 0x00226D20u, kCams = 0x174u, kCamSize = 0x238u, kActiveCam = 0x59u; // of CCamera
    constexpr uint32_t kSourceForBlend = 0x1A8u; // where a blend to the next view starts
    constexpr uint32_t kPlayerPed = 0x0070A160u, kPedFlags = 0x4A4u, kDucking = 0x04000000u;
    constexpr uint32_t kUp = 0x1B4u;
    constexpr float kEyesUp = 0.66f, kEyesAhead = 0.20f, kDuck = 0.45f, kEyesOverWater = 0.45f;
    // From the seat. In a car the eyes are just outside the windscreen: its tinted glass would darken the whole picture. On a motorcycle they
    // are ahead of the head, or the helmet stands in the view.
    // In a boat they look over the windscreen, which is higher than the driver's own head; in a plane a little over the engine.
    struct Eyes { float up, ahead; };
    constexpr Eyes kSeats[] = {{0.62f, 0.80f}, {0.62f, 0.46f}, {1.10f, 0.15f}, {0.78f, 0.80f}, {0.62f, 0.80f}}; // as in Seat
    constexpr uint32_t kSpeedZ = 0x4Cu, kWeapons = 0x5E0u, kActiveSlot = 0x758u, kParachute = 46u;
    constexpr float kFallLook = 0.80f; // falling and under the parachute the ground is what one wants to see, not the sky
    inline float s_fall = 0.0f, s_flat = 0.0f;
    inline bool hasParachute(const uint8_t *m, uint32_t ped)
    {
        const uint32_t slot = m[(ped + kActiveSlot) & 0x01FFFFFFu];
        return slot < 13u && rd32(m, ped + kWeapons + slot * 0x1Cu) == kParachute;
    }
    inline bool falls(const uint8_t *m, uint32_t ped)
    {
        const float speed = rdf(m, ped + kSpeedZ); // x 50 = metres a second
        return speed < -0.14f || (speed < -0.02f && hasParachute(m, ped));
    }
    inline PS2Runtime::RecompiledFunction s_zoomStep = nullptr;
    inline uint32_t s_vehicleCam = 0u; // like the next one, in a vehicle
    inline float s_swim = 0.0f;
    inline uint32_t s_onFootCam = 0u, s_movedCam = 0u; // seen in this frame; the one with our place in it
    inline bool s_aiming = false;
    inline float s_ownSource[3] = {}, s_ownTarget[3] = {}, s_ownFront[3] = {}, s_ownUp[3] = {}, s_duck = 0.0f;
    inline void giveBack(uint8_t *m)
    {
        for (uint32_t i = 0; i < 3u && s_movedCam != 0u; ++i)
        {
            wrf(m, s_movedCam + kSource + i * 4u, s_ownSource[i]);
            wrf(m, s_movedCam + kTarget + i * 4u, s_ownTarget[i]);
            wrf(m, s_movedCam + kFront + i * 4u, s_ownFront[i]);
            wrf(m, s_movedCam + kUp + i * 4u, s_ownUp[i]);
        }
        s_movedCam = 0u;
    }
    // First person on foot: the right stick, up and down. To the side it turns the game's own camera, which the view follows; that camera's height is
    // not taken over (s_eyePitch), so the stick has to move the view itself, like the mouse in look().
    inline void stickPitch(const uint8_t *m)
    {
        static long long s_last = 0;
        static float s_push = 0.0f;
        const long long now = nowMs();
        const float seconds = now - s_last < kGapMs ? static_cast<float>(now - s_last) / 1000.0f : 0.0f;
        s_last = now;
        int16_t y = 0;
        std::memcpy(&y, m + kPad0 + 6u, sizeof(y));
        const bool controls = m[kPad0 + kPadDisabled] == 0 && m[kPad0 + kPadDisabled + 1u] == 0;
        constexpr float kDead = 24.0f, kFull = 120.0f, kSpeed = 1.9f; // radians a second with the stick all the way
        const float size = std::fmin((std::abs(static_cast<float>(y)) - kDead) / (kFull - kDead), 1.0f);
        const float push = controls && !s_wheelOpen && size > 0.0f ? (y > 0 ? size : -size) * (0.35f + 0.65f * size) : 0.0f; // finer near the middle
        s_push += (push - s_push) * std::fmin(seconds * 14.0f, 1.0f);
        s_eyePitch = std::fmin(std::fmax(s_eyePitch + (m[kInvertLookY] != 0 ? -s_push : s_push) * kSpeed * seconds, -1.35f), 1.35f);
    }
    inline void toTheEyes(uint8_t *m, uint32_t cam)
    {
        const uint32_t ped = rd32(m, kPlayerPed), matrix = validPtr(ped) ? rd32(m, ped + kMatrix) : 0u;
        const float x = rdf(m, cam + kFront), y = rdf(m, cam + kFront + 4u), length = std::sqrt(x * x + y * y);
        if (!validPtr(matrix) || !(length > 0.01f))
            return;
        s_duck += (rd32(m, ped + kPedFlags) & kDucking) != 0 ? 0.08f : -0.08f;
        s_duck = std::fmin(std::fmax(s_duck, 0.0f), kDuck);
        s_swim = std::fmin(std::fmax(s_swim + (s_swimming ? 0.05f : -0.05f), 0.0f), 1.0f);
        // Before the parachute opens he lies flat in the air: the head is ahead of him, and from above it one would see his back.
        s_flat = std::fmin(std::fmax(s_flat + (rdf(m, ped + kSpeedZ) < -0.25f && hasParachute(m, ped) ? 0.06f : -0.06f), 0.0f), 1.0f);
        const float ahead = kEyesAhead + 0.35f * s_swim + 0.85f * s_flat;
        const float eyes[3] = {x / length * ahead, y / length * ahead, kEyesUp - s_duck - 0.42f * s_swim - 0.55f * s_flat};
        // Shots go where the game's own camera looks, so while he aims the view keeps its direction.
        const float ownPitch = std::asin(std::fmin(std::fmax(rdf(m, cam + kFront + 8u), -1.0f), 1.0f));
        stickPitch(m);
        if (s_aiming)
            s_eyePitch = ownPitch;
        s_fall = std::fmin(std::fmax(s_fall + (falls(m, ped) && !s_aiming ? 0.025f : -0.05f), 0.0f), 1.0f);
        const float pitch = std::fmin(std::fmax(s_eyePitch - kFallLook * s_fall, -1.35f), 1.35f);
        const float c = std::cos(pitch), s = std::sin(pitch), fx = x / length, fy = y / length;
        const float front[3] = {fx * c, fy * c, s}, up[3] = {-fx * s, -fy * s, c};
        for (uint32_t i = 0; i < 3u; ++i)
        {
            s_ownFront[i] = rdf(m, cam + kFront + i * 4u);
            s_ownUp[i] = rdf(m, cam + kUp + i * 4u);
            wrf(m, cam + kFront + i * 4u, front[i]);
            wrf(m, cam + kUp + i * 4u, up[i]);
            float at = rdf(m, matrix + 0x30u + i * 4u) + eyes[i];
            // He swims lower than he looks: at the surface his eyes stay above the water. When he dives they go with him.
            if (i == 2u && s_swim > 0.0f && s_water > -999.0f && at < s_water + kEyesOverWater && at > s_water - 1.5f)
                at += (s_water + kEyesOverWater - at) * s_swim;
            s_ownSource[i] = rdf(m, cam + kSource + i * 4u);
            s_ownTarget[i] = rdf(m, cam + kTarget + i * 4u);
            wrf(m, cam + kSource + i * 4u, at);
            wrf(m, cam + kSourceForBlend + i * 4u, at);
            wrf(m, cam + kTarget + i * 4u, at + 3.0f * rdf(m, cam + kFront + i * 4u));
        }
        s_movedCam = cam;
    }
    // The driver's eyes: they sit and lean with the vehicle; mouse or right stick look around, and the view goes back by itself.
    inline void toTheDriver(uint8_t *m, uint32_t cam)
    {
        const uint32_t ped = rd32(m, kPlayerPed), vehicle = validPtr(ped) ? rd32(m, ped + 0x5CCu) : 0u;
        const uint32_t seat = validPtr(ped) ? rd32(m, ped + kMatrix) : 0u, matrix = validPtr(vehicle) ? rd32(m, vehicle + kMatrix) : 0u;
        if (!validPtr(seat) || !validPtr(matrix))
            return;
        if (nowMs() - s_movedMs > 1500)
            s_eyeSide *= 0.93f, s_eyePitch *= 0.93f;
        int16_t stick[2];
        std::memcpy(stick, m + kPad0 + 4u, sizeof(stick));
        static float s_stick[2] = {};
        for (int i = 0; i < 2; ++i)
            s_stick[i] += ((std::abs(stick[i]) > 24 ? static_cast<float>(stick[i]) / 128.0f : 0.0f) - s_stick[i]) * 0.15f;
        const float side = s_eyeSide - 2.2f * s_stick[0], pitch = std::fmin(std::fmax(s_eyePitch - 0.6f * s_stick[1], -1.2f), 1.2f);
        float right[3], ahead[3], up[3];
        for (uint32_t i = 0; i < 3u; ++i)
        {
            ahead[i] = rdf(m, matrix + kForward + i * 4u);
            up[i] = 0.7f * rdf(m, matrix + 0x20u + i * 4u) + (i == 2u ? 0.3f : 0.0f); // not every tilt of the vehicle
        }
        const float along = ahead[0] * up[0] + ahead[1] * up[1] + ahead[2] * up[2];
        float length = 0.0f;
        for (uint32_t i = 0; i < 3u; ++i)
            up[i] -= along * ahead[i], length += up[i] * up[i];
        length = std::sqrt(length);
        if (!(length > 0.05f)) // on its nose
            return;
        for (float &v : up)
            v /= length;
        for (uint32_t i = 0; i < 3u; ++i)
            right[i] = ahead[(i + 1u) % 3u] * up[(i + 2u) % 3u] - ahead[(i + 2u) % 3u] * up[(i + 1u) % 3u];
        const float c = std::cos(pitch), s = std::sin(pitch), cs = std::cos(side), sn = std::sin(side);
        static const Eyes s_test = []() { Eyes e{0.0f, 0.0f}; const char *v = std::getenv("PS2X_GTA_MODS_TEST_EYES"); return v != nullptr && std::sscanf(v, "%f %f", &e.up, &e.ahead) == 2 ? e : Eyes{0.0f, 0.0f}; }();
        const Eyes &eyes = s_test.up != 0.0f ? s_test : kSeats[s_seat]; // tests only
        for (uint32_t i = 0; i < 3u; ++i)
        {
            const float flat = ahead[i] * cs - right[i] * sn, at = rdf(m, seat + 0x30u + i * 4u) + up[i] * eyes.up + ahead[i] * eyes.ahead;
            s_ownFront[i] = rdf(m, cam + kFront + i * 4u);
            s_ownUp[i] = rdf(m, cam + kUp + i * 4u);
            s_ownSource[i] = rdf(m, cam + kSource + i * 4u);
            s_ownTarget[i] = rdf(m, cam + kTarget + i * 4u);
            const float front = flat * c + up[i] * s;
            wrf(m, cam + kFront + i * 4u, front);
            wrf(m, cam + kUp + i * 4u, up[i] * c - flat * s);
            wrf(m, cam + kSource + i * 4u, at);
            wrf(m, cam + kSourceForBlend + i * 4u, at);
            wrf(m, cam + kTarget + i * 4u, at + 3.0f * front);
        }
        s_movedCam = cam;
    }
    inline void zoomStep(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t camera = getRegU32(ctx, 4) & 0x01FFFFFFu;
        s_movedCam = 0u; // given back above, or another view runs now
        if (ctx->pc == kZoomStep && s_firstPerson && s_onFootCam != 0u && s_onFootCam == camera + kCams + rdram[camera + kActiveCam] * kCamSize)
            toTheEyes(rdram, s_onFootCam);
        else if (ctx->pc == kZoomStep && s_firstPerson && s_vehicleCam != 0u && s_vehicleCam == camera + kCams + rdram[camera + kActiveCam] * kCamSize)
            toTheDriver(rdram, s_vehicleCam);
        s_onFootCam = s_vehicleCam = 0u;
        s_zoomStep(rdram, ctx, rt);
    }

    template <int I>
    void wrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t cam = getRegU32(ctx, 4), target = getRegU32(ctx, 5);
        if (ctx->pc == s_views[I].pc && validPtr(cam) && validPtr(target))
        {
            giveBack(rdram);
            if (!s_firstPerson)
                s_eyePitch = s_eyeSide = 0.0f;
            look(rdram, cam & 0x01FFFFFFu, target & 0x01FFFFFFu, s_views[I]);
            if (I == 0 || I == 2) // on foot, aiming
                s_onFootCam = cam & 0x01FFFFFFu, s_aiming = I == 2;
            if (I == 1)
                s_vehicleCam = cam & 0x01FFFFFFu;
        }
        s_views[I].orig(rdram, ctx, rt);
    }
} // namespace detail

inline void apply(PS2Runtime &runtime)
{
    using namespace detail;
    const char *env = std::getenv("PS2X_GTA_MOUSE_DIRECT");
    const char *log = std::getenv("PS2X_GTA_DIAG_MOUSELOOK");
    s_log = log != nullptr && log[0] == '1';
    s_direct = env == nullptr || env[0] != '0';
    const char *hold = std::getenv("PS2X_GTA_MOUSE_HOLD");
    s_hold = s_direct && (hold == nullptr || hold[0] != '0');
    if (!s_direct)
    {
        std::cerr << "[gta_sa:mouselook] PS2X_GTA_MOUSE_DIRECT=0: mouse on the right stick" << std::endl;
        if (!s_log)
            return; // with the log the views stay wrapped, to measure the old way
    }
    const PS2Runtime::RecompiledFunction wraps[] = {&wrap<0>, &wrap<1>, &wrap<2>, &wrap<3>, &wrap<4>};
    int ok = 0;
    for (size_t i = 0; i < std::size(s_views); ++i)
    {
        s_views[i].orig = runtime.hasFunction(s_views[i].pc) ? runtime.lookupFunction(s_views[i].pc) : nullptr;
        if (s_views[i].orig != nullptr && runtime.replaceFunction(s_views[i].pc, wraps[i]))
            ++ok;
        else
            std::cerr << "[gta_sa:mouselook] could not wrap the " << s_views[i].name << " camera" << std::endl;
    }
    s_zoomStep = runtime.hasFunction(kZoomStep) ? runtime.lookupFunction(kZoomStep) : nullptr;
    if (s_zoomStep == nullptr || !runtime.replaceFunction(kZoomStep, &zoomStep))
        std::cerr << "[gta_sa:mouselook] no first person: could not wrap 0x226D20" << std::endl;
    if (s_direct)
        std::cerr << "[gta_sa:mouselook] the mouse turns the camera directly (" << ok << "/" << std::size(s_views) << " views)" << std::endl;
}
} // namespace gta_sa_mouselook
