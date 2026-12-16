// Hand-written (not generated): PC-style options on the Display page of GTA San Andreas (SLUS-20946 v3.00).
// Included at the end of gta_sa_frontend.inc; gta_sa_frontend::apply() calls gta_sa_pcmenu::apply() last, so the
// frontend's table patches come first. PS2X_GTA_PS2_FRONTEND=1 (original PS2 frontend) turns this off too.
//
// Added on page 4 "Display" after HUD MODE, like the 2005 PC Display page (12-16):
//   Legend          the game's own map-legend toggle: action 0x1C, FEM+0x4E, GXT MAP_LEG. No host code.
//   Frame Limiter   ON = the game's 30 fps; OFF = the 60 FPS mode (byte 0x66804C, gta_sa_pcinput.inc).
//   Mip Mapping     GPU renderer mipmaps (runtime g_ps2xGpuMipmap, gs_gpu_backend.cpp).
//   Fullscreen      borderless fullscreen, same as F11 (runtime g_ps2xFullscreen, ps2_runtime.cpp).
//   Anti Aliasing   FXAA when the frame is drawn to the window (runtime g_ps2xAntiAlias, ps2_runtime.cpp).
// The Quit Game confirm (gta_sa_frontend) gets an "Are you sure?" line above No / Yes, as on PC.
// The Display settings are kept between sessions in <save folder>\..\gta_sa_port_settings.ini, the role of the
// PC's gta_sa.set (PS2 SaveSettings 0x2412D0 is an empty stub: the PS2 kept them only inside save games).
// A setting given by the launcher (settings.ini -> PS2X_GTA_60FPS / PS2X_GS_GPU_MIPMAP / PS2X_FULLSCREEN) wins at
// start; a change in the menu applies at once and is saved.
//
// How the rows draw and toggle (read in the generated code, 12-16):
//   - DrawStandardMenus 0x2344C0, per entry: CText::Get 0x18ED90 with the entry's key (0x234EFC: a1 = entry+1),
//     then a compare chain on the action (0x234F2C..0x234FCC) picks the right-hand text. Action 0x0C (Subtitles,
//     0x235134): FEM+0x48 ? Get(gp-0x59F0 "FEM_ON") : Get(gp-0x59E8 "FEM_OFF"); the gp-relative ON/OFF key
//     copies are 0x665E40..0x66617F. No other Get runs between the two calls.
//   - 0x23B400(FEM) toggles the current entry (action read from the table at page FEM+0x171, row FEM+0x60) and
//     calls SaveSettings 0x2412D0; 0x23A0B0 calls it on select and on left/right (0x23AA30, 0x23ADC8).
//   Our rows use action 0x0C so the game draws an ON/OFF value for them. The CText::Get wrapper returns our label
//   for our row's key and swaps the ON/OFF key that follows for our value; the 0x23B400 wrapper flips our setting
//   instead of Subtitles. Both checks are a pointer/byte compare, so the wrappers cost nothing elsewhere.
//   Labels live in unused rows of page 31 (the quit confirm), 2 bytes into the row. DrawStandardMenus walks all
//   12 rows of a page (0x235B88 slti s0, 12) and skips a row only when its key is empty (0x234C9C: key[0] == 0),
//   not when its action is 0; before that it reads the row's type byte (+9, 0x2349EC: 2..9 = save slot). So a
//   label row keeps action 0 and key[0] = 0, and its text starts at +2 (max 15 characters): the type byte then
//   holds a text character (>= 0x20), never a save-slot type. The cursor (0x23E4A0) stops at the first action 0.
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

extern std::atomic<int> g_ps2xGpuMipmap;  // gs_gpu_backend.cpp: 1 = mipmaps on
extern std::atomic<int> g_ps2xFullscreen; // ps2_runtime.cpp: 1 = borderless fullscreen (F11 flips it too)
extern std::atomic<int> g_ps2xAntiAlias;  // ps2_runtime.cpp: 1 = FXAA on the presented frame

namespace gta_sa_pcmenu
{
    using gta_sa_frontend::entryAddr;
    using gta_sa_frontend::keyIs;
    using gta_sa_frontend::ram;
    using gta_sa_frontend::rd32;
    using gta_sa_frontend::setKey;
    using gta_sa_frontend::wr32;

    // Read by gta_sa_pcinput.inc every frame: 1 = 30 fps (the game's own limit), 0 = the 60 FPS mode.
    std::atomic<int> g_frameLimiter{[]() { const char *e = std::getenv("PS2X_GTA_60FPS"); return e && e[0] == '1' ? 0 : 1; }()};

