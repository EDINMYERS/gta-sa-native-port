// gta_sa_pcinput.inc - GTA SA PC 1.0 default keyboard/mouse controls for the native PS2 port.
//
// Turns on the runtime's PC key mode (ps2xRuntime runtime/pc_keymap.h, branch gta-sa-pcinput) and publishes the
// game context every frame so one key can mean different PS2 buttons on foot and in a vehicle, exactly like the
// PC game's context-dependent actions (e.g. W = left stick up on foot, Cross/accelerate in a car; Q = previous
// weapon on foot, look left in a car). The gamepad keeps the PS2 layout. Tables and evidence:
// GTA-SAN-ANDREAS/Analysis/pc-keybinds_2026-12-03.md.
//
// On by default. PS2X_GTA_PCKEYS=0 restores the generic one-key-per-PS2-button map (ps2_pad.cpp header).
//
// Hook: wraps CPad::UpdatePads 0x2479A0 (first call of CGame::Process, game thread). The context is computed
// BEFORE calling the original, so the pad read inside it already uses this frame's context. Chain-safe: the
// wrapper calls whatever lookupFunction returned, so gta_sa_wheels may wrap the same address before or after.
//
// Guest addresses (SLUS-20946 v3.00), verified in the PS2 ELF:
//   CWorld::Players 0x70A160, stride 0x1BC, ped pointer at +0 (FindPlayerPed 0x2640A0: lw v0,0(Players+n*0x1BC)).
//   PlayerInFocus u8 gp+0x984 = 0x66C1F4 (lbu a0,0x984(gp) in 0x2640A0 when n < 0).
//   In vehicle: ped+0x4A5 bit 0 (bInVehicle) and ped+0x5CC (m_pVehicle) != 0
//     (FindPlayerVehicle 0x263F40: lbu 0x4A5 / andi 1 / lw 0x5CC).
//   Menu: CTimer::m_UserPause u8 0x66C1BC (gp+0x94C); StartUserPause 0x27B980 is called only by the frontend
//     (0x2337C0, 0x240B24, 0x240F14). m_CodePause 0x66C1C0 (gp+0x950). No player ped = boot/loading = menu.
//   Current weapon: ped+0x758 (s8 active slot), weapons at ped+0x5E0 stride 0x1C, type u32 at +0
//     (same offsets as gta_sa_wheels.inc). Sniper rifle 34 and camera 43 zoom with the wheel while aiming.

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include "runtime/ee_checkpoint_hold.h"

#if __has_include("runtime/pc_keymap.h")
#include "runtime/pc_keymap.h"
#define GTA_PCINPUT_HAVE_KEYMAP 1
#endif
#include "gta_sa_hints.inc" // on-screen hints follow the device in use (turned on in apply() below)
#include "gta_sa_cheats.inc" // cheat words typed on the keyboard, as on the PC (turned on in apply() below)
#include "gta_sa_mouselook.inc" // the mouse turns the camera directly (turned on in apply() below)
#include "gta_sa_clouds.inc" // low clouds along the horizon in every sunny weather (turned on in apply() below)
#include "gta_sa_tour.inc" // PS2X_GTA_TOUR=<stop list>: unattended world tour (ticked in updatePadsWrap)
#include "gta_sa_framerate.inc" // PS2X_GTA_FPS_CAP=<n>: more than 60 frames a second (ticked in updatePadsWrap)
#include "gta_sa_fps.inc" // the frame rate in the corner of the picture (F5; ticked in updatePadsWrap)
#include "gta_sa_mods.inc" // sleep, buy vehicles, weapons on the body, jail, livelier streets, fresher look (F6, F7, F8; ticked in updatePadsWrap)

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
extern std::atomic<int> g_ps2xGameWidescreen, g_ps2xLetterboxRows; // ps2_runtime.cpp
extern uint32_t g_ps2xCondPatchMask;                                // ps2_runtime.cpp, [patches].conditional bits
void gtaSamplerTick(const void *const *functionTable, const uint8_t *rdram); // gta_sa_sampler.cpp (PS2X_EE_SAMPLER=1)

