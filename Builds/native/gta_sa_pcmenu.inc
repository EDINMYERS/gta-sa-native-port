// Hand-written (not generated): PC-style options on the Display page of GTA San Andreas (SLUS-20946 v3.00).
// Included at the end of gta_sa_frontend.inc; gta_sa_frontend::apply() calls gta_sa_pcmenu::apply() last, so the
// frontend's table patches come first. PS2X_GTA_PS2_FRONTEND=1 (original PS2 frontend) turns this off too.
//
// Page 4 "Display" gets Legend and an entry "Advanced", which opens a second Display page with the rows of the 2005 PC
// version's advanced page (12-23). It takes the place of page 28 ("format failed"): this port's memory card is never
// unformatted, and no game code moves on from that page by itself. Widescreen moves there, as on PC. Not there: Draw
// Distance and Visual FX Quality, which the PS2 game has no settings for.
//   Legend          the game's own map-legend toggle: action 0x1C, FEM+0x4E, GXT MAP_LEG. No host code.
//   Frame Rate      30 = the PS2 game's own limit; 60 = the 60 FPS mode (byte 0x66804C, gta_sa_pcinput.inc); above it up to that many,
//                   on foot and in vehicles (gta_sa_framerate.inc). The window shows at most what the screen can.
//   Mip Mapping     GPU renderer mipmaps (runtime g_ps2xGpuMipmap, gs_gpu_backend.cpp).
//   Fullscreen      borderless fullscreen, same as F11 (runtime g_ps2xFullscreen, ps2_runtime.cpp).
//   FPS Counter     the frame rate as a small number in the top left corner, same as F5 (gta_sa_fps.inc).
//   Anti Aliasing   FXAA when the frame is drawn to the window (runtime g_ps2xAntiAlias, ps2_runtime.cpp), or X2 to X16:
//                   the game is drawn with at least that many pixels for each one of the chosen Resolution, and the
//                   graphics card shrinks the picture to it (g_ps2xGsOutput). Levels it cannot take are left out.
//   Upscaling       OFF = plain scaling to the window, FSR = FSR 1 (runtime g_ps2xUpscale, ps2_present_upscale.h).
//   Resolution      the usual 4:3 and 16:9 sizes (kResolutions). The GPU renderer draws in whole multiples of the PS2's
//                   640x448 (g_ps2xGsScale), so a size picks the multiple that reaches its height; the picture is then
//                   scaled to the window or screen. It also sets the window's size, and turns Widescreen on for a 16:9
//                   size and off for a 4:3 one. Widescreen can still be changed afterwards.
// The Quit Game confirm (gta_sa_frontend) gets an "Are you sure?" line above No / Yes, as on PC.
// The Display settings are kept between sessions in <save folder>\..\gta_sa_port_settings.ini, the role of the
// PC's gta_sa.set (PS2 SaveSettings 0x2412D0 is an empty stub: the PS2 kept them only inside save games).
// A setting given by the launcher (settings.ini -> PS2X_GTA_60FPS / PS2X_GS_GPU_MIPMAP / PS2X_FULLSCREEN) wins at
// start; a change in the menu applies at once and is saved. So are F11, F5 and F3 (mouse up/down inverted, not a menu row),
// also when they are pressed during play.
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
//   Labels and values are in reserved guest memory (makeTexts). The quit question is in an unused row of page 31 (the
//   quit confirm), 2 bytes into the row. DrawStandardMenus walks all
//   12 rows of a page (0x235B88 slti s0, 12) and skips a row only when its key is empty (0x234C9C: key[0] == 0),
//   not when its action is 0; before that it reads the row's type byte (+9, 0x2349EC: 2..9 = save slot). So a
//   label row keeps action 0 and key[0] = 0, and its text starts at +2 (max 15 characters): the type byte then
//   holds a text character (>= 0x20), never a save-slot type. The cursor (0x23E4A0) stops at the first action 0.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include "runtime/host_overlay.h"
#if __has_include("raylib.h")
#include "raylib.h"
#define GTA_PCMENU_WINDOW 1
#endif

extern std::atomic<int> g_ps2xGpuMipmap;  // gs_gpu_backend.cpp: 1 = mipmaps on
extern std::atomic<int> g_ps2xFullscreen; // ps2_runtime.cpp: 1 = borderless fullscreen (F11 flips it too)
extern std::atomic<int> g_ps2xAntiAlias;  // ps2_runtime.cpp: 1 = FXAA on the presented frame
extern std::atomic<int> g_ps2xUpscale;   // ps2_runtime.cpp: 1 = FSR 1 when the frame is enlarged to the window
#ifndef GTA_HAVE_GS_SCALE
#define GTA_HAVE_GS_SCALE 1 // gs_gpu_backend.cpp has g_ps2xGsScale (patches/gs-scale_runtime.patch)
#endif
#if GTA_HAVE_GS_SCALE
extern std::atomic<int> g_ps2xGsScale;   // gs_gpu_backend.cpp: drawing resolution, times the PS2's
extern std::atomic<int> g_ps2xGsMaxScale;      // the largest one this graphics card takes
extern std::atomic<uint32_t> g_ps2xGsOutput;   // larger pictures are shrunk to this size, width << 16 | height; 0 = off
extern std::atomic<uint32_t> g_ps2xWindowSize; // ps2_runtime.cpp: window size outside fullscreen, width << 16 | height
extern std::atomic<int> g_ps2xGameWidescreen;  // ps2_runtime.cpp: 1 = the game draws for 16:9
extern std::atomic<int> g_ps2xLetterboxRows;   // ps2_runtime.cpp: rows of 448 cut off at the top and the bottom; 0 = none
#endif
extern std::atomic<int> g_ps2xMouseInvertY; // ps2_pad.cpp: 1 = mouse up/down inverted (F3 flips it)

