// Hand-written (not generated): GTA San Andreas (SLUS-20946 v3.00) PC-style frontend changes.
// Included by generated/gta_sa_override.cpp; call gta_sa_frontend::apply(runtime) AFTER
// registerOverlayTable(7u, g_ovl_MC, ...) (this file re-registers overlay 7 with one wrapped entry).
//
// What it does (PS2X_GTA_PS2_FRONTEND=1 turns all of it off and keeps the original PS2 frontend):
//   1. Memory card: TheMemoryCard poll/populate (MC overlay 0x893180) always reports "card OK" (0x1B), so
//      the no-card (33-36, 49-51), unformatted/format (25-29) and insufficient-space (30/31) screens are
//      never entered. Saves/loads/deletes still run the game's own code against the emulated mc0 (slot 1).
//   2. Screen position: the Display entry FED_POS is removed from the table and the GS DISPLAY offset
//      writer 0x512950 always gets (0,0).
//   3. Exit Game: a "Quit Game" (FEP_QUI) entry is added to page 1 "Game" (shared by the boot menu and the
//      pause menu). It opens a Yes/No confirm page; Yes calls PS2Runtime::requestStop() (same clean
//      shutdown path as closing the window).
//   4. PC Display options and the quit question: gta_sa_pcmenu.inc, included at the end of this file; apply()
//      below turns it on last, after the table patches it builds on.
//
// Evidence: Documentation\ps2-frontend-menu-map_2026-11-29.md, re-checked read-only in Ghidra
// (GTA_SA_SLUS20946, -readOnly -noanalysis, DecompileList.java) on 2026-12-02:
//   - Screen table 0x601CC0, 0xE0 per page: name[8], then 12 x 18-byte entries:
//     +0 action, +1 key[8], +9 type, +0xA target page, +0xC x(s16), +0xE y(s16), +0x10 align.
//     0x23A0B0 reads the action at 0x601CC8 + page*0xE0 + sel*0x12 (page = FEM+0x171, sel = FEM+0x60).
//     The first entry with action 0 ends the list (0x23E4A0 counts until action 0, skipping 1 and 3).
//   - 0x23E4A0 caches the selectable count for the last page in gp-0x5590 = 0x6662E0; -1 drops the cache.
//   - 0x23A0B0 select dispatch: actions 4/5/6 -> SwitchToNewScreen(target) (0x23B810). Actions 0x3A/0x3B
//     match no case (all compares fall through to LAB_0023aa30), so they are harmless no-ops in the game.
//   - FUN_00893180(MC=0x83E200, slot): first sets all 8 slot states 0x83DEF0[] = 1 (empty) and clears
//     names 0x83DF10 / dates 0x83E0E0, then GetInfo (0x890250), chdir, getdir; returns MCERR (MC+0xC88 =
//     0x83EE88) as a byte. 0x1B = OK. Callers: card watchers 0x23FE10/0x23FEA0 (status 0 -> pages 33-36,
//     1 -> 25, 0xF -> 31, 8/0x18 -> 30), frontend open 0x233620, 0x23D1C0 cases 14/15/40-42, 0x23A0B0 (0x20).
//   - FUN_00512950(dx, dy): ORs (dx + gp+0x167C) and (dy + gp+0x1680) into 8 GS DISPLAY shadows;
//     only caller 0x2412E0 (from 0x3C7140 after a load and from the page-4 position editor).
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <vector>
#include "runtime/ee_checkpoint_hold.h"

extern const PS2Runtime::OverlayFunctionEntry g_ovl_MC[];
extern const std::size_t g_ovl_MC_count;

namespace gta_sa_pcmenu
{
    void keepMenuSettings(uint8_t *rdram, uint32_t block);
    void apply(PS2Runtime &runtime); // gta_sa_pcmenu.inc (included at the end of this file)
}