namespace gta_sa_pcinput
{
namespace detail
{
    constexpr uint32_t kUpdatePads = 0x002479A0u;
    constexpr uint32_t kPlayers = 0x0070A160u, kPlayerStride = 0x1BCu;
    constexpr uint32_t kPlayerInFocus = 0x0066C1F4u;
    constexpr uint32_t kUserPause = 0x0066C1BCu, kCodePause = 0x0066C1C0u;
    constexpr uint32_t kCutsceneRunning = 0x0066C7F8u; // CCutsceneMgr::ms_running (u8), see gta_sa_wheels.inc
    constexpr uint32_t kMenuWidescreen = 0x007004EFu;  // FrontEndMenuManager widescreen (u8), menu map + PCSX2 v3.00 patch
    constexpr uint32_t kPedInVehFlag = 0x4A5u, kPedVehicle = 0x5CCu;
    constexpr uint32_t kPedWeapons = 0x5E0u, kWeaponStride = 0x1Cu, kPedActiveSlot = 0x758u;
    constexpr uint32_t kWeaponSniper = 34u, kWeaponCamera = 43u;

    inline bool validPtr(uint32_t p) { return p >= 0x00100000u && p < 0x01FFFFF0u; }
    inline uint8_t rd8(const uint8_t *m, uint32_t a) { return m[a & 0x01FFFFFFu]; }
    inline uint32_t rd32(const uint8_t *m, uint32_t a)
    {
        uint32_t v;
        std::memcpy(&v, m + (a & 0x01FFFFFCu), 4);
        return v;
    }

    enum class Ctx : uint8_t { OnFoot = 1, Vehicle = 2, Menu = 3 }; // same values as ps2x::input::GameContext

    struct Context
    {
        Ctx ctx = Ctx::Menu;
        bool zoomWeapon = false;
    };

    // Pure: reads guest memory only.
    inline Context readContext(const uint8_t *m)
    {
        Context c;
        if (rd8(m, kUserPause) != 0 || rd8(m, kCodePause) != 0)
            return c;
        // 12-10: CCutsceneMgr::ms_running is NOT used here any more. Treating it as "menu" left the context stuck
        // on menu in gameplay after the intro (F did not enter vehicles, clicks punched). Cutscenes are skipped
        // through skipPressedWrap below instead.
        uint32_t n = rd8(m, kPlayerInFocus);
        if (n > 1u)
            n = 0u;
        const uint32_t ped = rd32(m, kPlayers + n * kPlayerStride);
        if (!validPtr(ped))
            return c;
        const bool inVeh = (rd8(m, ped + kPedInVehFlag) & 1u) != 0 && validPtr(rd32(m, ped + kPedVehicle));
        c.ctx = inVeh ? Ctx::Vehicle : Ctx::OnFoot;
        const int slot = static_cast<int8_t>(rd8(m, ped + kPedActiveSlot));
        if (!inVeh && slot >= 0 && slot < 13)
        {
            const uint32_t type = rd32(m, ped + kPedWeapons + static_cast<uint32_t>(slot) * kWeaponStride);
            c.zoomWeapon = type == kWeaponSniper || type == kWeaponCamera;
        }
        return c;
    }

#if defined(GTA_PCINPUT_HAVE_KEYMAP)
#ifndef GTA_TEST_HOOKS
#define GTA_TEST_HOOKS 1 // CMake -DGTA_TEST_HOOKS=OFF (release) compiles the test driver out
#endif
#if GTA_TEST_HOOKS
    // Test driver for story play-throughs (off unless the env vars are set):
    //   PS2X_GTA_STATUS=<file>: every 0.25 s, "ctx x y z fx fy | wp i/n dist" (player, or the player's vehicle).
    //   PS2X_GTA_GOTO=<file>: waypoints "x y [radius]" one per line; re-read when the file changes. While any are
    //   left the left stick steers toward the next one (and Cross: accelerate in a vehicle, sprint on foot).
    //   Entity position: matrix (+0x14) +0x30, else +4; forward = matrix +0x10 (FindPlayerCoors 0x263CF0).
    struct Autopilot
    {
        struct Wp { float x, y, r; bool blip = false; int index = -1; };
        std::string gotoPath, statusPath;
        std::filesystem::file_time_type stamp{};
        std::vector<Wp> wps;
        size_t next = 0;
        std::chrono::steady_clock::time_point lastPoll{}, lastStatus{}, progressT{}, recoverUntil{};
        float progressX = 0, progressY = 0;
        int recoverDir = 1;
        bool active = false;
    };
    inline Autopilot &autopilot()
    {
        static Autopilot a = [] {
            Autopilot x;
            if (const char *e = std::getenv("PS2X_GTA_GOTO")) x.gotoPath = e;
            if (const char *e = std::getenv("PS2X_GTA_STATUS")) x.statusPath = e;
            return x;
        }();
        return a;
    }
    inline float rdf(const uint8_t *m, uint32_t a)
    {
        float v;
        std::memcpy(&v, m + (a & 0x01FFFFFCu), 4);
        return v;
    }