namespace gta_sa_start
{
    void run(); // gta_sa_start.inc, included at the end of gta_sa_wheels.inc
}

namespace gta_sa_pcmenu
{
    using gta_sa_frontend::entryAddr;
    using gta_sa_frontend::keyIs;
    using gta_sa_frontend::ram;
    using gta_sa_frontend::rd32;
    using gta_sa_frontend::setKey;
    using gta_sa_frontend::wr32;

    // Read by gta_sa_pcinput.inc every frame: 1 = 30 fps (the game's own limit), 0 = 60 or more.
    std::atomic<int> g_frameLimiter{[]() { const char *e = std::getenv("PS2X_GTA_60FPS"); return e && e[0] == '1' ? 0 : 1; }()};
    // The rates to choose from, and the one that gta_sa_framerate.inc takes: 0 = as many as the PC can, -1 = not chosen yet.
    struct FrameRate { const char *text; int fps; };
    constexpr FrameRate kFrameRates[] = {{"30", 30}, {"60", 60}, {"120", 120}, {"144", 144}, {"No limit", 0}};
    constexpr int kFrameRateCount = static_cast<int>(sizeof(kFrameRates) / sizeof(kFrameRates[0]));
    int s_frameRate = 1 - g_frameLimiter.load(std::memory_order_relaxed); // index in kFrameRates
    bool s_capGiven = std::getenv("PS2X_GTA_FPS_CAP") != nullptr;          // by a test: kept until the player changes something
    std::atomic<int> g_fpsCap{-1};
    // 1 = the frame rate in the corner of the picture (gta_sa_fps.inc; F5).
    std::atomic<int> g_showFps{[]() { const char *e = std::getenv("PS2X_GTA_SHOW_FPS"); return e && e[0] == '0' ? 0 : 1; }()};

    constexpr uint32_t kFem = gta_sa_frontend::kFem;
    constexpr uint32_t kPage = gta_sa_frontend::kPageDisplay; // 4
    constexpr uint32_t kText = 0x0069FA10u;                   // TheText (a0 of every CText::Get in the menus)
    constexpr uint32_t kOnOffFirst = 0x00665E40u, kOnOffEnd = 0x00666180u;
    constexpr uint32_t kKeyOn = 0x00665E40u, kKeyOff = 0x00665E48u; // "FEM_ON" / "FEM_OFF" (gp-0x5A30 / -0x5A28)
    constexpr uint8_t kActSubtitles = 0x0Cu, kActLegend = 0x1Cu;
    constexpr uint8_t kActWidescreen = 0x0Du;
    constexpr uint32_t kPageAdvanced = 28u; // FES "format failed", see the top

    int s_stickAsPs2 = 0; // right stick up looks down, as on the PS2
    // The first kRowCount have a row on the advanced page; the others are only kept in the settings file.
    enum Opt : int
    {
        kFrameRate = 0, kMipMapping, kFullscreen, kAntiAlias, kUpscale,
#if GTA_HAVE_GS_SCALE
        kResolution,
#endif
        kFpsCounter,
        kRowCount, kMouseInvert = kRowCount, kStickAsPs2, kOptCount
    };
#if GTA_HAVE_GS_SCALE
    struct Resolution { const char *text; int width, height, scale; };
    // scale * 448 rows reach the height (640 x 480 and 1600 x 900 miss it by 7 % and 0.4 %).
    constexpr Resolution kResolutions[] = {
        {"640 x 480", 640, 480, 1}, {"800 x 600", 800, 600, 2}, {"1024 x 768", 1024, 768, 2}, {"1280 x 960", 1280, 960, 3},
        {"1600 x 1200", 1600, 1200, 3},
        {"1280 x 720", 1280, 720, 2}, {"1366 x 768", 1366, 768, 2}, {"1600 x 900", 1600, 900, 2},
        {"1920 x 1080", 1920, 1080, 3}, {"2560 x 1440", 2560, 1440, 4}, {"3840 x 2160", 3840, 2160, 5},
    };
    constexpr int kResolutionCount = static_cast<int>(sizeof(kResolutions) / sizeof(kResolutions[0]));
    inline bool isWide(const Resolution &r) { return r.width * 10 > r.height * 15; }
    int s_resolution = 0; // index in kResolutions; 0 = the PS2's own drawing size