    constexpr uint32_t kFem = gta_sa_frontend::kFem;
    constexpr uint32_t kPage = gta_sa_frontend::kPageDisplay; // 4
    constexpr uint32_t kText = 0x0069FA10u;                   // TheText (a0 of every CText::Get in the menus)
    constexpr uint32_t kOnOffFirst = 0x00665E40u, kOnOffEnd = 0x00666180u;
    constexpr uint32_t kKeyOn = 0x00665E40u, kKeyOff = 0x00665E48u; // "FEM_ON" / "FEM_OFF" (gp-0x5A30 / -0x5A28)
    constexpr uint8_t kActSubtitles = 0x0Cu, kActLegend = 0x1Cu;
    constexpr uint32_t kRowLegend = 5u, kRowFirstOpt = 6u;

    enum Opt : int { kFrameLimiter = 0, kMipMapping, kFullscreen, kAntiAlias, kOptCount };
    struct OptDef { const char *key, *label, *ini, *env; };
    constexpr OptDef kOpts[kOptCount] = {
        {"PCX_FRM", "Frame Limiter", "FrameLimiter", "PS2X_GTA_60FPS"},
        {"PCX_MIP", "Mip Mapping", "MipMapping", "PS2X_GS_GPU_MIPMAP"},
        {"PCX_FSC", "Fullscreen", "Fullscreen", "PS2X_FULLSCREEN"},
        {"PCX_AAS", "Anti Aliasing", "AntiAliasing", "PS2X_AA"},
    };

    // The game's own Display fields, saved with ours: FEM offset, size (1 or 4 bytes), ini name.
    struct FemField { uint32_t off, size; const char *ini; };
    constexpr FemField kFemFields[] = {
        {0x40u, 4u, "Brightness"}, // int 0..384, slider (0x23B620)
        {0x48u, 1u, "Subtitles"},  // toggle 0x0C
        {0x4Fu, 1u, "Widescreen"}, // toggle 0x0D
        {0x28u, 4u, "RadarMode"},  // int 0..2, left/right 0x1D
        {0x25u, 1u, "HudMode"},    // toggle 0x1E
        {0x4Eu, 1u, "Legend"},     // toggle 0x1C
    };
    constexpr size_t kFemCount = sizeof(kFemFields) / sizeof(kFemFields[0]);

    // Quit confirm (page 31, built by gta_sa_frontend as No / Yes): a question line first, laid out like page 7's
    // "FESZ_QR" line (action 3, x/y 0), as the PC quit page has one. Action 3 at entry 0 starts the cursor at 1 (No).
    // Our own words (the PS2 text has no quit question), kept in label row 4 of the same page.
    constexpr uint32_t kPageQuit = gta_sa_frontend::kPageConfirm;
    constexpr const char *kQuitKey = "PCX_QQT";
    constexpr const char *kQuitText = "Are you sure?";
    constexpr uint32_t kQuitTextRow = 4u;
    constexpr uint32_t kLabelFirstRow = 5u; // page 31 rows 5.. hold our option labels
    constexpr uint32_t kLabelOffset = 2u, kLabelMax = 15u; // see "Labels live" above: action 0, key[0] 0, text at +2
    inline uint32_t labelRowText(uint32_t row) { return entryAddr(kPageQuit, row) + kLabelOffset; }
    inline uint32_t labelAddr(int o) { return labelRowText(kLabelFirstRow + static_cast<uint32_t>(o)); }
    inline void writeLabel(uint8_t *rdram, uint32_t row, const char *text)
    {
        uint8_t *e = ram(rdram, entryAddr(kPageQuit, row));
        std::memset(e, 0, 18u);
        std::strncpy(reinterpret_cast<char *>(e + kLabelOffset), text, kLabelMax); // NUL from the memset
    }

    bool s_enabled = false, s_patched = false, s_bad = false, s_restored = false, s_quitDone = false, s_quitOk = false;
    int s_pendingOpt = -1; // our row whose label Get just ran; its ON/OFF Get comes next

    int optValue(int o)
    {
        switch (o)
        {
        case kFrameLimiter: return g_frameLimiter.load(std::memory_order_relaxed) != 0;
        case kMipMapping: return g_ps2xGpuMipmap.load(std::memory_order_relaxed) != 0;
        case kFullscreen: return g_ps2xFullscreen.load(std::memory_order_relaxed) != 0;
        case kAntiAlias: return g_ps2xAntiAlias.load(std::memory_order_relaxed) != 0;
        default: return 0;
        }
    }
    void setOpt(int o, int v)
    {
        v = v ? 1 : 0;
        switch (o)
        {
        case kFrameLimiter: g_frameLimiter.store(v, std::memory_order_relaxed); break;
        case kMipMapping: g_ps2xGpuMipmap.store(v, std::memory_order_relaxed); break;
        case kFullscreen: g_ps2xFullscreen.store(v, std::memory_order_relaxed); break;
        case kAntiAlias: g_ps2xAntiAlias.store(v, std::memory_order_relaxed); break;
        default: break;
        }
    }