    // Radar blips: CRadar::ms_RadarTrace 0x702A80, 175 x 0x28 (PC layout: +4 entity handle, +8 position,
    // +0x25 bit1 tracking, +0x26 bits 2..5 type: 1 car, 2 char, 3 object, 4 coord, 5 contact point).
    // Pools (CPools::Initialise 0x265F70): ped pool ptr gp+2088 = 0x66C098 (object 0x810 bytes), vehicle pool
    // gp+2092 = 0x66C09C (0xA80); pool = {objects, flags, size}, handle = index << 8 | flags[index] (0x1FFBD0/0x1FFC10).
    struct Blip { int index = -1, type = 0, sprite = 0, raw = 0; float x = 0, y = 0; };
    inline bool poolEntityPos(const uint8_t *m, uint32_t poolPtrAddr, uint32_t stride, uint32_t handle, float &x, float &y)
    {
        const uint32_t pool = rd32(m, poolPtrAddr);
        if (!validPtr(pool)) return false;
        const uint32_t objects = rd32(m, pool), flags = rd32(m, pool + 4u), size = rd32(m, pool + 8u);
        const uint32_t idx = handle >> 8;
        if (!validPtr(objects) || !validPtr(flags) || idx >= size || rd8(m, flags + idx) != (handle & 0xFFu)) return false;
        const uint32_t ent = objects + idx * stride;
        const uint32_t mat = rd32(m, ent + 0x14u);
        if (validPtr(mat)) { x = rdf(m, mat + 0x30u); y = rdf(m, mat + 0x34u); }
        else { x = rdf(m, ent + 4u); y = rdf(m, ent + 8u); }
        return true;
    }
    inline int readBlips(const uint8_t *m, Blip *out, int maxOut)
    {
        int n = 0;
        for (int i = 0; i < 175 && n < maxOut; ++i)
        {
            const uint32_t e = 0x702A80u + static_cast<uint32_t>(i) * 0x28u;
            if (((rd8(m, e + 0x25u) >> 1) & 1u) == 0) continue;
            Blip b;
            b.index = i;
            b.type = (rd8(m, e + 0x26u) >> 2) & 0xF;
            b.sprite = rd8(m, e + 0x24u);
            b.raw = rd8(m, e + 0x25u) | (rd8(m, e + 0x26u) << 8);
            const uint32_t h = rd32(m, e + 4u);
            bool ok = false;
            if (b.type == 1) ok = poolEntityPos(m, 0x66C09Cu, 0xA80u, h, b.x, b.y);
            else if (b.type == 2) ok = poolEntityPos(m, 0x66C098u, 0x810u, h, b.x, b.y);
            else if (b.type == 4 || b.type == 5) { b.x = rdf(m, e + 8u); b.y = rdf(m, e + 12u); ok = true; }
            if (ok) out[n++] = b;
        }
        return n;
    }