    // Anti Aliasing: 0 off, 1 FXAA, then drawn pixels per pixel of the resolution.
    constexpr int kAaSamples[] = {1, 1, 2, 4, 8, 16};
    constexpr int kAaCount = static_cast<int>(sizeof(kAaSamples) / sizeof(kAaSamples[0]));
    int s_antiAlias = []() { const char *e = std::getenv("PS2X_AA"); return e ? std::clamp(std::atoi(e), 0, kAaCount - 1) : 0; }();
    bool s_scaleGiven = std::getenv("PS2X_GS_SCALE") != nullptr; // by the launcher or a test: kept until the player changes something
    // The multiple of the PS2's 640 x 448 that a resolution and level are drawn at (7 % fewer pixels still count).
    int drawScale(int resolution, int level)
    {
        const Resolution &r = kResolutions[resolution];
        int scale = r.scale;
        while (kAaSamples[level] > 1 && scale * scale * 640.0 * 448.0 < 0.93 * kAaSamples[level] * r.width * r.height)
            ++scale;
        return scale;
    }
    bool levelFits(int level)
    {
        return kAaSamples[level] == 1 || drawScale(s_resolution, level) <= g_ps2xGsMaxScale.load(std::memory_order_relaxed);
    }
    // The size the picture has in the window (as ps2_runtime.cpp places it), width << 16 | height; 0 = not known.
    uint32_t shownSize()
    {
#if GTA_PCMENU_WINDOW
        const float width = static_cast<float>(GetScreenWidth()), height = static_cast<float>(GetScreenHeight());
        if (width < 320.0f || height < 240.0f) // no window yet, or minimized
            return 0u;
        static const std::string s_forced = []() { const char *e = std::getenv("PS2X_ASPECT"); return std::string(e ? e : ""); }();
        const bool wide = g_ps2xGameWidescreen.load(std::memory_order_relaxed) == 1;
        const int cut = s_forced.empty() && wide ? std::clamp(g_ps2xLetterboxRows.load(std::memory_order_relaxed), 0, 111) : 0;
        const float part = static_cast<float>(448 - 2 * cut) / 448.0f; // of the rows, shown
        float aspect = 4.0f / 3.0f / part;
        if (s_forced == "16:9" || (s_forced.empty() && wide && cut == 0))
            aspect = 16.0f / 9.0f;
        else if (!s_forced.empty() && s_forced != "4:3")
            aspect = 640.0f / 448.0f;
        const float h = std::min(height, width / aspect);
        return static_cast<uint32_t>(h * aspect + 0.5f) << 16 | static_cast<uint32_t>(h / part + 0.5f);
#else
        return 0u;
#endif
    }
    // Every frame: without anti aliasing (or with FXAA) a picture drawn higher or wider than the window shows it is shrunk
    // to that size with every drawn pixel counted. The window's own filter takes the nearest two rows and passes over the
    // others: 1344 rows on 1080 gave edges and thin lines that alternate between sharp and soft. The levels from X2 on
    // shrink to the chosen resolution (applyPicture). PS2X_GS_OUTPUT is left alone until the player changes something.
    std::mutex s_pictureMutex; // followWindow runs on two threads, and must not undo what applyPicture has just set
    void followWindow()
    {
        static const bool s_given = std::getenv("PS2X_GS_OUTPUT") != nullptr;
        const std::lock_guard<std::mutex> lock(s_pictureMutex);
        if (kAaSamples[s_antiAlias] > 1 || (s_given && s_scaleGiven))
            return;
        if (const uint32_t size = shownSize())
            g_ps2xGsOutput.store(size, std::memory_order_relaxed);
    }
    // The same on every shown frame, on the window's thread. The game loop and the menu do not run during loading screens:
    // the picture stayed shrunk to the small window of the start and was enlarged again (soft, with dark edges).
    // PS2X_GTA_FOLLOW_ALWAYS=0: only the game loop and the menu follow the window.
    inline std::atomic<ps2x::overlay::Fn> s_followNext{nullptr};
    void followOverlay(PS2Runtime &rt, float x, float y, float w, float h)
    {
        followWindow();
        if (const ps2x::overlay::Fn next = s_followNext.load(std::memory_order_acquire))
            next(rt, x, y, w, h);
    }
    void followAlways() // after everything else that sets the callback without passing on to the one before
    {
        const char *e = std::getenv("PS2X_GTA_FOLLOW_ALWAYS");
        const ps2x::overlay::Fn now = ps2x::overlay::callback();
        if ((e && e[0] == '0') || now == &followOverlay)
            return;
        s_followNext.store(now, std::memory_order_release);
        ps2x::overlay::setCallback(&followOverlay);
    }
    void applyPicture()
    {
        const std::lock_guard<std::mutex> lock(s_pictureMutex);
        const Resolution &r = kResolutions[s_resolution];
        const uint32_t size = static_cast<uint32_t>(r.width) << 16 | static_cast<uint32_t>(r.height);
        g_ps2xAntiAlias.store(s_antiAlias == 1 ? 1 : 0, std::memory_order_relaxed);
        if (s_scaleGiven)
            return;
        g_ps2xGsOutput.store(kAaSamples[s_antiAlias] > 1 ? size : shownSize(), std::memory_order_relaxed);
        g_ps2xGsScale.store(drawScale(s_resolution, s_antiAlias), std::memory_order_relaxed);
    }
#endif