    // ---- settings file ----
    std::filesystem::path settingsPath()
    {
        const std::filesystem::path &mc = PS2Runtime::getIoPaths().mcRoot;
        return mc.empty() ? std::filesystem::path() : mc.parent_path() / "gta_sa_port_settings.ini";
    }

    struct Snapshot
    {
        int opt[kOptCount] = {};
        int32_t fem[kFemCount] = {};
        bool operator==(const Snapshot &o) const
        {
            return std::memcmp(opt, o.opt, sizeof(opt)) == 0 && std::memcmp(fem, o.fem, sizeof(fem)) == 0;
        }
    };
    Snapshot s_saved;

    int32_t readFem(uint8_t *rdram, const FemField &f)
    {
        return f.size == 4u ? static_cast<int32_t>(rd32(rdram, kFem + f.off)) : static_cast<int32_t>(ram(rdram, kFem + f.off)[0]);
    }
    Snapshot snapshot(uint8_t *rdram)
    {
        Snapshot s;
        for (int o = 0; o < kOptCount; ++o)
            s.opt[o] = optValue(o);
        for (size_t i = 0; i < kFemCount; ++i)
            s.fem[i] = readFem(rdram, kFemFields[i]);
        return s;
    }

    void saveSettings(const Snapshot &s)
    {
        const std::filesystem::path path = settingsPath();
        if (path.empty())
            return;
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        const std::filesystem::path tmp = path.string() + ".tmp";
        {
            std::ofstream out(tmp, std::ios::trunc);
            if (!out)
                return;
            out << "; GTA San Andreas native port: Display settings, written by the game when they change.\n";
            for (int o = 0; o < kOptCount; ++o)
                out << kOpts[o].ini << '=' << s.opt[o] << '\n';
            for (size_t i = 0; i < kFemCount; ++i)
                out << kFemFields[i].ini << '=' << s.fem[i] << '\n';
        }
        std::filesystem::rename(tmp, path, ec);
        if (ec)
            std::cerr << "[gta_sa:pcmenu] could not write " << path.string() << ": " << ec.message() << std::endl;
        s_saved = s;
    }

    // Once, on the first menu frame (after the game's own init): the saved values, except launcher-set options.
    void restoreSettings(uint8_t *rdram)
    {
        const std::filesystem::path path = settingsPath();
        std::ifstream in(path);
        int restored = 0;
        for (std::string line; in && std::getline(in, line);)
        {
            const size_t eq = line.find('=');
            if (line.empty() || line[0] == ';' || eq == std::string::npos)
                continue;
            const std::string name = line.substr(0, eq);
            const long v = std::strtol(line.c_str() + eq + 1, nullptr, 10);
            for (int o = 0; o < kOptCount; ++o)
                if (name == kOpts[o].ini && std::getenv(kOpts[o].env) == nullptr)
                {
                    setOpt(o, static_cast<int>(v));
                    ++restored;
                }
            for (const FemField &f : kFemFields)
            {
                if (name != f.ini)
                    continue;
                if (f.off == 0x40u && (v < 0 || v > 384)) continue;
                if (f.off == 0x28u && (v < 0 || v > 2)) continue;
                if (f.size == 4u)
                    wr32(rdram, kFem + f.off, static_cast<uint32_t>(v));
                else
                    ram(rdram, kFem + f.off)[0] = v ? 1u : 0u;
                ++restored;
            }
        }
        s_saved = snapshot(rdram);
        std::cout << "[gta_sa:pcmenu] settings " << (restored ? "loaded" : "not found, defaults") << " ("
                  << path.string() << "): frame limiter=" << s_saved.opt[kFrameLimiter] << " mipmaps="
                  << s_saved.opt[kMipMapping] << " fullscreen=" << s_saved.opt[kFullscreen] << " anti-aliasing="
                  << s_saved.opt[kAntiAlias] << std::endl;
    }

