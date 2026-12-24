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
            // Mouse up looks up (the right stick is the other way round: stick up looks down). F3, InvertMouseY and the
            // game's own option each turn it over.
            dv = (m[kInvertLookY] != 0 ? dy : -dy) * scale * kVerticalRatio;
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

    template <int I>
    void wrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t cam = getRegU32(ctx, 4), target = getRegU32(ctx, 5);
        if (ctx->pc == s_views[I].pc && validPtr(cam) && validPtr(target))
            look(rdram, cam & 0x01FFFFFFu, target & 0x01FFFFFFu, s_views[I]);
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
    if (s_direct)
        std::cerr << "[gta_sa:mouselook] the mouse turns the camera directly (" << ok << "/" << std::size(s_views) << " views)" << std::endl;
}
} // namespace gta_sa_mouselook