    inline void autopilotTick(const uint8_t *m, Ctx ctxNow)
    {
        Autopilot &ap = autopilot();
        if (ap.gotoPath.empty() && ap.statusPath.empty())
            return;
        const auto now = std::chrono::steady_clock::now();
        if (!ap.gotoPath.empty() && now - ap.lastPoll >= std::chrono::milliseconds(100))
        {
            ap.lastPoll = now;
            std::error_code ec;
            const auto st = std::filesystem::last_write_time(ap.gotoPath, ec);
            if (!ec && st != ap.stamp)
            {
                ap.stamp = st;
                ap.wps.clear();
                ap.next = 0;
                if (std::FILE *f = std::fopen(ap.gotoPath.c_str(), "r"))
                {
                    char line[256];
                    while (std::fgets(line, sizeof(line), f))
                    {
                        Autopilot::Wp w{0, 0, 0};
                        if (std::strncmp(line, "BLIP", 4) == 0)
                        {
                            w.blip = true;
                            float r = 0.0f;
                            int idx = -1;
                            const int got = std::sscanf(line + 4, "%d %f", &idx, &r);
                            w.index = got >= 1 ? idx : -1;
                            w.r = got >= 2 ? r : 0.0f;
                            ap.wps.push_back(w);
                            continue;
                        }
                        const int n = std::sscanf(line, "%f %f %f", &w.x, &w.y, &w.r);
                        if (n >= 2)
                        {
                            if (n < 3) w.r = 0.0f;
                            ap.wps.push_back(w);
                        }
                    }
                    std::fclose(f);
                }
                std::fprintf(stderr, "[autopilot] %zu waypoints\n", ap.wps.size());
            }
        }
        uint32_t n = rd8(m, kPlayerInFocus);
        if (n > 1u) n = 0u;
        const uint32_t ped = rd32(m, kPlayers + n * kPlayerStride);
        bool haveEntity = validPtr(ped) && ctxNow != Ctx::Menu;
        uint32_t ent = ped;
        if (haveEntity && ctxNow == Ctx::Vehicle)
            ent = rd32(m, ped + kPedVehicle);
        float x = 0, y = 0, z = 0, fx = 0, fy = 1;
        if (haveEntity && validPtr(ent))
        {
            const uint32_t mat = rd32(m, ent + 0x14u);
            if (validPtr(mat))
            {
                x = rdf(m, mat + 0x30u); y = rdf(m, mat + 0x34u); z = rdf(m, mat + 0x38u);
                fx = rdf(m, mat + 0x10u); fy = rdf(m, mat + 0x14u);
            }
            else
            {
                x = rdf(m, ent + 4u); y = rdf(m, ent + 8u); z = rdf(m, ent + 12u);
                const float h = rdf(m, ent + 0x10u);
                fx = -std::sin(h); fy = std::cos(h);
            }
        }
        else
            haveEntity = false;

        float dist = 0.0f;
        uint16_t buttons = 0;
        uint8_t lx = 128, ly = 128;
        bool drive = false;
        while (haveEntity && ap.next < ap.wps.size())
        {
            Autopilot::Wp w = ap.wps[ap.next];
            if (w.blip)
            {
                // Follow the first entity blip (char/car: Sweet, a target car) if any, else the first coord blip.
                Blip bl[64];
                const int nb = readBlips(m, bl, 64);
                int pick = -1;
                for (int i = 0; i < nb && pick < 0 && w.index >= 0; ++i) if (bl[i].index == w.index) pick = i;
                if (w.index >= 0 && pick < 0) break;
                for (int i = 0; i < nb && pick < 0; ++i) if (bl[i].type == 1 || bl[i].type == 2) pick = i;
                for (int i = 0; i < nb && pick < 0; ++i) if (bl[i].type == 4) pick = i;
                if (pick < 0) break; // no blip: wait
                w.x = bl[pick].x;
                w.y = bl[pick].y;
                if (w.r <= 0.0f) w.r = 0.01f; // follow: never "reached"
                const float fdx = w.x - x, fdy = w.y - y;
                if (bl[pick].type != 4 && fdx * fdx + fdy * fdy < 36.0f) { dist = std::sqrt(fdx * fdx + fdy * fdy); break; } // close behind: coast
            }
            const float dx = w.x - x, dy = w.y - y;
            dist = std::sqrt(dx * dx + dy * dy);
            const float radius = w.r > 0.0f ? w.r : (ctxNow == Ctx::Vehicle ? 6.0f : 1.5f);
            if (dist < radius)
            {
                ++ap.next;
                std::fprintf(stderr, "[autopilot] reached waypoint %zu/%zu\n", ap.next, ap.wps.size());
                continue;
            }
            const float fl = std::sqrt(fx * fx + fy * fy);
            const float hx = fl > 0 ? fx / fl : 0, hy = fl > 0 ? fy / fl : 1;
            const float tx = dx / dist, ty = dy / dist;
            const float err = std::atan2(hx * ty - hy * tx, hx * tx + hy * ty); // > 0: target to the left
            const float steer = std::fmax(-1.0f, std::fmin(1.0f, err * 2.0f));
            lx = static_cast<uint8_t>(std::lround(128.0f - steer * 127.0f));
            // Stuck: less than 0.6 m in 1.5 s while driving -> 1.2 s of recovery (reverse in a vehicle with the
            // opposite steer; on foot jump/climb while turning away).
            if (now - ap.progressT >= std::chrono::milliseconds(1500))
            {
                const float mx = x - ap.progressX, my = y - ap.progressY;
                if (ap.active && mx * mx + my * my < 0.36f && now >= ap.recoverUntil)
                {
                    ap.recoverUntil = now + std::chrono::milliseconds(1200);
                    ap.recoverDir = err > 0 ? -1 : 1;
                    std::fprintf(stderr, "[autopilot] stuck at %.1f %.1f, recovering\n", x, y);
                }
                ap.progressT = now;
                ap.progressX = x;
                ap.progressY = y;
            }
            ap.active = true;
            if (now < ap.recoverUntil)
            {
                if (ctxNow == Ctx::Vehicle)
                {
                    buttons |= ps2x::input::btn::Square;
                    lx = static_cast<uint8_t>(128 + ap.recoverDir * 127);
                }
                else
                {
                    buttons |= ps2x::input::btn::Square;
                    lx = static_cast<uint8_t>(128 - ap.recoverDir * 127);
                    ly = 0;
                }
            }
            else if (ctxNow == Ctx::Vehicle)
            {
                // Accelerate; ease off for sharp turns at short range so the turn radius fits.
                if (std::fabs(err) < 1.2f || dist > 25.0f)
                    buttons |= ps2x::input::btn::Cross;
            }
            else
            {
                // On foot the stick is camera-relative; the camera trails the player, so aim the stick at the
                // target's direction relative to the player's heading (full deflection).
                const float r = -std::sin(err), fw = std::cos(err);
                const float k = 1.0f / std::fmax(std::fabs(r), std::fabs(fw));
                lx = static_cast<uint8_t>(std::lround(128.0f + r * k * 127.0f));
                ly = static_cast<uint8_t>(std::lround(128.0f - fw * k * 127.0f));
                if (dist > 6.0f)
                    buttons |= ps2x::input::btn::Cross;
            }
            drive = true;
            break;
        }
        if (!drive)
            ap.active = false;
        ps2x::input::setAutopilotPad(drive, buttons, lx, ly);

        if (!ap.statusPath.empty() && now - ap.lastStatus >= std::chrono::milliseconds(250))
        {
            ap.lastStatus = now;
            const std::string tmp = ap.statusPath + ".tmp";
            if (std::FILE *f = std::fopen(tmp.c_str(), "w"))
            {
                std::fprintf(f, "%s %.1f %.1f %.1f %.2f %.2f | wp %zu/%zu dist %.1f\n",
                             ctxNow == Ctx::Vehicle ? "vehicle" : ctxNow == Ctx::OnFoot ? "foot" : "menu",
                             x, y, z, fx, fy, ap.next, ap.wps.size(), dist);
                Blip bl[64];
                const int nb = readBlips(m, bl, 64);
                for (int i = 0; i < nb; ++i)
                    std::fprintf(f, "blip %d type %d sprite %d raw %04x %.1f %.1f dist %.0f\n", bl[i].index, bl[i].type, bl[i].sprite, bl[i].raw, bl[i].x, bl[i].y,
                                 std::sqrt((bl[i].x - x) * (bl[i].x - x) + (bl[i].y - y) * (bl[i].y - y)));
                std::fclose(f);
                std::error_code ec;
                std::filesystem::rename(tmp, ap.statusPath, ec);
            }
        }
    }

#endif // GTA_TEST_HOOKS
    PS2Runtime::RecompiledFunction s_origUpdatePads = nullptr;
    Ctx s_lastLogged = static_cast<Ctx>(0);
    bool s_log = false;