    // ---- table patch ----
    // Page 4 after gta_sa_frontend: 0 BRI, 1 SUB, 2 WIS, 3 RDR, 4 HUD, 5 = hidden FED_POS (action 0), 6-11 zero.
    // After: 5 Legend (0x1C), 6-9 our rows (0x0C), 10-11 zero; labels in page 31 rows 5-8.
    bool patchDisplayPage(uint8_t *rdram)
    {
        const uint32_t sub = entryAddr(kPage, 1u);
        if (ram(rdram, entryAddr(kPage, kRowLegend))[0] == kActLegend && keyIs(rdram, entryAddr(kPage, kRowFirstOpt) + 1u, kOpts[0].key))
            return true; // already patched
        const char *expect[5] = {"FED_BRI", "FED_SUB", "FED_WIS", "FED_RDR", "FED_HUD"};
        for (uint32_t i = 0; i < 5u; ++i)
            if (!keyIs(rdram, entryAddr(kPage, i) + 1u, expect[i]))
                return false;
        if (ram(rdram, sub)[0] != kActSubtitles || ram(rdram, entryAddr(kPage, kRowLegend))[0] != 0u)
            return false;
        for (uint32_t i = kRowFirstOpt * 18u; i < 12u * 18u; ++i)
            if (ram(rdram, entryAddr(kPage, 0u))[i] != 0u)
                return false;
        for (uint32_t i = 0; i < kOptCount * 18u; ++i) // label rows of page 31: unused (frontend zeroed rows 2-11)
            if (ram(rdram, entryAddr(kPageQuit, kLabelFirstRow))[i] != 0u)
                return false;

        const auto row = [&](uint32_t idx, uint8_t action, const char *key) {
            uint8_t *e = ram(rdram, entryAddr(kPage, idx));
            std::memcpy(e, ram(rdram, sub), 18u); // Subtitles layout: type, target, x/y 0 = next line, align
            e[0] = action;
            setKey(rdram, entryAddr(kPage, idx) + 1u, key);
        };
        row(kRowLegend, kActLegend, "MAP_LEG");
        for (int o = 0; o < kOptCount; ++o)
        {
            row(kRowFirstOpt + static_cast<uint32_t>(o), kActSubtitles, kOpts[o].key);
            writeLabel(rdram, kLabelFirstRow + static_cast<uint32_t>(o), kOpts[o].label);
        }
        wr32(rdram, gta_sa_frontend::kCountCachePage, 0xFFFFFFFFu); // recount the page
        return true;
    }

    // Page 31 after gta_sa_frontend: 0 = 5:FEM_NO, 1 = 0x3B:FEM_YES, 2-11 zero. After: 0 = 3:PCX_QQT (question),
    // 1 = No, 2 = Yes, 3 = end, entry 4 = action 0 + question text. The frontend's quit check reads the action of
    // the selected row, so it follows the shift.
    bool patchQuitPage(uint8_t *rdram)
    {
        const uint32_t e0 = entryAddr(kPageQuit, 0u);
        if (ram(rdram, e0)[0] == 3u && keyIs(rdram, e0 + 1u, kQuitKey))
            return true; // already patched
        if (ram(rdram, e0)[0] != 5u || !keyIs(rdram, e0 + 1u, "FEM_NO") ||
            ram(rdram, entryAddr(kPageQuit, 1u))[0] != gta_sa_frontend::kActQuitConfirmed || ram(rdram, entryAddr(kPageQuit, 2u))[0] != 0u)
            return false;
        uint8_t *p = ram(rdram, e0);
        std::memmove(p + 18u, p, 2u * 18u); // No, Yes -> rows 1, 2
        std::memset(p, 0, 18u);
        p[0] = 3u;
        setKey(rdram, e0 + 1u, kQuitKey);
        std::memset(ram(rdram, entryAddr(kPageQuit, 3u)), 0, 18u); // row 3 ends the list
        writeLabel(rdram, kQuitTextRow, kQuitText);
        wr32(rdram, gta_sa_frontend::kCountCachePage, 0xFFFFFFFFu);
        return true;
    }

    void ensurePatched(uint8_t *rdram)
    {
        if (!s_enabled)
            return;
        if (!s_quitDone && gta_sa_frontend::s_exitDone)
        {
            s_quitDone = true; // try once
            s_quitOk = patchQuitPage(rdram);
            if (!s_quitOk)
                std::cerr << "[gta_sa:pcmenu] quit page not as gta_sa_frontend built it; no question line" << std::endl;
        }
        if (s_patched || s_bad || !gta_sa_frontend::s_posDone)
            return; // the frontend hides Screen Position first (entry 5 must be free)
        s_patched = patchDisplayPage(rdram);
        if (s_patched)
            std::cout << "[gta_sa:pcmenu] Display page: Legend, Frame Limiter, Mip Mapping, Fullscreen, Anti Aliasing added" << std::endl;
        else
        {
            s_bad = true;
            std::cerr << "[gta_sa:pcmenu] Display page does not match v3.00; PC options not added" << std::endl;
        }
    }