namespace gta_sa_frontend
{
    // ---- guest addresses (main .data / MC overlay object) ----
    constexpr uint32_t kTable = 0x00601CC0u;      // screen table
    constexpr uint32_t kPageSize = 0xE0u;
    constexpr uint32_t kEntrySize = 0x12u;
    constexpr uint32_t kCountCachePage = 0x006662E0u; // gp-0x5590, last page counted by 0x23E4A0
    constexpr uint32_t kFem = 0x007004A0u;        // FrontEndMenuManager
    constexpr uint32_t kFemPage = 0x171u, kFemSel = 0x60u, kFemPosEdit = 0x176u;
    constexpr uint32_t kFemPosX = 0x0070059Cu, kFemPosY = 0x007005A0u; // FEM+0xFC / +0x100
    constexpr uint32_t kMcObject = 0x0083E200u, kMcErr = 0x0083EE88u;   // TheMemoryCard, MC+0xC88
    constexpr int32_t kMcOk = 0x1B;

    constexpr uint32_t kPageGame = 1u;            // FEH_LOA: Load / New / Delete (boot + pause)
    constexpr uint32_t kPageDisplay = 4u;         // FEH_DIS
    constexpr uint32_t kPageNewGameConfirm = 7u;  // FES_NGA: FESZ_QR / No / Yes (layout template)
    constexpr uint32_t kPageConfirm = 31u;        // SLONDR "insufficient space" page, unreachable once the
                                                  // card always reports OK; reused as the quit confirm
    constexpr uint8_t kActGoTo = 6u;              // 0x23A0B0: go to target
    constexpr uint8_t kActQuitConfirmed = 0x3Bu;  // unused id, no case in 0x23A0B0 / 0x23B400