    // The sniper scope in 16:9: four quarters of 105 x 105 around 320,224 (0x2AB2B0 ff.) between black bars that end at 110
    // and start at 530 (0x247204, 0x24722C). The patch leaves them alone, so the scope was an oval. Here 3/4 of the width, and
    // the bars reach up to it. PS2X_GTA_WIDESCREEN_SCOPE=0: as before.
    PS2Runtime::RecompiledFunction s_origScopeQuarter = nullptr, s_origScopeBar = nullptr;
    void scopeQuarterWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t from = getRegU32(ctx, 31);
        if ((from == 0x2AB2B8u || from == 0x2AB304u || from == 0x2AB350u || from == 0x2AB38Cu) && (g_ps2xCondPatchMask & 1u) != 0u &&
            ctx->f[15] == 105.0f && ctx->f[16] == 105.0f)
        {
            ctx->f[12] = 320.0f + (ctx->f[12] - 320.0f) * 0.75f;
            ctx->f[15] *= 0.75f;
        }
        s_origScopeQuarter(rdram, ctx, rt);
    }
    void scopeBarWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t from = getRegU32(ctx, 31), rect = getRegU32(ctx, 4); // left, bottom, right, top
        if ((from == 0x24720Cu || from == 0x247234u) && (g_ps2xCondPatchMask & 1u) != 0u && rect < PS2_RAM_SIZE - 16u)
        {
            const float edge = from == 0x24720Cu ? 320.0f - 210.0f * 0.75f : 320.0f + 210.0f * 0.75f;
            std::memcpy(rdram + rect + (from == 0x24720Cu ? 8u : 0u), &edge, sizeof(edge));
        }
        s_origScopeBar(rdram, ctx, rt);
    }