    // Our option on the row under the cursor of page 4, or -1.
    int optAtCursor(uint8_t *rdram, uint32_t fem)
    {
        if (fem != kFem || static_cast<int8_t>(ram(rdram, kFem + gta_sa_frontend::kFemPage)[0]) != static_cast<int8_t>(kPage))
            return -1;
        const int32_t sel = static_cast<int32_t>(rd32(rdram, kFem + gta_sa_frontend::kFemSel));
        const int o = sel - static_cast<int>(kRowFirstOpt);
        return o >= 0 && o < kOptCount ? o : -1;
    }

    // ---- function wrappers ----
    PS2Runtime::RecompiledFunction s_textGet = nullptr; // 0x18ED90 CText::Get(this, key)
    PS2Runtime::RecompiledFunction s_toggle = nullptr;  // 0x23B400 toggle current entry
    PS2Runtime::RecompiledFunction s_draw = nullptr;    // 0x2344C0 DrawStandardMenus

    void textGetWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (s_quitOk && getRegU32(ctx, 4) == kText && getRegU32(ctx, 5) == entryAddr(kPageQuit, 0u) + 1u)
        {
            s_pendingOpt = -1;
            setReturnU32(ctx, labelRowText(kQuitTextRow));
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (s_patched && getRegU32(ctx, 4) == kText)
        {
            const uint32_t key = getRegU32(ctx, 5);
            const uint32_t first = entryAddr(kPage, kRowFirstOpt) + 1u;
            if (key >= first && key < first + kOptCount * 18u && (key - first) % 18u == 0u)
            {
                const int o = static_cast<int>((key - first) / 18u);
                s_pendingOpt = o;
                setReturnU32(ctx, labelAddr(o));
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            if (s_pendingOpt >= 0 && key >= kOnOffFirst && key < kOnOffEnd)
                gta_sa_frontend::setReg32(ctx, 5, optValue(s_pendingOpt) ? kKeyOn : kKeyOff);
            s_pendingOpt = -1;
        }
        s_textGet(rdram, ctx, rt);
    }

    void toggleWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const int o = s_patched ? optAtCursor(rdram, getRegU32(ctx, 4)) : -1;
        if (o < 0)
        {
            s_toggle(rdram, ctx, rt);
            return;
        }
        setOpt(o, !optValue(o));
        std::cout << "[gta_sa:pcmenu] " << kOpts[o].label << " -> " << (optValue(o) ? "ON" : "OFF") << std::endl;
        ctx->pc = getRegU32(ctx, 31); // the game's toggle is skipped (it would flip Subtitles)
    }

    void drawWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        ensurePatched(rdram);
        if (!s_restored)
        {
            s_restored = true;
            restoreSettings(rdram);
        }
        else
        {
            // Menu frames only: save when any Display setting changed (toggles, sliders, radar, F11 included).
            const Snapshot now = snapshot(rdram);
            if (!(now == s_saved))
                saveSettings(now);
        }
        s_pendingOpt = -1;
        s_draw(rdram, ctx, rt);
    }

    void apply(PS2Runtime &runtime)
    {
        struct Wrap { uint32_t pc; PS2Runtime::RecompiledFunction *orig; PS2Runtime::RecompiledFunction fn; const char *name; };
        const Wrap wraps[] = {
            {0x0018ED90u, &s_textGet, &textGetWrap, "CText::Get 0x18ed90"},
            {0x0023B400u, &s_toggle, &toggleWrap, "toggle 0x23b400"},
            {0x002344C0u, &s_draw, &drawWrap, "DrawStandardMenus 0x2344c0"},
        };
        int ok = 0;
        for (const Wrap &w : wraps)
        {
            *w.orig = runtime.hasFunction(w.pc) ? runtime.lookupFunction(w.pc) : nullptr;
            if (*w.orig != nullptr && runtime.replaceFunction(w.pc, w.fn))
                ++ok;
            else
                std::cerr << "[gta_sa:pcmenu] could not wrap " << w.name << std::endl;
        }
        if (ok != 3)
        {
            // All three or none: a row without its Get/toggle wrapper would draw or toggle Subtitles.
            for (const Wrap &w : wraps)
                if (*w.orig != nullptr)
                    runtime.replaceFunction(w.pc, *w.orig);
            std::cerr << "[gta_sa:pcmenu] PC Display options off" << std::endl;
            return;
        }
        s_enabled = true;
        ensurePatched(runtime.memory().getRDRAM());
    }
}