    // min..max: the values a row steps through (0..1 = off / on).
    struct OptDef { const char *key, *label, *ini, *env; int min = 0, max = 1; };
    constexpr OptDef kOpts[kOptCount] = {
        {"PCX_FRM", "Frame Rate", "FrameRate", "PS2X_GTA_60FPS", 0, kFrameRateCount - 1},
        {"PCX_MIP", "Mip Mapping", "MipMapping", "PS2X_GS_GPU_MIPMAP"},
        {"PCX_FSC", "Fullscreen", "Fullscreen", "PS2X_FULLSCREEN"},
#if GTA_HAVE_GS_SCALE
        {"PCX_AAS", "Anti Aliasing", "AntiAliasing", "PS2X_AA", 0, kAaCount - 1},
#else
        {"PCX_AAS", "Anti Aliasing", "AntiAliasing", "PS2X_AA"},
#endif
        {"PCX_UPS", "Upscaling", "Upscaling", "PS2X_UPSCALE"},
#if GTA_HAVE_GS_SCALE
        {"PCX_RES", "Resolution", "Resolution", "PS2X_GS_SCALE", 0, kResolutionCount - 1},
#endif
        {"PCX_FPS", "FPS Counter", "FpsCounter", "PS2X_GTA_SHOW_FPS"},
        {nullptr, nullptr, "InvertMouseY", "PS2X_MOUSE_INVERT_Y"},
        {nullptr, nullptr, "StickUpLooksDown", "PS2X_STICK_AS_PS2"}, // 1: as on the PS2; "Invert Look" in the game's menu switches it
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
    constexpr uint32_t kLabelOffset = 2u, kLabelMax = 15u; // see "Labels live" above: action 0, key[0] 0, text at +2
    inline uint32_t labelRowText(uint32_t row) { return entryAddr(kPageQuit, row) + kLabelOffset; }
    inline void writeLabel(uint8_t *rdram, uint32_t row, const char *text)
    {
        uint8_t *e = ram(rdram, entryAddr(kPageQuit, row));
        std::memset(e, 0, 18u);
        std::strncpy(reinterpret_cast<char *>(e + kLabelOffset), text, kLabelMax); // NUL from the memset
        // DrawStandardMenus lays out every row of the page it draws, empty rows too: when x and y (+0xC, +0xE) are
        // both 0 it stores the next line's x/y there (0x234BC0-0x234C68). A label of 10 characters or fewer has 0s
        // there, so opening the quit page would add a character to it ("Fullscreen" -> "Fullscreeng"). One byte
        // after the NUL keeps x non-zero.
        if (e[0xCu] == 0u && e[0xDu] == 0u)
            e[0xDu] = 1u;
    }

    bool s_haveFile = false; // the settings file holds the game's Display fields
    bool s_enabled = false, s_patched = false, s_bad = false, s_restored = false, s_quitDone = false, s_quitOk = false;
    int s_pendingOpt = -1; // our row whose label Get just ran; its ON/OFF Get comes next

    int optValue(int o)
    {
        switch (o)
        {
        case kFrameRate: return s_frameRate;
        case kMipMapping: return g_ps2xGpuMipmap.load(std::memory_order_relaxed) != 0;
        case kFullscreen: return g_ps2xFullscreen.load(std::memory_order_relaxed) != 0;
#if GTA_HAVE_GS_SCALE
        case kAntiAlias: return s_antiAlias;
#else
        case kAntiAlias: return g_ps2xAntiAlias.load(std::memory_order_relaxed) != 0;
#endif
        case kUpscale: return g_ps2xUpscale.load(std::memory_order_relaxed) != 0;
#if GTA_HAVE_GS_SCALE
        case kResolution: return s_resolution;
#endif
        case kFpsCounter: return g_showFps.load(std::memory_order_relaxed) != 0;
        case kMouseInvert: return g_ps2xMouseInvertY.load(std::memory_order_relaxed) != 0;
        case kStickAsPs2: return s_stickAsPs2;
        default: return 0;
        }
    }
    void setOpt(int o, int v)
    {
        v = std::clamp(v, kOpts[o].min, kOpts[o].max);
        switch (o)
        {
        case kFrameRate:
            s_frameRate = v;
            g_frameLimiter.store(v == 0 ? 1 : 0, std::memory_order_relaxed);
            if (!s_capGiven && v > 0)
                g_fpsCap.store(kFrameRates[v].fps, std::memory_order_relaxed);
            break;
        case kMipMapping: g_ps2xGpuMipmap.store(v, std::memory_order_relaxed); break;
        case kFullscreen: g_ps2xFullscreen.store(v, std::memory_order_relaxed); break;
#if GTA_HAVE_GS_SCALE
        case kAntiAlias: s_antiAlias = v; applyPicture(); break;
#else
        case kAntiAlias: g_ps2xAntiAlias.store(v, std::memory_order_relaxed); break;
#endif
        case kUpscale: g_ps2xUpscale.store(v, std::memory_order_relaxed); break;
#if GTA_HAVE_GS_SCALE
        case kResolution:
        {
            s_resolution = v;
            const Resolution &r = kResolutions[v];
            applyPicture();
            g_ps2xWindowSize.store(static_cast<uint32_t>(r.width) << 16 | static_cast<uint32_t>(r.height), std::memory_order_relaxed);
            break;
        }
#endif
        case kFpsCounter: g_showFps.store(v, std::memory_order_relaxed); break;
        case kMouseInvert: g_ps2xMouseInvertY.store(v, std::memory_order_relaxed); break;
        case kStickAsPs2: s_stickAsPs2 = v; break;
        default: break;
        }
    }

    // The advanced page, top to bottom, in the PC version's order.
    enum : int { kRowWidescreen = -1, kRowBack = -2 };
    constexpr int kAdvancedRows[] = {
        kFrameRate, kRowWidescreen, kMipMapping, kAntiAlias, kUpscale,
#if GTA_HAVE_GS_SCALE
        kResolution,
#endif
        kFullscreen, kFpsCounter, kRowBack,
    };
    constexpr uint32_t kAdvancedCount = sizeof(kAdvancedRows) / sizeof(kAdvancedRows[0]);
    static_assert(kAdvancedCount <= 12u, "a menu page has 12 rows");
    constexpr uint32_t kRowLegend = 4u, kRowAdvanced = 5u; // on page 4

    // Our labels and the values other than the game's own ON / OFF, in guest memory the game never touches (the
    // callback-stack area, as in gta_sa_hints.inc): kRowCount option labels, then these.
    enum Text : uint32_t { kTextAdvanced = kRowCount, kTextBack, kTextFsr, kTextFxaa, kTextX2, kTextX4, kTextX8, kTextX16, kTextFirstRate,
        kTextFirstRes = kTextFirstRate + kFrameRateCount,
#if GTA_HAVE_GS_SCALE
        kTextCount = kTextFirstRes + kResolutionCount
#else
        kTextCount = kTextFirstRes
#endif
    };
    constexpr const char *kTexts[] = {"Advanced", "Back", "FSR", "FXAA", "X2", "X4", "X8", "X16"};
    inline const char *textFor(uint32_t i)
    {
        if (i < kRowCount)
            return kOpts[i].label;
        if (i >= kTextFirstRate && i < kTextFirstRes)
            return kFrameRates[i - kTextFirstRate].text;
#if GTA_HAVE_GS_SCALE
        if (i >= kTextFirstRes)
            return kResolutions[i - kTextFirstRes].text;
#endif
        return kTexts[i - kRowCount];
    }
    constexpr uint32_t kTextSize = 16u;
    uint32_t s_texts = 0;
    inline uint32_t textAddr(uint32_t i) { return s_texts + i * kTextSize; }
    bool makeTexts(uint8_t *rdram, PS2Runtime &rt)
    {
        const uint32_t size = kTextSize * kTextCount + 0x10u;
        const uint32_t top = rt.reserveAsyncCallbackStack(size, 16u); // returned: end of the block - 0x10
        if (top == 0u)
            return false;
        s_texts = top + 0x10u - size;
        for (uint32_t i = 0; i < kTextCount; ++i)
        {
            char *p = reinterpret_cast<char *>(ram(rdram, textAddr(i)));
            std::memset(p, 0, kTextSize);
            std::strncpy(p, textFor(i), kTextSize - 1u);
        }
        return true;
    }
    // The text shown for a value of ours; 0 = the game's ON / OFF.
    uint32_t valueText(int o)
    {
        if (o == kUpscale && optValue(o) != 0)
            return textAddr(kTextFsr);
        if (o == kFrameRate)
            return textAddr(kTextFirstRate + static_cast<uint32_t>(s_frameRate));
#if GTA_HAVE_GS_SCALE
        if (o == kResolution)
            return textAddr(kTextFirstRes + static_cast<uint32_t>(s_resolution));
        if (o == kAntiAlias && s_antiAlias > 0)
            return textAddr(kTextFxaa + static_cast<uint32_t>(s_antiAlias) - 1u);
#endif
        return 0u;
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
    Snapshot s_saved;                 // what the file holds
    int s_loadedOpt[kOptCount] = {};  // our options right after the file was read at start
    int s_fileOpt[kOptCount] = {};    // what the file had for them (-1 = no line), also where the launcher's value won
    Snapshot s_lastSeen;              // last menu frame's values, and for how many frames they have not changed
    int s_restFrames = 0;
    bool s_unsaved = false;           // changed in the menu, not written yet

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
        std::filesystem::path tmp = path;
        tmp += ".tmp";
        const auto failed = [&]
        {
            std::cerr << "[gta_sa:pcmenu] could not write " << tmp << std::endl;
            s_saved = s; // try again at the next change, not on every menu frame
            s_unsaved = false;
        };
        {
            std::ofstream out(tmp, std::ios::trunc);
            if (!out)
                return failed();
            out << "; GTA San Andreas native port: Display settings, written by the game when they change.\n";
            for (int o = 0; o < kOptCount; ++o)
            {
                // A launcher value the player did not change is for this run only: the file keeps its own.
                const bool launcherValue = std::getenv(kOpts[o].env) != nullptr && s.opt[o] == s_loadedOpt[o];
                const int v = launcherValue ? s_fileOpt[o] : s.opt[o];
                if (v < 0)
                    continue;
#if GTA_HAVE_GS_SCALE
                if (o == kResolution) // as text, so the list can change
                {
                    out << kOpts[o].ini << '=' << kResolutions[v].width << 'x' << kResolutions[v].height << '\n';
                    continue;
                }
#endif
                if (o == kFrameRate) // as a number, 0 = no limit; the second line is the one of versions before 2027
                    out << kOpts[o].ini << '=' << kFrameRates[v].fps << "\nFrameLimiter=" << (v == 0 ? 1 : 0) << '\n';
                else
                    out << kOpts[o].ini << '=' << v << '\n';
            }
            for (size_t i = 0; i < kFemCount; ++i)
                out << kFemFields[i].ini << '=' << s.fem[i] << '\n';
            out.close();
            if (!out) // disk full: the old file is better than half a new one
            {
                std::filesystem::remove(tmp, ec);
                return failed();
            }
        }
        std::filesystem::rename(tmp, path, ec);
        if (ec)
            std::cerr << "[gta_sa:pcmenu] could not write " << path << ": " << ec.message() << std::endl;
        else
            s_haveFile = true;
        s_saved = s;
        s_unsaved = false;
    }

    // The saved values come back in two steps. Our own options (host switches) at start, from apply(): waiting for the
    // first menu frame left them off until the player paused, and then undid an F11 pressed before that. The game's
    // fields after the game's own init: on the first menu frame or, when the game starts without a menu (no save to
    // load), on the first gameplay frame (gta_sa_pcinput.inc).
    template <typename Fn>
    void forEachSetting(Fn &&fn) // fn(name, value); Resolution (width x height) and FrameRate: their place in the list, or left out
    {
        std::ifstream in(settingsPath());
        for (std::string line; in && std::getline(in, line);)
        {
            const size_t eq = line.find('=');
            if (line.empty() || line[0] == ';' || eq == std::string::npos)
                continue;
            const std::string name = line.substr(0, eq);
            char *rest = nullptr;
            long value = std::strtol(line.c_str() + eq + 1, &rest, 10);
            if (name == kOpts[kFrameRate].ini)
            {
                const auto *r = std::find_if(std::begin(kFrameRates), std::end(kFrameRates), [&](const FrameRate &e) { return e.fps == value; });
                if (r == std::end(kFrameRates))
                    continue;
                value = static_cast<long>(r - std::begin(kFrameRates));
            }
#if GTA_HAVE_GS_SCALE
            if (name == kOpts[kResolution].ini)
            {
                const long height = rest && *rest == 'x' ? std::strtol(rest + 1, nullptr, 10) : 0;
                const auto *r = std::find_if(std::begin(kResolutions), std::end(kResolutions),
                                             [&](const Resolution &e) { return e.width == value && e.height == height; });
                if (r == std::end(kResolutions))
                    continue;
                value = static_cast<long>(r - std::begin(kResolutions));
            }
#endif
            fn(name, value);
        }
    }

    // Launcher-set options (environment) win.
    void restoreOptions()
    {
        int restored = 0;
        std::fill(std::begin(s_fileOpt), std::end(s_fileOpt), -1);
        forEachSetting([&](const std::string &name, long v) {
            for (int o = 0; o < kOptCount; ++o)
            {
                const bool before2027 = o == kFrameRate && name == "FrameLimiter" && s_fileOpt[o] < 0; // 1 = 30, 0 = 60
                if (name != kOpts[o].ini && !before2027)
                    continue;
                s_fileOpt[o] = before2027 ? (v != 0 ? 0 : 1) : static_cast<int>(std::clamp<long>(v, kOpts[o].min, kOpts[o].max));
                if (std::getenv(kOpts[o].env) != nullptr)
                    continue;
                setOpt(o, s_fileOpt[o]);
                ++restored;
            }
        });
#if GTA_HAVE_GS_SCALE
        applyPicture(); // also when the launcher gave the values
#endif
        for (int o = 0; o < kOptCount; ++o)
            s_loadedOpt[o] = optValue(o);
        std::cout << "[gta_sa:pcmenu] settings " << (restored ? "loaded" : "not found, defaults") << " ("
                  << settingsPath().string() << "): frame rate=" << kFrameRates[s_loadedOpt[kFrameRate]].text << " mipmaps="
                  << s_loadedOpt[kMipMapping] << " fullscreen=" << s_loadedOpt[kFullscreen] << " anti-aliasing="
                  << s_loadedOpt[kAntiAlias] << " upscaling=" << s_loadedOpt[kUpscale]
#if GTA_HAVE_GS_SCALE
                  << " resolution=" << kResolutions[s_loadedOpt[kResolution]].text << " (drawn at "
                  << g_ps2xGsScale.load(std::memory_order_relaxed) << "x)"
#endif
                  << " mouse inverted=" << s_loadedOpt[kMouseInvert] << std::endl;
    }

    // A save holds its own copy of these fields, and Load Game used to bring the old ones back (and into the file).
    // Called with the loaded block (a copy, not the file) just before the game takes its values from it.
    void keepMenuSettings(uint8_t *rdram, uint32_t block)
    {
        if (!s_enabled || !s_restored || !s_haveFile)
            return;
        wr32(rdram, block + 0x120u, rd32(rdram, kFem + 0x40u));      // brightness
        ram(rdram, block + 0x124u)[0] = ram(rdram, kFem + 0x48u)[0]; // subtitles
        ram(rdram, block + 0x126u)[0] = ram(rdram, kFem + 0x4Fu)[0]; // widescreen
        ram(rdram, block + 0x130u)[0] = ram(rdram, kFem + 0x25u)[0]; // HUD
        wr32(rdram, block + 0x134u, rd32(rdram, kFem + 0x28u));      // radar
        std::cout << "[gta_sa:pcmenu] load game: kept the current Display settings" << std::endl;
    }

    // F3, F5 and F11 during play: no menu frame sees the change, and the player may close the window before the next one.
    // The game's own fields stay as they are in the file.
    void saveKeyChanges()
    {
        Snapshot now = s_saved;
        for (int o = 0; o < kOptCount; ++o)
            now.opt[o] = optValue(o);
        if (!(now == s_saved))
            saveSettings(now);
    }

    // The game has "Invert Look" off in a new game and may take it from a saved one. Ours counts; a change made in the menu becomes ours.
    void keepStick(uint8_t *rdram, bool inMenu)
    {
        static int s_last = -1;
        uint8_t &upLooksUp = ram(rdram, 0x0066C038u)[0];
        if (inMenu && s_last >= 0 && upLooksUp != s_last)
            s_stickAsPs2 = upLooksUp ? 0 : 1;
        else
            upLooksUp = s_stickAsPs2 ? 0u : 1u;
        s_last = upLooksUp;
    }

    void restoreGameFields(uint8_t *rdram) // called on every gameplay frame
    {
        keepStick(rdram, false);
#if GTA_HAVE_GS_SCALE
        followWindow();
#endif
        if (s_restored && s_unsaved) // the menu closed before the value rested
            saveSettings(snapshot(rdram));
        else if (s_restored)
            saveKeyChanges();
        if (!s_enabled || s_restored)
            return;
        s_restored = true;
        int restored = 0;
        forEachSetting([&](const std::string &name, long v) {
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
        });
        s_haveFile = restored > 0;
        s_saved = snapshot(rdram);
        std::memcpy(s_saved.opt, s_loadedOpt, sizeof(s_loadedOpt)); // an F11 since the start still counts as a change
        std::cout << "[gta_sa:pcmenu] the game's Display settings: " << restored << " restored" << std::endl;
    }

    // ---- table patch ----
    // Page 4 after gta_sa_frontend: 0 BRI, 1 SUB, 2 WIS, 3 RDR, 4 HUD, 5 = hidden FED_POS (action 0), 6-11 zero.
    // After: 0 BRI, 1 SUB, 2 RDR, 3 HUD, 4 Legend (0x1C), 5 Advanced (go to page 28), 6-11 zero.
    // Page 28: 0 = 3:FESZ_FF, 1 = 6:FEM_OK, 2-11 zero. After: kAdvancedRows.
    bool patchDisplayPage(uint8_t *rdram)
    {
        const char *expect[5] = {"FED_BRI", "FED_SUB", "FED_WIS", "FED_RDR", "FED_HUD"};
        for (uint32_t i = 0; i < 5u; ++i)
            if (!keyIs(rdram, entryAddr(kPage, i) + 1u, expect[i]))
                return false;
        if (ram(rdram, entryAddr(kPage, 1u))[0] != kActSubtitles || ram(rdram, entryAddr(kPage, 2u))[0] != kActWidescreen ||
            ram(rdram, entryAddr(kPage, 5u))[0] != 0u || !keyIs(rdram, entryAddr(kPageAdvanced, 0u) + 1u, "FESZ_FF") ||
            !keyIs(rdram, entryAddr(kPageAdvanced, 1u) + 1u, "FEM_OK"))
            return false;
        for (uint32_t i = 6u * 18u; i < 12u * 18u; ++i)
            if (ram(rdram, entryAddr(kPage, 0u))[i] != 0u || ram(rdram, entryAddr(kPageAdvanced, 0u))[i] != 0u)
                return false;

        uint8_t sub[18], wide[18], back[18];
        std::memcpy(sub, ram(rdram, entryAddr(kPage, 1u)), 18u);  // the layout of a left-aligned row
        std::memcpy(wide, ram(rdram, entryAddr(kPage, 2u)), 18u);
        std::memcpy(back, ram(rdram, entryAddr(kPageAdvanced, 1u)), 18u); // "OK": centred, action 6 = go to the target page
        const auto put = [&](uint32_t page, uint32_t idx, const uint8_t *entry, int x, int y) {
            uint8_t *e = ram(rdram, entryAddr(page, idx));
            std::memcpy(e, entry, 18u);
            const int16_t pos[2] = {static_cast<int16_t>(x), static_cast<int16_t>(y)};
            std::memcpy(e + 0xCu, pos, sizeof(pos));
            return e;
        };
        int16_t first[2]; // x, y of the first row (57, 130)
        std::memcpy(first, ram(rdram, entryAddr(kPage, 0u) + 0xCu), sizeof(first));
        constexpr int kStep = 30; // the game's own distance between rows
        std::memmove(ram(rdram, entryAddr(kPage, 2u)), ram(rdram, entryAddr(kPage, 3u)), 2u * 18u); // RDR, HUD up
        for (uint32_t i = 1u; i < 4u; ++i)
        {
            uint8_t row[18];
            std::memcpy(row, ram(rdram, entryAddr(kPage, i)), 18u);
            put(kPage, i, row, first[0], first[1] + kStep * static_cast<int>(i));
        }
        put(kPage, kRowLegend, sub, first[0], first[1] + kStep * static_cast<int>(kRowLegend))[0] = kActLegend;
        setKey(rdram, entryAddr(kPage, kRowLegend) + 1u, "MAP_LEG");
        uint8_t *adv = put(kPage, kRowAdvanced, sub, first[0], first[1] + kStep * static_cast<int>(kRowAdvanced));
        adv[0] = gta_sa_frontend::kActGoTo;
        adv[0xAu] = static_cast<uint8_t>(kPageAdvanced);
        setKey(rdram, entryAddr(kPage, kRowAdvanced) + 1u, "PCX_ADV");

        std::memcpy(ram(rdram, gta_sa_frontend::kTable + kPageAdvanced * gta_sa_frontend::kPageSize),
                    ram(rdram, gta_sa_frontend::kTable + kPage * gta_sa_frontend::kPageSize), 8u); // title "Display"
        constexpr int kAdvancedTop = 110, kAdvancedStep = 26;
        for (uint32_t i = 0; i < kAdvancedCount; ++i)
        {
            const int o = kAdvancedRows[i], y = kAdvancedTop + kAdvancedStep * static_cast<int>(i);
            if (o == kRowWidescreen)
                put(kPageAdvanced, i, wide, first[0], y);
            else if (o == kRowBack)
            {
                put(kPageAdvanced, i, back, 320, y + 10)[0xAu] = static_cast<uint8_t>(kPage);
                setKey(rdram, entryAddr(kPageAdvanced, i) + 1u, "PCX_BCK");
            }
            else
            {
                put(kPageAdvanced, i, sub, first[0], y); // action: Subtitles, so the game draws an ON / OFF value
                setKey(rdram, entryAddr(kPageAdvanced, i) + 1u, kOpts[o].key);
            }
        }
        wr32(rdram, gta_sa_frontend::kCountCachePage, 0xFFFFFFFFu); // recount the page
        return true;
    }

    // Our label for a CText::Get key that is the key field of a menu entry: its text (0 = not ours) and option (-1 = none).
    uint32_t labelForKey(uint32_t key, int &option)
    {
        option = -1;
        if (key == entryAddr(kPage, kRowAdvanced) + 1u)
            return textAddr(kTextAdvanced);
        const uint32_t first = entryAddr(kPageAdvanced, 0u) + 1u;
        if (key < first || key >= first + kAdvancedCount * 18u || (key - first) % 18u != 0u)
            return 0u;
        const int o = kAdvancedRows[(key - first) / 18u];
        if (o == kRowBack)
            return textAddr(kTextBack);
        if (o < 0)
            return 0u; // Widescreen: the game's own row
        option = o;
        return textAddr(static_cast<uint32_t>(o));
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
            std::cout << "[gta_sa:pcmenu] Display page: Legend and the Advanced page added (" << kAdvancedCount << " rows)" << std::endl;
        else
        {
            s_bad = true;
            std::cerr << "[gta_sa:pcmenu] Display page does not match v3.00; PC options not added" << std::endl;
        }
    }

    // Our option on the row under the cursor of the advanced page, or -1.
    int optAtCursor(uint8_t *rdram, uint32_t fem)
    {
        if (fem != kFem || static_cast<int8_t>(ram(rdram, kFem + gta_sa_frontend::kFemPage)[0]) != static_cast<int8_t>(kPageAdvanced))
            return -1;
        const uint32_t sel = rd32(rdram, kFem + gta_sa_frontend::kFemSel);
        return sel < kAdvancedCount && kAdvancedRows[sel] >= 0 ? kAdvancedRows[sel] : -1;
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
            int option = -1;
            if (const uint32_t label = labelForKey(key, option))
            {
                s_pendingOpt = option;
                setReturnU32(ctx, label);
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
            if (s_pendingOpt >= 0 && key >= kOnOffFirst && key < kOnOffEnd)
            {
                if (const uint32_t text = valueText(s_pendingOpt))
                {
                    s_pendingOpt = -1;
                    setReturnU32(ctx, text);
                    ctx->pc = getRegU32(ctx, 31);
                    return;
                }
                gta_sa_frontend::setReg32(ctx, 5, optValue(s_pendingOpt) ? kKeyOn : kKeyOff);
            }
            s_pendingOpt = -1;
        }
        s_textGet(rdram, ctx, rt);
    }

    int s_drawnPage = -1; // the page the menu drew last

#if GTA_HAVE_GS_SCALE
    // A higher resolution or another graphics card may not reach the level that is set: the next lower one then.
    void lowerAntiAlias()
    {
        int level = s_antiAlias;
        while (!levelFits(level))
            --level;
        if (level != s_antiAlias)
            setOpt(kAntiAlias, level);
    }
#endif

    int currentPage(uint8_t *rdram) { return static_cast<int8_t>(ram(rdram, kFem + gta_sa_frontend::kFemPage)[0]); }

    // The game calls this after every Cross (ra 0x23AA38) and Left / Right (ra 0x23ADD0, the step -1 / 1 still in s3).
    void toggleWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        // Cross on "Advanced" opened the page just now: that press must not also change the page's first row.
        if (s_patched && getRegU32(ctx, 4) == kFem && currentPage(rdram) != s_drawnPage)
        {
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        const int o = s_patched ? optAtCursor(rdram, getRegU32(ctx, 4)) : -1;
        if (o < 0)
        {
            s_toggle(rdram, ctx, rt);
            return;
        }
        constexpr uint32_t kRaLeftRight = 0x0023ADD0u;
        const bool down = getRegU32(ctx, 31) == kRaLeftRight && static_cast<int8_t>(getRegU32(ctx, 19)) < 0;
        const int first = down ? kOpts[o].max : kOpts[o].min, last = down ? kOpts[o].min : kOpts[o].max;
        int value = optValue(o) == last ? first : optValue(o) + (down ? -1 : 1);
#if GTA_HAVE_GS_SCALE
        if (o == kResolution || o == kAntiAlias)
            s_scaleGiven = false;
        while (o == kAntiAlias && !levelFits(value)) // off always fits
            value = value == last ? first : value + (down ? -1 : 1);
#endif
        if (o == kFrameRate)
            s_capGiven = false;
        setOpt(o, value);
#if GTA_HAVE_GS_SCALE
        if (o == kResolution)
        {
            ram(rdram, kFem + 0x4Fu)[0] = isWide(kResolutions[s_resolution]) ? 1u : 0u; // the game's own Widescreen setting
            lowerAntiAlias();
        }
#endif
        std::cout << "[gta_sa:pcmenu] " << kOpts[o].label << " -> " << optValue(o) << std::endl;
        ctx->pc = getRegU32(ctx, 31); // the game's toggle is skipped (it would flip Subtitles)
    }

    void drawWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        ensurePatched(rdram);
#if GTA_HAVE_GS_SCALE
        lowerAntiAlias();
        followWindow();
#endif
        if (!s_restored)
            restoreGameFields(rdram);
        else
        {
            keepStick(rdram, true);
            // Menu frames only: save when any Display setting changed (toggles, sliders, radar, F11 included).
            // A slider changes on almost every frame while its key is held: write once the values have rested for 10
            // menu frames, not on each step.
            const Snapshot now = snapshot(rdram);
            s_restFrames = now == s_lastSeen ? s_restFrames + 1 : 0;
            s_lastSeen = now;
            s_unsaved = !(now == s_saved);
            if (s_unsaved && s_restFrames >= 10)
                saveSettings(now);
        }
        s_pendingOpt = -1;
        const int page = currentPage(rdram);
        if (s_patched && s_drawnPage == static_cast<int>(kPageAdvanced) && page == static_cast<int>(kPage))
        {
            // Back or Triangle: to the Display page with the cursor on "Advanced", not to its top or to the tabs.
            constexpr uint32_t kFemInside = 0x84u; // 0 = on the tabs
            ram(rdram, kFem + kFemInside)[0] = 1u;
            wr32(rdram, kFem + gta_sa_frontend::kFemSel, kRowAdvanced);
        }
        s_drawnPage = page;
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
        restoreOptions(); // the save folder is known: the ELF is loaded before the overrides are applied
        gta_sa_start::run(); // Linux, Steam Deck, Legion Go: the start screen; nothing on Windows (gta_sa_start.inc)
        if (!makeTexts(runtime.memory().getRDRAM(), runtime))
        {
            s_bad = true;
            std::cerr << "[gta_sa:pcmenu] no guest memory for the labels; PC options not added to the Display page" << std::endl;
        }
        ensurePatched(runtime.memory().getRDRAM());
    }
}