#if defined(PS2X_PC_KEYMAP_HAS_SKIP_KEY)
    // Cutscene skip. The game has one test for it, 0x304990: Cross down in this frame and up in the last one (pad 0
    // +0x20 / +0x48). It is called only while a scene can be skipped: by the cutscene manager (CUTSCENE overlay
    // 0x8909F8), by scripts with a skip address (0x1FA798) and by the script command (0x524D90). Space is Cross only
    // on foot; in a vehicle it is R1 (handbrake), and Enter is Triangle in both, so a scene that starts with CJ in a
    // vehicle could not be skipped with either key. Here Enter, Num Enter and Space count as well, in every context.
    constexpr uint32_t kSkipPressed = 0x00304990u;
    PS2Runtime::RecompiledFunction s_origSkipPressed = nullptr;
    void skipPressedWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const gta_sa_frontend::CallFrame frame(ctx);
        {
            const ps2x_checkpoint::Hold hold;
            s_origSkipPressed(rdram, ctx, rt);
        }
        if (frame.returned(ctx) && getRegU32(ctx, 2) == 0u && ps2x::input::skipKeyJustPressed())
        {
            gta_sa_frontend::setReg32(ctx, 2, 1u);
            std::cout << "[gta_sa:pcinput] scene skipped with the keyboard" << std::endl;
        }
    }