    inline uint32_t entryAddr(uint32_t page, uint32_t entry) { return kTable + page * kPageSize + 8u + entry * kEntrySize; }
    inline uint8_t *ram(uint8_t *rdram, uint32_t a) { return rdram + (a & 0x01FFFFFFu); }
    inline uint32_t rd32(uint8_t *rdram, uint32_t a) { uint32_t v; std::memcpy(&v, ram(rdram, a), 4); return v; }
    inline void wr32(uint8_t *rdram, uint32_t a, uint32_t v) { std::memcpy(ram(rdram, a), &v, 4); }
    inline bool keyIs(uint8_t *rdram, uint32_t a, const char *key)
    {
        char k[9] = {};
        std::memcpy(k, ram(rdram, a), 8);
        return std::strcmp(k, key) == 0;
    }
    inline void setKey(uint8_t *rdram, uint32_t a, const char *key)
    {
        char k[8] = {};
        std::strncpy(k, key, 7);
        std::memcpy(ram(rdram, a), k, 8);
    }
    inline void setReg32(R5900Context *ctx, int reg, uint32_t value)
    {
        if (reg > 0 && reg < 32)
            ctx->r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(value)));
    }
    // A wrapped recompiled function may leave early (dispatchGuestBranch == false: stop/unwind) and be
    // resumed later at a mid-function pc through its chunk alias, not through the wrapper. Only post-process
    // when it really returned: pc == the caller's ra and sp back to its entry value.
    struct CallFrame
    {
        uint32_t ra, sp;
        explicit CallFrame(R5900Context *ctx) : ra(getRegU32(ctx, 31)), sp(getRegU32(ctx, 29)) {}
        bool returned(R5900Context *ctx) const { return ctx->pc == ra && getRegU32(ctx, 29) == sp; }
    };

    // ------------------------------------------------------------------------------------------------
    // Table patches (guest .data; the game itself rewrites this table in SetMessageScreen 0x239E60, but
    // only template pages 21/22/37). Each patch checks the original v3.00 bytes first and is idempotent.
    // ------------------------------------------------------------------------------------------------
    static bool s_posDone = false, s_exitDone = false, s_posBad = false, s_exitBad = false;

    // (2) Hide "Screen Position": page 4 entry 5 (action byte 0x6020A2 = 0x25, key FED_POS) is the last
    // entry, so action 0 there ends the list (map section 4).
    bool patchScreenPosition(uint8_t *rdram)
    {
        const uint32_t e = entryAddr(kPageDisplay, 5u); // 0x6020A2
        if (ram(rdram, e)[0] == 0u && keyIs(rdram, e + 1u, "FED_POS"))
            return true; // already hidden
        if (!keyIs(rdram, kTable + kPageDisplay * kPageSize, "FEH_DIS") || ram(rdram, e)[0] != 0x25u ||
            !keyIs(rdram, e + 1u, "FED_POS") || ram(rdram, entryAddr(kPageDisplay, 6u))[0] != 0u)
            return false;
        ram(rdram, e)[0] = 0u;
        ram(rdram, kFem + kFemPosEdit)[0] = 0u; // leave the position edit mode if it was on
        return true;
    }

    // (3) Exit Game: page 1 entry 3 (0x601DDE, all zero in the ELF) = 6:'FEP_QUI'->31 (align 1 like the
    // other page-1 entries, x/y 0 = continue the list). Page 31 becomes the confirm:
    //   title FEP_QUI ("Quit Game"); entry 0 = page 7's "No" (5:FEM_NO->1, x320 y215 align 3);
    //   entry 1 = page 7's "Yes" with action 0x3B, target 31 (x320 y240 align 3); entry 2.. = end.
    // No body line: the PS2 AMERICAN.GXT has no quit-confirm text (FEQ_SRE/FET_QG absent; MAIN table
    // searched for quit/exit/sure). The cursor starts on "No" because entry 0 is not a header (action 3).
    bool patchExitGame(uint8_t *rdram)
    {
        const uint32_t exitEntry = entryAddr(kPageGame, 3u);   // 0x601DDE
        const uint32_t confPage = kTable + kPageConfirm * kPageSize; // 0x6037E0
        if (ram(rdram, exitEntry)[0] == kActGoTo && keyIs(rdram, exitEntry + 1u, "FEP_QUI") &&
            keyIs(rdram, confPage, "FEP_QUI") && ram(rdram, entryAddr(kPageConfirm, 1u))[0] == kActQuitConfirmed)
            return true; // already patched

        const uint32_t no = entryAddr(kPageNewGameConfirm, 1u), yes = entryAddr(kPageNewGameConfirm, 2u);
        bool exitFree = true;
        for (uint32_t i = 0; i < 2u * kEntrySize; ++i) // entries 3 and 4 of page 1 must be empty
            exitFree = exitFree && ram(rdram, exitEntry)[i] == 0u;
        if (!keyIs(rdram, kTable + kPageGame * kPageSize, "FEH_LOA") || !keyIs(rdram, entryAddr(kPageGame, 2u) + 1u, "FES_DEL") ||
            !exitFree || !keyIs(rdram, confPage, "FET_SG") || ram(rdram, entryAddr(kPageConfirm, 0u))[0] != 3u ||
            !keyIs(rdram, entryAddr(kPageConfirm, 0u) + 1u, "SLONDR") || ram(rdram, no)[0] != 5u ||
            !keyIs(rdram, no + 1u, "FEM_NO") || !keyIs(rdram, yes + 1u, "FEM_YES"))
            return false;

        uint8_t *x = ram(rdram, exitEntry);
        std::memset(x, 0, kEntrySize);
        x[0] = kActGoTo;
        setKey(rdram, exitEntry + 1u, "FEP_QUI");
        x[0xA] = static_cast<uint8_t>(kPageConfirm);
        x[0x10] = 1u;

        setKey(rdram, confPage, "FEP_QUI");
        std::memset(ram(rdram, entryAddr(kPageConfirm, 0u)), 0, 12u * kEntrySize);
        std::memcpy(ram(rdram, entryAddr(kPageConfirm, 0u)), ram(rdram, no), kEntrySize);   // 5:FEM_NO->1
        uint8_t *y = ram(rdram, entryAddr(kPageConfirm, 1u));
        std::memcpy(y, ram(rdram, yes), kEntrySize);
        y[0] = kActQuitConfirmed;
        y[0xA] = static_cast<uint8_t>(kPageConfirm);
        return true;
    }

    void ensurePatched(uint8_t *rdram)
    {
        if ((s_posDone || s_posBad) && (s_exitDone || s_exitBad))
            return;
        if (!keyIs(rdram, kTable, "FEP_STA"))
            return; // table not loaded yet (page 0 title): retry later, do not give up
        bool changed = false;
        if (!s_posDone && !s_posBad)
        {
            s_posDone = patchScreenPosition(rdram);
            changed |= s_posDone;
            if (!s_posDone)
            {
                s_posBad = true;
                std::cerr << "[gta_sa:frontend] screen table page 4 does not match v3.00; Screen Position left visible" << std::endl;
            }
        }
        if (!s_exitDone && !s_exitBad)
        {
            s_exitDone = patchExitGame(rdram);
            changed |= s_exitDone;
            if (!s_exitDone)
            {
                s_exitBad = true;
                std::cerr << "[gta_sa:frontend] screen table pages 1/7/31 do not match v3.00; Exit Game not added" << std::endl;
            }
        }
        if (changed)
        {
            wr32(rdram, kCountCachePage, 0xFFFFFFFFu); // force 0x23E4A0 to recount the current page
            std::cout << "[gta_sa:frontend] menu table patched (screen position hidden=" << s_posDone
                      << ", exit game=" << s_exitDone << ")" << std::endl;
        }
    }

    // ------------------------------------------------------------------------------------------------
    // Function wrappers
    // ------------------------------------------------------------------------------------------------
    static PS2Runtime::RecompiledFunction s_processInput = nullptr; // 0x23A0B0
    static PS2Runtime::RecompiledFunction s_frontendOpen = nullptr; // 0x233620
    static PS2Runtime::RecompiledFunction s_setDisplayPos = nullptr; // 0x512950
    static PS2Runtime::RecompiledFunction s_mcPoll = nullptr;        // MC 0x893180
    static std::vector<PS2Runtime::OverlayFunctionEntry> s_mcTable;

    // 0x23A0B0 CMenuManager::ProcessUserInput(this, down, up, select, ?, leftRight).
    // Select on the confirm page's "Yes" (action 0x3B) asks the host to quit. Checked after the call so the
    // game's own up/down handling (done first in the same call) picks the entry, as for every other action.
    void processInputWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        ensurePatched(rdram);
        const uint32_t fem = getRegU32(ctx, 4);
        const bool select = getRegU32(ctx, 7) != 0u;
        const int8_t pageBefore = static_cast<int8_t>(ram(rdram, fem + kFemPage)[0]);
        const CallFrame frame(ctx);
        {
            const ps2x_checkpoint::Hold hold; // or "Yes" on Exit Game could be missed
            s_processInput(rdram, ctx, rt);
        }
        if (!select || fem != kFem || !frame.returned(ctx) || !s_exitDone)
            return;
        const int8_t page = static_cast<int8_t>(ram(rdram, fem + kFemPage)[0]);
        const int32_t sel = static_cast<int32_t>(rd32(rdram, fem + kFemSel));
        if (page != pageBefore || page != static_cast<int8_t>(kPageConfirm) || sel < 0 || sel > 11)
            return;
        if (ram(rdram, entryAddr(kPageConfirm, static_cast<uint32_t>(sel)))[0] == kActQuitConfirmed)
        {
            std::cout << "[gta_sa:frontend] Exit Game confirmed: requesting runtime stop" << std::endl;
            rt->requestStop(); // same path as closing the window (ps2_runtime.cpp run loop)
        }
    }

    // 0x233620: frontend open/init (resets page/selection, polls the card). Patch before the first frame.
    void frontendOpenWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        ensurePatched(rdram);
        s_frontendOpen(rdram, ctx, rt);
    }

    // 0x2412E0(menu, dx, dy), the only way to 0x512950(dx, dy): always centre the picture (offset 0,0 on top of the game's base
    // gp+0x167C/0x1680). It ends in a tail jump, which the generated code makes a direct C++ call, so a wrapper on 0x512950 never ran.
    // The stored FEM X/Y are zeroed too (they are saved in save games); -9999 is the "never set" sentinel
    // tested by 0x3C7140 and is kept.
    void setDisplayPosWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        for (uint32_t a : {kFemPosX, kFemPosY})
        {
            const int32_t v = static_cast<int32_t>(rd32(rdram, a));
            if (v != 0 && v != -9999)
                wr32(rdram, a, 0u);
        }
        setReg32(ctx, 5, 0u);
        setReg32(ctx, 6, 0u);
        s_setDisplayPos(rdram, ctx, rt);
    }

    // MC 0x894C50(block, ...): puts a loaded save's first block into the game, its old Display settings included.
    static PS2Runtime::RecompiledFunction s_loadVars = nullptr;
    void loadVarsWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        gta_sa_pcmenu::keepMenuSettings(rdram, getRegU32(ctx, 4));
        s_loadVars(rdram, ctx, rt);
    }

    // MC 0x893180(TheMemoryCard, slot): card poll + slot list. Run the real function (it fills the slot
    // arrays from the emulated card), then force the result to OK. On a failure the function has already
    // marked all 8 slots empty, so the menus show "card present, no saves" instead of an MC screen.
    void mcPollWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t mc = getRegU32(ctx, 4), slot = getRegU32(ctx, 5);
        const CallFrame frame(ctx);
        {
            const ps2x_checkpoint::Hold hold;
            s_mcPoll(rdram, ctx, rt);
        }
        if (!frame.returned(ctx) || mc != kMcObject)
            return;
        const int32_t result = static_cast<int8_t>(getRegU32(ctx, 2) & 0xFFu);
        if (result == kMcOk)
            return;
        static int logged = 0;
        if (logged < 16)
        {
            ++logged;
            std::cerr << "[gta_sa:frontend] MC poll slot " << slot << " returned 0x" << std::hex << result
                      << " (MCERR 0x" << rd32(rdram, kMcErr) << ") -> forced 0x1b" << std::dec << std::endl;
        }
        wr32(rdram, kMcErr, static_cast<uint32_t>(kMcOk));
        setReturnS32(ctx, kMcOk);
    }

    void apply(PS2Runtime &runtime)
    {
        if (const char *keep = std::getenv("PS2X_GTA_PS2_FRONTEND"); keep != nullptr && std::strcmp(keep, "0") != 0)
        {
            std::cout << "[gta_sa:frontend] PS2X_GTA_PS2_FRONTEND set: original PS2 frontend kept" << std::endl;
            return;
        }
        int ok = 0;
        struct Wrap { uint32_t pc; PS2Runtime::RecompiledFunction *orig; PS2Runtime::RecompiledFunction fn; const char *name; };
        const Wrap wraps[] = {
            {0x0023A0B0u, &s_processInput, &processInputWrap, "ProcessUserInput 0x23a0b0"},
            {0x00233620u, &s_frontendOpen, &frontendOpenWrap, "frontend open 0x233620"},
            {0x002412E0u, &s_setDisplayPos, &setDisplayPosWrap, "SetDisplayPosition 0x2412e0"},
        };
        for (const Wrap &w : wraps)
        {
            *w.orig = runtime.hasFunction(w.pc) ? runtime.lookupFunction(w.pc) : nullptr;
            if (*w.orig != nullptr && runtime.replaceFunction(w.pc, w.fn))
                ++ok;
            else
                std::cerr << "[gta_sa:frontend] could not wrap " << w.name << std::endl;
        }

        // MC overlay (id 7, mc.nm): copy the generated table and wrap only the exact entry 0x893180
        // (chunk-alias rows for pcs inside it keep the original function for mid-function resumes).
        s_mcTable.assign(g_ovl_MC, g_ovl_MC + g_ovl_MC_count);
        for (auto &e : s_mcTable)
            if (e.pc == 0x00893180u && e.fn != nullptr)
            {
                s_mcPoll = e.fn;
                e.fn = &mcPollWrap;
            }
            else if (e.pc == 0x00894C50u && e.fn != nullptr)
            {
                s_loadVars = e.fn;
                e.fn = &loadVarsWrap;
            }
        if (s_mcPoll != nullptr)
        {
            runtime.registerOverlayTable(7u, s_mcTable.data(), s_mcTable.size());
            ++ok;
        }
        else
            std::cerr << "[gta_sa:frontend] MC overlay entry 0x893180 not found; card prompts unchanged" << std::endl;

        // The main ELF is already in RDRAM when overrides are applied (gta_sa_thunks scans it too); patch
        // now if the bytes match, otherwise the wrappers above retry before the menu is used.
        ensurePatched(runtime.memory().getRDRAM());
        std::cout << "[gta_sa:frontend] PC frontend active: " << ok << "/4 hooks (set PS2X_GTA_PS2_FRONTEND=1 for the PS2 original)" << std::endl;

        // Last: the PC Display rows go into page 4 after Screen Position is hidden, the quit question into page 31
        // after the Exit Game patch (both checked by gta_sa_pcmenu before it writes).
        gta_sa_pcmenu::apply(runtime);
    }
}

#include "gta_sa_pcmenu.inc" // PC Display options (Legend, Frame Limiter, Mip Mapping, Fullscreen, Anti Aliasing)
