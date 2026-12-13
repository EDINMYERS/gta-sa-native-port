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

#if __has_include("runtime/pc_keymap.h")
#include "runtime/pc_keymap.h"
#define GTA_PCINPUT_HAVE_KEYMAP 1
#endif

#include <atomic>
extern std::atomic<int> g_ps2xGameWidescreen, g_ps2xLetterboxRows; // ps2_runtime.cpp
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
        // with Space (= Cross on foot) without it.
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
    PS2Runtime::RecompiledFunction s_origUpdatePads = nullptr;
    Ctx s_lastLogged = static_cast<Ctx>(0);
    bool s_log = false;

    void updatePadsWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        gtaSamplerTick(reinterpret_cast<const void *const *>(g_ps2RecompiledFunctionTable), rdram);
        // Display menu "Widescreen" (CMenuManager +0x4F, 0x7004EF): the window follows it (16:9 / 4:3).
        // PS2X_GTA_WIDESCREEN=1 keeps it on (like the PCSX2 v3.00 widescreen patch), =0 keeps it off.
        static const int s_force = []() { const char *e = std::getenv("PS2X_GTA_WIDESCREEN"); return e && *e ? (e[0] == '0' ? 0 : 1) : -1; }();
        if (s_force >= 0)
            rdram[kMenuWidescreen] = static_cast<uint8_t>(s_force);
        g_ps2xLetterboxRows.store(44, std::memory_order_relaxed); // SA widescreen bars: rows 0-43 and 404-447
        g_ps2xGameWidescreen.store(rd8(rdram, kMenuWidescreen) != 0 ? 1 : 0, std::memory_order_relaxed);
        const Context c = readContext(rdram);
        ps2x::input::publishGameContext(static_cast<ps2x::input::GameContext>(c.ctx), c.zoomWeapon);
        if (s_log && c.ctx != s_lastLogged)
        {
            s_lastLogged = c.ctx;
            std::cerr << "[gta_sa:pcinput] context "
                      << (c.ctx == Ctx::Vehicle ? "vehicle" : c.ctx == Ctx::OnFoot ? "on-foot" : "menu")
                      << " (userPause=" << int(rd8(rdram, kUserPause)) << " codePause=" << int(rd8(rdram, kCodePause))
                      << " cutscene=" << int(rd8(rdram, kCutsceneRunning)) << ")" << std::endl;
        }
        s_origUpdatePads(rdram, ctx, rt);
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
        ps2x::input::setPcKeysEnabled(true); // only with a context source: otherwise keep the generic map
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