#endif

    void updatePadsWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        gtaSamplerTick(reinterpret_cast<const void *const *>(g_ps2RecompiledFunctionTable), rdram);
        // Display menu "Widescreen" (CMenuManager +0x4F, 0x7004EF): the window follows it (16:9 / 4:3).
        // PS2X_GTA_WIDESCREEN=1 keeps it on (like the PCSX2 v3.00 widescreen patch), =0 keeps it off.
        static const int s_force = []() { const char *e = std::getenv("PS2X_GTA_WIDESCREEN"); return e && *e ? (e[0] == '0' ? 0 : 1) : -1; }();
        if (s_force >= 0)
            rdram[kMenuWidescreen] = static_cast<uint8_t>(s_force);
        // Frame Rate above 30 (Display menu, gta_sa_pcmenu.inc; PS2X_GTA_60FPS=1 starts with 60): the PCSX2 "60 FPS"
        // patch (someother1ne). The VSync handler (0x34D728) lets a game frame through every N vblanks, N = the byte at
        // 0x66804C (gp-0x3824): 2 caps the game at 30 fps, 1 at 60.
        // Like the pnach, only the stock value 2 is changed, every frame (the game rewrites it), cutscenes included.
        // Frame Rate 30 again: a 1 written here goes back to 2 (only our own write is undone).
        // Cutscenes run by time, not by frames: the opening scenes last the same at 30 and at 60 (12-24).
        static bool s_fps60Set = false;
        if (gta_sa_pcmenu::g_frameLimiter.load(std::memory_order_relaxed) == 0)
        {
            if (rdram[0x66804Cu] == 2u)
            {
                rdram[0x66804Cu] = 1u;
                s_fps60Set = true;
            }
        }
        else if (s_fps60Set)
        {
            if (rdram[0x66804Cu] == 1u)
                rdram[0x66804Cu] = 2u;
            s_fps60Set = false;
        }
        gta_sa_framerate::tick(rdram);
        gta_sa_fps::tick(rdram, gta_sa_framerate::highestRate());
        // PS2X_GTA_NO_GHOSTING=1: the PCSX2 "Remove Ghosting Effects" patch (Silent, PeterDelta; SLUS-20946 2C6BE434).
        // Once: CPostEffects::m_bSeamRemover (0x668C5C, u8) and m_RadiosityFilterPasses (0x668CE4) = 0. Every frame
        // (the init overlay reads them from stream.ini): m_colour{Left,Right}UOffset, m_colour{Top,Bottom}VOffset = 0.
        static const bool s_noGhosting = []() { const char *e = std::getenv("PS2X_GTA_NO_GHOSTING"); return e && e[0] == '1'; }();
        if (s_noGhosting)
        {
            static bool s_once = false;
            if (!s_once)
            {
                rdram[0x668C5Cu] = 0u;
                std::memset(rdram + 0x668CE4u, 0, 4u);
                s_once = true;
            }
            std::memset(rdram + 0x668D28u, 0, 16u);
        }
        // Which flag marks cutscenes (for 60 fps that keeps them at 30): log every change of CCutsceneMgr::ms_running and
        // of the cinematic bars (TheCamera.m_bWideScreenOn 0x6FF0CD, used by the wheels' lockouts). A few lines per run.
        {
            static int s_lastCut = -1, s_lastBars = -1;
            const int cut = rd8(rdram, kCutsceneRunning) != 0u ? 1 : 0;
            const int bars = rd8(rdram, 0x006FF0CDu) != 0u ? 1 : 0;
            if (cut != s_lastCut || bars != s_lastBars)
            {
                static const auto s_start = std::chrono::steady_clock::now();
                std::cerr << "[gta_sa:cutscene] ms_running=" << cut << " widescreen_bars=" << bars << " at "
                          << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s_start).count()
                          << " ms" << std::endl;
                s_lastCut = cut;
                s_lastBars = bars;
            }
        }
        g_ps2xLetterboxRows.store(44, std::memory_order_relaxed); // SA widescreen bars: rows 0-43 and 404-447
        g_ps2xGameWidescreen.store(rd8(rdram, kMenuWidescreen) != 0 ? 1 : 0, std::memory_order_relaxed);
        // Widescreen HUD (PCSX2 "Widescreen 16:9", PeterDelta et al.) follows the game's own Widescreen option:
        // its 60 code patches are compiled in both versions (Builds\config\widescreen.conditional.toml, mask bit 0)
        // and its HUD width floats are written here (originals restored when the option is off).
        // PS2X_GTA_WIDESCREEN_HUD=0 keeps the stock (stretched) HUD in widescreen.
        {
            struct WsData
            {
                uint32_t addr, bytes, value;
            };
            static const WsData kWsData[] = {
#include "gta_sa_widescreen_data.inc"
            };
            constexpr size_t kWsCount = sizeof(kWsData) / sizeof(kWsData[0]);
            static uint32_t s_wsOrig[kWsCount] = {};
            static bool s_wsSaved = false;
            static const bool s_wsHud = []() { const char *e = std::getenv("PS2X_GTA_WIDESCREEN_HUD"); return !(e && e[0] == '0'); }();
            if (!s_wsSaved)
            {
                for (size_t i = 0; i < kWsCount; ++i)
                    std::memcpy(&s_wsOrig[i], rdram + kWsData[i].addr, kWsData[i].bytes);
                s_wsSaved = true;
            }
            const bool ws = s_wsHud && rd8(rdram, kMenuWidescreen) != 0;
            g_ps2xCondPatchMask = ws ? (g_ps2xCondPatchMask | 1u) : (g_ps2xCondPatchMask & ~1u);
            for (size_t i = 0; i < kWsCount; ++i)
            {
                if (kWsData[i].addr == kMenuWidescreen)
                    continue; // the option itself: the player's menu choice (or PS2X_GTA_WIDESCREEN above)
                std::memcpy(rdram + kWsData[i].addr, ws ? &kWsData[i].value : &s_wsOrig[i], kWsData[i].bytes);
            }
            // The patch draws a full-height anamorphic 16:9 frame (no letterbox bars): show all of it.
            if (ws)
                g_ps2xLetterboxRows.store(0, std::memory_order_relaxed);
        }
        const Context c = readContext(rdram);
        if (c.ctx != Ctx::Menu)
            gta_sa_pcmenu::restoreGameFields(rdram); // once: no menu was drawn before gameplay (no save to load)
        ps2x::input::publishGameContext(static_cast<ps2x::input::GameContext>(c.ctx), c.zoomWeapon);
#if GTA_TEST_HOOKS
        autopilotTick(rdram, c.ctx);
#endif
        gta_sa_mods::tick(rdram, c.ctx == Ctx::OnFoot, c.ctx == Ctx::Vehicle);
        gta_sa_tour::tick(rdram, rt, c.ctx == Ctx::OnFoot); // nothing unless PS2X_GTA_TOUR is set
        if (s_log && c.ctx != s_lastLogged)
        {
            s_lastLogged = c.ctx;
            std::cerr << "[gta_sa:pcinput] context "
                      << (c.ctx == Ctx::Vehicle ? "vehicle" : c.ctx == Ctx::OnFoot ? "on-foot" : "menu")
                      << " (userPause=" << int(rd8(rdram, kUserPause)) << " codePause=" << int(rd8(rdram, kCodePause))
                      << " cutscene=" << int(rd8(rdram, kCutsceneRunning)) << ")" << std::endl;
        }
        const uint32_t ra = getRegU32(ctx, 31), sp = getRegU32(ctx, 29);
        {
            const ps2x_checkpoint::Hold hold; // as in gta_sa_wheels.inc: the game must not go on in between
            s_origUpdatePads(rdram, ctx, rt);
        }
        if (ctx->pc == ra && getRegU32(ctx, 29) == sp)
            gta_sa_mods::afterPads(rdram); // before the wheels look: PS button + something is not for the game
    }
#endif
} // namespace detail

inline void apply(PS2Runtime &runtime)
{
    const char *env = std::getenv("PS2X_GTA_PCKEYS");
    if (env != nullptr && env[0] == '0')
    {
        std::cerr << "[gta_sa:pcinput] PS2X_GTA_PCKEYS=0: generic keyboard map" << std::endl;
        return;
    }
#if defined(GTA_PCINPUT_HAVE_KEYMAP)
    using namespace detail;
    const char *logEnv = std::getenv("PS2X_GTA_PCKEYS_LOG");
    s_log = logEnv != nullptr && logEnv[0] == '1';
    s_origUpdatePads = runtime.lookupFunction(kUpdatePads);
    const bool ok = s_origUpdatePads != nullptr && runtime.replaceFunction(kUpdatePads, &updatePadsWrap);
    if (ok)
    {
        ps2x::input::setPcKeysEnabled(true); // only with a context source: otherwise keep the generic map
        gta_sa_framerate::apply(runtime);
        gta_sa_hints::apply(runtime);
        gta_sa_cheats::apply(runtime);
        gta_sa_mods::apply(runtime);
        gta_sa_mouselook::apply(runtime);
        gta_sa_clouds::apply(runtime);
        if (const char *e = std::getenv("PS2X_GTA_WIDESCREEN_SCOPE"); e == nullptr || *e != '0')
        {
            s_origScopeQuarter = runtime.lookupFunction(0x0011DA20u);
            s_origScopeBar = runtime.lookupFunction(0x002B21A0u);
            if (s_origScopeQuarter == nullptr || s_origScopeBar == nullptr || !runtime.replaceFunction(0x0011DA20u, &scopeQuarterWrap) ||
                !runtime.replaceFunction(0x002B21A0u, &scopeBarWrap))
                std::cerr << "[gta_sa:pcinput] could not wrap 0x11DA20 or 0x2B21A0: the sniper scope stays oval in 16:9" << std::endl;
        }
#if defined(PS2X_PC_KEYMAP_HAS_SKIP_KEY)
        s_origSkipPressed = runtime.hasFunction(kSkipPressed) ? runtime.lookupFunction(kSkipPressed) : nullptr;
        if (s_origSkipPressed == nullptr || !runtime.replaceFunction(kSkipPressed, &skipPressedWrap))
            std::cerr << "[gta_sa:pcinput] could not wrap the cutscene skip test 0x304990: Space skips on foot only" << std::endl;
#endif
    }
    std::cerr << "[gta_sa:pcinput] " << (ok ? "PC default keybinds on (context hook CPad::UpdatePads 0x2479A0)"
                                            : "FAILED to hook CPad::UpdatePads 0x2479A0; generic keyboard map")
              << std::endl;
#else
    (void)runtime;
    std::cerr << "[gta_sa:pcinput] runtime has no runtime/pc_keymap.h (merge gta-sa-pcinput); generic keyboard map"
              << std::endl;
#endif
}
} // namespace gta_sa_pcinput
