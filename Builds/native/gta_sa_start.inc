// The start screen: Play, Settings, Controls, Quit in the look of the game, for systems where Launcher.ps1 cannot run
// (Linux, Steam Deck, Legion Go: the game runs there under Proton). Controller, keyboard and mouse.
//
// Pictures and letters come from the player's own disc, as in Tools\builder\DiscArt.cs (the same reader in C#):
// MODELS\TXD\LOADSCS.TXD (the loading screens) and MODELS\FONTS.TXD. Nothing of the game is in here. Without these
// files there is no start screen and the game begins at once.
//
// Shown under Proton or Wine, or with PS2X_GTA_START=1; never with PS2X_GTA_START=0, in unattended tests
// (PS2X_PAD_SCRIPT_ONLY=1) or when the launcher of Windows starts the game (none of the conditions is true there).
// Settings are the rows of gta_sa_pcmenu.inc; the game writes them to its settings file once it runs.
//
// Included at the end of gta_sa_wheels.inc (raylib.h is known there). run() is called by gta_sa_pcmenu::apply on the
// window's thread, after the window has opened and before the first instruction of the game.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace gta_sa_start
{
    // ---- textures of a PS2 .TXD file ----
    struct Sheet
    {
        std::string name;
        int w = 0, h = 0, depth = 0;
        bool sent = false;               // the pixels lie as the graphics chip wants them
        size_t pixels = 0, colours = 0;  // where they are in the file
    };
    using Bytes = std::vector<uint8_t>;

    inline uint32_t u32(const Bytes &d, size_t at)
    {
        uint32_t v = 0u;
        if (at + 4u <= d.size())
            std::memcpy(&v, d.data() + at, 4u);
        return v;
    }

    inline Bytes readFile(const std::filesystem::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        return in ? Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) : Bytes();
    }

    inline std::vector<Sheet> sheetsOf(const Bytes &d)
    {
        std::vector<Sheet> found;
        if (d.size() < 28u || u32(d, 0) != 0x16u)
            return found;
        for (size_t at = 24u + u32(d, 16), next = 0; at + 12u <= d.size() && u32(d, at) == 0x15u; at = next)
        {
            next = at + 12u + u32(d, at + 4u);
            const size_t end = std::min(next, d.size());
            size_t p = at + 12u;
            p += 12u + u32(d, p + 4u); // "PS2" and the filter
            Sheet s;
            for (size_t i = p + 12u; i < end && i < p + 12u + u32(d, p + 4u) && d[i] != 0u; ++i)
                s.name += static_cast<char>(d[i]);
            p += 12u + u32(d, p + 4u);
            p += 12u + u32(d, p + 4u); // the name of the mask
            const size_t head = p + 24u; // the size and kind, inside the block with all the rest
            p = head + u32(d, p + 16u);
            s.w = static_cast<int>(u32(d, head));
            s.h = static_cast<int>(u32(d, head + 4u));
            s.depth = static_cast<int>(u32(d, head + 8u));
            s.sent = (u32(d, head + 12u) & 0x20000u) != 0u;
            if ((s.depth != 4 && s.depth != 8) || s.w < 8 || s.h < 8 || s.w > 1024 || s.h > 1024)
                continue;
            s.pixels = p + 12u + (s.sent ? 0x50u : 0u);
            s.colours = p + 12u + u32(d, head + 48u) + (s.sent ? 0x50u : 0u);
            if (s.colours + (s.depth == 8 ? 1024u : 64u) <= end && s.pixels + static_cast<size_t>(s.w) * s.h * s.depth / 8u <= end)
                found.push_back(s);
        }
        return found;
    }

    // 4 bits: read as PSMT4, sent as a PSMCT16 picture of half the width and height. A page holds 32 blocks, a block 4 columns.
    inline size_t fourBitPlace(int w, int x, int y, bool &high)
    {
        static const int kBlocks[32] = {0, 2, 8, 10, 1, 3, 9, 11, 4, 6, 12, 14, 5, 7, 13, 15,
                                        16, 18, 24, 26, 17, 19, 25, 27, 20, 22, 28, 30, 21, 23, 29, 31};
        static const int kSent[16] = {0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27};
        static const int kSeen[8] = {0, 8, 32, 40, 64, 72, 96, 104};
        static const std::vector<int> sentAt = [] { // halfword of a page -> x + y * 64 in the picture that was sent
            std::vector<int> p(4096);
            for (int py = 0; py < 64; ++py)
                for (int px = 0; px < 64; ++px)
                    p[static_cast<size_t>(kBlocks[(py >> 3) * 4 + (px >> 4)] * 128 + ((py & 7) >> 1) * 32 + (py & 1) * 4 + kSent[px & 15])] = px + py * 64;
            return p;
        }();
        const int column = (y & 15) >> 2, lower = (y & 3) >> 1, turn = (column & 1) != lower ? 4 : 0;
        const int nibble = column * 128 + (y & 1) * 16 + lower + kSeen[(x & 7) ^ turn] + ((x >> 3) & 3) * 2; // in its block
        const int at = sentAt[static_cast<size_t>(kBlocks[((y & 127) >> 4) * 4 + ((x & 127) >> 5)] * 128 + (nibble >> 2))];
        high = (nibble & 1) != 0;
        return static_cast<size_t>((((at >> 6) + (y >> 7) * 64) * (w >> 1) + (at & 63) + (x >> 7) * 64) * 2 + ((nibble >> 1) & 1));
    }

    inline size_t eightBitPlace(int w, int x, int y)
    {
        const int block = (y & ~15) * w + (x & ~15) * 2, swap = (((y + 2) >> 2) & 1) * 4;
        const int row = (((y & ~3) >> 1) + (y & 1)) & 7, column = row * w * 2 + ((x + swap) & 7) * 4;
        return static_cast<size_t>(block + column + ((y >> 1) & 1) + ((x >> 2) & 2));
    }

    inline Bytes rgbaOf(const Bytes &d, const Sheet &s)
    {
        Bytes out(static_cast<size_t>(s.w) * s.h * 4u);
        const size_t size = static_cast<size_t>(s.w) * s.h * s.depth / 8u;
        for (int y = 0; y < s.h; ++y)
            for (int x = 0; x < s.w; ++x)
            {
                const size_t flat = static_cast<size_t>(y) * s.w + x;
                bool high = (x & 1) != 0;
                const size_t place = s.depth == 8 ? (s.sent ? eightBitPlace(s.w, x, y) : flat)
                                                  : (s.sent ? fourBitPlace(s.w, x, y, high) : flat / 2u);
                uint32_t i = place < size ? d[s.pixels + place] : 0u;
                if (s.depth == 8)
                    i = (i & 0xE7u) | (i & 8u) << 1 | (i & 16u) >> 1; // the palette of 256 colours lies in blocks of 8
                else
                    i = high ? i >> 4 : i & 15u;
                const uint8_t *c = d.data() + s.colours + i * 4u;
                uint8_t *o = out.data() + flat * 4u;
                o[0] = c[0];
                o[1] = c[1];
                o[2] = c[2];
                o[3] = static_cast<uint8_t>(std::min(255, c[3] * 255 / 128)); // 128 is opaque on the PS2
            }
        return out;
    }

    // ---- words in the letters of the game ----
    enum Font { kLogo, kGothic, kPlain, kFontCount }; // the logo's block letters, the names of the places, the subtitles
    constexpr int kCellW = 32, kCellH = 40;

    struct Alphabet { Bytes alpha; int w = 0; };
    struct Word { Texture2D t{}; float x0 = 0.0f, w = 0.0f, h = 0.0f; }; // in pixels of the letters' sheet

    struct Art
    {
        Bytes pictures;
        std::vector<Sheet> list;
        Alphabet sheet[2];
        std::map<std::pair<int, std::string>, Word> words;
    };

    inline bool loadArt(Art &art, const std::filesystem::path &models)
    {
        const Bytes fonts = readFile(models / "FONTS.TXD");
        for (const Sheet &s : sheetsOf(fonts))
        {
            const int k = s.name == "font1" ? 0 : s.name == "font2" ? 1 : -1;
            if (k < 0)
                continue;
            const Bytes p = rgbaOf(fonts, s);
            art.sheet[k].w = s.w;
            art.sheet[k].alpha.resize(p.size() / 4u);
            for (size_t i = 0; i < art.sheet[k].alpha.size(); ++i)
                art.sheet[k].alpha[i] = p[i * 4u + 3u];
        }
        art.pictures = readFile(models / "TXD" / "LOADSCS.TXD");
        for (const Sheet &s : sheetsOf(art.pictures))
            if (s.name != "loadsc0") // the page with the small print
                art.list.push_back(s);
        std::shuffle(art.list.begin(), art.list.end(), std::mt19937(std::random_device{}()));
        return art.sheet[0].w > 0 && art.sheet[1].w > 0 && !art.list.empty();
    }

    inline int cellOf(Font font, char c)
    {
        if (font != kLogo)
            return c > ' ' && c < 127 ? c - 32 : -1;
        if (c >= '0' && c <= '9')
            return 144 + (c - '0');
        if (c == ':')
            return 154;
        const int l = std::tolower(static_cast<unsigned char>(c));
        return l >= 'a' && l <= 'z' ? 155 + (l - 'a') : -1;
    }

    // A word once as a white picture with a black edge, several times as large as on the sheet; the colour comes at drawing.
    inline const Word &wordOf(Art &art, Font font, const std::string &text)
    {
        const auto key = std::make_pair(static_cast<int>(font), text);
        const auto it = art.words.find(key);
        if (it != art.words.end())
            return it->second;
        const int fine = font == kPlain ? 2 : 3, edge = font == kPlain ? 3 : 7;
        const Alphabet &a = art.sheet[font == kGothic ? 1 : 0];
        const auto alphaAt = [&](int cell, int x, int y) -> int {
            if (x < 0 || y < 0 || x >= kCellW || y >= kCellH)
                return 0;
            const size_t at = static_cast<size_t>((cell >> 4) * kCellH + y) * a.w + (cell & 15) * kCellW + x;
            return at < a.alpha.size() ? a.alpha[at] : 0;
        };
        struct Letter { int cell, first, at, w; };
        std::vector<Letter> letters;
        int w = 0;
        for (const char c : text)
        {
            const int cell = cellOf(font, c);
            int first = kCellW, last = -1;
            for (int x = 0; cell >= 0 && x < kCellW; ++x)
                for (int y = 0; y < kCellH; ++y)
                    if (alphaAt(cell, x, y) > 60)
                    {
                        first = std::min(first, x);
                        last = x;
                    }
            if (last < 0)
            {
                w += 10;
                continue;
            }
            letters.push_back({cell, first, w, last - first + 1});
            w += last - first + 1 + (font == kLogo ? 1 : 2);
        }
        const int wide = (w + 2) * fine + 2 * edge, high = kCellH * fine + 2 * edge;
        std::vector<float> ink(static_cast<size_t>(wide) * high, 0.0f);
        for (const Letter &g : letters)
            for (int y = 0; y < kCellH * fine; ++y)
                for (int x = -fine; x < (g.w + 1) * fine; ++x)
                {
                    const float sx = (x + 0.5f) / fine - 0.5f, sy = (y + 0.5f) / fine - 0.5f;
                    const int ix = static_cast<int>(std::floor(sx)), iy = static_cast<int>(std::floor(sy));
                    const float fx = sx - ix, fy = sy - iy;
                    const float top = alphaAt(g.cell, g.first + ix, iy) * (1 - fx) + alphaAt(g.cell, g.first + ix + 1, iy) * fx;
                    const float low = alphaAt(g.cell, g.first + ix, iy + 1) * (1 - fx) + alphaAt(g.cell, g.first + ix + 1, iy + 1) * fx;
                    const float v = std::clamp(((top * (1 - fy) + low * fy) / 255.0f - 0.5f) * 2.6f + 0.5f, 0.0f, 1.0f);
                    const int px = g.at * fine + x + edge;
                    if (px >= 0 && px < wide)
                    {
                        float &to = ink[static_cast<size_t>(y + edge) * wide + px];
                        to = std::max(to, v);
                    }
                }
        // The edge: the largest value within a circle, drawn outwards from the pixels that have ink.
        std::vector<float> around = ink;
        std::vector<std::pair<int, int>> reach;
        for (int y = -edge; y <= edge; ++y)
            for (int x = -edge; x <= edge; ++x)
                if (x * x + y * y <= edge * edge)
                    reach.emplace_back(x, y);
        for (int y = 0; y < high; ++y)
            for (int x = 0; x < wide; ++x)
            {
                const float v = ink[static_cast<size_t>(y) * wide + x];
                if (v <= 0.0f)
                    continue;
                for (const auto &[rx, ry] : reach)
                {
                    const int nx = x + rx, ny = y + ry;
                    if (nx >= 0 && ny >= 0 && nx < wide && ny < high)
                    {
                        float &to = around[static_cast<size_t>(ny) * wide + nx];
                        to = std::max(to, v);
                    }
                }
            }
        Bytes p(static_cast<size_t>(wide) * high * 4u, 0u);
        for (size_t i = 0; i < ink.size(); ++i)
            if (around[i] > 0.0f)
            {
                p[i * 4u] = p[i * 4u + 1u] = p[i * 4u + 2u] = static_cast<uint8_t>(255.0f * ink[i] / around[i]);
                p[i * 4u + 3u] = static_cast<uint8_t>(255.0f * around[i]);
            }
        Word word;
        Image image{p.data(), wide, high, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
        word.t = LoadTextureFromImage(image);
        GenTextureMipmaps(&word.t);
        SetTextureFilter(word.t, TEXTURE_FILTER_TRILINEAR);
        word.x0 = static_cast<float>(edge) / fine;
        word.w = static_cast<float>(wide) / fine;
        word.h = static_cast<float>(high) / fine;
        return art.words.emplace(key, word).first->second;
    }

    // ---- the pages ----
    struct Row
    {
        std::string name;
        std::function<std::string()> value; // empty: no value
        std::function<void(int)> step;      // -1, +1
    };
    struct Input { bool up = false, down = false, left = false, right = false, ok = false, back = false, mouse = false, click = false; };

    inline int padInUse()
    {
        for (int i = 0; i < 4; ++i)
            if (IsGamepadAvailable(i))
                return i;
        return -1;
    }

    // SteamOS shows every device as an Xbox controller.
    inline bool padHasLetters(int pad)
    {
        std::string n = pad >= 0 && GetGamepadName(pad) ? GetGamepadName(pad) : "";
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (const char *word : {"xbox", "x-box", "xinput", "steam", "microsoft", "legion"})
            if (n.find(word) != std::string::npos)
                return true;
        return false;
    }

    inline Input readInput(int pad, bool &keysLast)
    {
        static int s_held = 0;          // direction that is held, and when it counts again
        static double s_again = 0.0;
        Input in;
        const bool anyKey = IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_RIGHT) ||
                            IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_SPACE) || IsKeyPressed(KEY_ESCAPE) ||
                            IsKeyPressed(KEY_BACKSPACE);
        const Vector2 move = GetMouseDelta();
        in.mouse = move.x != 0.0f || move.y != 0.0f;
        in.click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
        in.ok = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_SPACE);
        in.back = IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_BACKSPACE) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT);
        int dir = IsKeyDown(KEY_UP) ? 1 : IsKeyDown(KEY_DOWN) ? 2 : IsKeyDown(KEY_LEFT) ? 3 : IsKeyDown(KEY_RIGHT) ? 4 : 0;
        bool padUsed = false;
        if (pad >= 0)
        {
            const float x = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_X), y = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_Y);
            const auto held = [&](int b) { return IsGamepadButtonDown(pad, b); };
            const int d = held(GAMEPAD_BUTTON_LEFT_FACE_UP) || y < -0.6f ? 1 : held(GAMEPAD_BUTTON_LEFT_FACE_DOWN) || y > 0.6f ? 2
                        : held(GAMEPAD_BUTTON_LEFT_FACE_LEFT) || x < -0.6f ? 3 : held(GAMEPAD_BUTTON_LEFT_FACE_RIGHT) || x > 0.6f ? 4 : 0;
            const bool ok = IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN) || IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_MIDDLE_RIGHT);
            const bool back = IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT) || IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_UP);
            padUsed = d != 0 || ok || back;
            dir = dir ? dir : d;
            in.ok = in.ok || ok;
            in.back = in.back || back;
        }
        if (dir != s_held || (dir && GetTime() >= s_again))
        {
            s_again = GetTime() + (dir != s_held ? 0.42 : 0.13);
            in.up = dir == 1;
            in.down = dir == 2;
            in.left = dir == 3;
            in.right = dir == 4;
            s_held = dir;
        }
        if (padUsed)
            keysLast = false;
        else if (anyKey || in.click)
            keysLast = true;
        return in;
    }

    struct Help { const char *what, *ps, *xbox, *keys; };
    constexpr Help kFoot[] = {
        {"Move", "Left stick", "Left stick", "W A S D"}, {"Look around", "Right stick", "Right stick", "Mouse"},
        {"Sprint", "Cross", "A", "Left Shift"}, {"Jump, climb", "Square", "X", "Space"},
        {"Fire, punch", "Circle", "B", "Left mouse"}, {"Aim", "R1", "RB", "Right mouse"},
        {"Change weapon", "L2, R2", "LT, RT", "Q, E"}, {"Get in", "Triangle", "Y", "F"},
        {"Crouch", "L3", "Left stick in", "C"}, {"Look behind", "R3", "Right stick in", "Middle mouse"},
        {"Phone, action", "L1", "LB", "Tab"}, {"Camera", "Share", "View", "V"}, {"Pause", "Options", "Menu", "Esc"},
    };
    constexpr Help kCar[] = {
        {"Accelerate", "Cross", "A", "W"}, {"Brake, reverse", "Square", "X", "S"},
        {"Steer", "Left stick", "Left stick", "A, D"}, {"Handbrake", "R1", "RB", "Space"},
        {"Fire", "Circle", "B", "Left mouse"}, {"Second weapon", "L1", "LB", "Left Ctrl"},
        {"Look left, right", "L2, R2", "LT, RT", "Q, E"}, {"Horn", "L3", "Left stick in", "H"},
        {"Radio", "D-pad up, down", "D-pad up, down", "Mouse wheel"}, {"Side mission", "R3", "Right stick in", "2"},
        {"Get out", "Triangle", "Y", "F"}, {"Camera", "Share", "View", "V"},
    };

    inline Color faded(Color c, float a)
    {
        c.a = static_cast<unsigned char>(c.a * std::clamp(a, 0.0f, 1.0f));
        return c;
    }

    struct Screen
    {
        Art art;
        std::vector<Row> settings;
        std::string note; // bottom left

        float u = 1.0f, width = 0.0f; // one unit is 1/700 of the height
        Texture2D now{}, before{};
        size_t next = 0;
        double since = -100.0;

        // height: of a letter's cell. align 0 left, 1 right. Returns the width.
        float say(Font font, const std::string &text, float x, float y, float height, Color colour, int align = 0)
        {
            const Word &w = wordOf(art, font, text);
            const float k = height / kCellH, wide = w.w * k, left = align ? x - wide + w.x0 * k : x - w.x0 * k;
            DrawTexturePro(w.t, {0, 0, static_cast<float>(w.t.width), static_cast<float>(w.t.height)},
                           {left * u, (y - w.x0 * k) * u, wide * u, w.h * k * u}, {0, 0}, 0.0f, colour);
            return wide - 2.0f * w.x0 * k;
        }
        void showNext()
        {
            if (before.id)
                UnloadTexture(before);
            before = now;
            const Sheet &s = art.list[next++ % art.list.size()];
            Bytes p = rgbaOf(art.pictures, s);
            for (size_t i = 3; i < p.size(); i += 4u)
                p[i] = 255u;
            Image image{p.data(), s.w, s.h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
            now = LoadTextureFromImage(image);
            SetTextureFilter(now, TEXTURE_FILTER_BILINEAR);
            SetTextureWrap(now, TEXTURE_WRAP_CLAMP);
            since = GetTime();
        }
        void picture(const Texture2D &t, double age, float alpha) const // 4:3, at the right edge, slowly nearer
        {
            if (!t.id)
                return;
            const float zoom = 1.0f + 0.07f * static_cast<float>(std::min(age, 11.0) / 11.0);
            const float w = 700.0f * 4.0f / 3.0f, zw = w * zoom, zh = 700.0f * zoom;
            DrawTexturePro(t, {0, 0, static_cast<float>(t.width), static_cast<float>(t.height)},
                           {(width - w - (zw - w) / 2) * u, (700.0f - zh) / 2 * u, zw * u, zh * u}, {0, 0}, 0.0f, faded(WHITE, alpha));
        }
        void background(bool dark)
        {
            if (GetTime() - since > 9.0)
                showNext();
            const double age = GetTime() - since;
            const float in = static_cast<float>(std::min(age / 1.4, 1.0));
            const Color black{10, 11, 13, 255};
            ClearBackground(black);
            if (in < 1.0f)
                picture(before, age + 9.0, 1.0f);
            picture(now, age, before.id ? in : 1.0f);
            const float solid = std::max(width - 933.0f, 200.0f);
            DrawRectangleRec({0, 0, solid * u + 1.0f, 700.0f * u}, black);
            DrawRectangleGradientH(static_cast<int>(solid * u), 0, static_cast<int>(235.0f * u), GetScreenHeight(), black, faded(black, 0.0f));
            DrawRectangleGradientV(0, static_cast<int>(590.0f * u), GetScreenWidth(), GetScreenHeight() - static_cast<int>(590.0f * u),
                                   faded(black, 0.0f), faded(black, 0.85f));
            if (dark)
                DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), faded(black, 0.82f));
        }

        // true: play. false: quit.
        bool show()
        {
            enum Page { kHome, kSettings, kControls } page = kHome;
            const std::vector<std::string> home = {"play", "settings", "controls", "quit"};
            const Color blue{172, 203, 241, 255}, grey{170, 174, 180, 255};
            int at = 0;
            bool keysLast = false, leave = false, play = false;
            double left = 0.0;
            const double began = GetTime();
            while (true)
            {
                if (WindowShouldClose())
                    return false;
                u = GetScreenHeight() / 700.0f;
                width = GetScreenWidth() / std::max(u, 0.01f);
                const int pad = padInUse();
                Input in = readInput(pad, keysLast);
#ifdef GTA_START_TEST
                testInput(in);
#endif
                if (leave || GetTime() - began < 0.3)
                    in = Input{};
                const Vector2 m = GetMousePosition();
                const float mx = m.x / u, my = m.y / u;
                const auto rowsOf = [&](Page p) { return p == kHome ? static_cast<int>(home.size()) : p == kSettings ? static_cast<int>(settings.size()) + 1 : 1; };
                int count = rowsOf(page);
                const auto top = [&](int i) { return page == kHome ? (i == 0 ? 184.0f : 220.0f + i * 58.0f) : page == kSettings ? 150.0f + i * 58.0f : 632.0f; };
                const auto high = [&](int i) { return page == kHome && i == 0 ? 74.0f : 46.0f; };
                bool over = false;
                for (int i = 0; i < count && (in.mouse || in.click); ++i)
                    if (mx > 20.0f && mx < (page == kSettings ? 820.0f : 260.0f) && my >= top(i) - 4.0f && my < top(i) + high(i) + 4.0f)
                    {
                        at = i;
                        over = true;
                    }
                if (in.click && over)
                    in.ok = true;
                if (in.up)
                    at = (at + count - 1) % count;
                if (in.down)
                    at = (at + 1) % count;
                const auto go = [&](Page p, int row) { page = p; at = row; count = rowsOf(p); };
                if (page == kHome)
                {
                    if (in.ok && (at == 0 || at == 3))
                    {
                        leave = true;
                        play = at == 0;
                        left = GetTime();
                    }
                    else if (in.ok)
                        go(at == 1 ? kSettings : kControls, 0);
                }
                else if (in.back || (in.ok && at == count - 1))
                    go(kHome, page == kSettings ? 1 : 2);
                else if (page == kSettings && at < count - 1 && (in.left || in.right || in.ok))
                    settings[static_cast<size_t>(at)].step(in.left ? -1 : 1);

                BeginDrawing();
                background(page != kHome);
                const auto item = [&](const std::string &text, int i) {
                    const float h = high(i) * (i == at ? 1.12f : 1.0f);
                    say(kLogo, text, 42.0f, top(i) - (h - high(i)) / 2, h, i == at ? WHITE : blue);
                };
                if (page == kHome)
                    for (int i = 0; i < count; ++i)
                        item(home[static_cast<size_t>(i)], i);
                else
                {
                    say(kGothic, page == kSettings ? "Settings" : "Controls", 42.0f, 40.0f, 78.0f, WHITE);
                    item("back", count - 1);
                }
                if (page == kSettings)
                    for (int i = 0; i + 1 < count; ++i)
                    {
                        item(settings[static_cast<size_t>(i)].name, i);
                        say(kLogo, settings[static_cast<size_t>(i)].value(), 480.0f, top(i), 46.0f, i == at ? WHITE : blue);
                    }
                if (page == kControls)
                {
                    const bool letters = padHasLetters(pad), keys = pad < 0 || keysLast;
                    const auto table = [&](const char *head, const Help *rows, size_t n, float x) {
                        say(kLogo, head, x, 142.0f, 40.0f, WHITE);
                        for (size_t i = 0; i < n; ++i)
                        {
                            const float y = 192.0f + static_cast<float>(i) * 33.0f;
                            say(kPlain, rows[i].what, x, y, 27.0f, blue);
                            say(kPlain, keys ? rows[i].keys : letters ? rows[i].xbox : rows[i].ps, x + 210.0f, y, 27.0f, WHITE);
                        }
                    };
                    table("on foot", kFoot, std::size(kFoot), 42.0f);
                    table("in a car", kCar, std::size(kCar), std::min(width * 0.5f + 10.0f, 600.0f));
                    // The mods beside "back": D-pad up or down held, then one more button (kCombos in gta_sa_mods.inc).
                    say(kPlain, keys ? "Mods: Insert menu (on foot), F9 phone, F7 vehicles, F10 first person" : letters ? "Mods, D-pad up held: A menu, Y phone, LB vehicles, B first person" : "Mods, D-pad up held: Cross menu, Triangle phone, L1 vehicles, Circle first person", 190.0f, 634.0f, 22.0f, grey);
                    say(kPlain, keys ? "F6 sleep and save, F8 look and snow, B high beams, comma and period turn signals" : letters ? "D-pad down held: X sleep and save, Y look, B high beams, LB, RB turn signals" : "D-pad down held: Square sleep and save, Triangle look, Circle beams, L1, R1 signals", 190.0f, 660.0f, 22.0f, grey);
                }
                if (page == kHome)
                    say(kPlain, note, 42.0f, 652.0f, 22.0f, grey);
                if (leave)
                    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), faded(BLACK, static_cast<float>((GetTime() - left) / 0.5)));
                else if (GetTime() - began < 0.6)
                    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), faded(BLACK, 1.0f - static_cast<float>((GetTime() - began) / 0.6)));
#ifdef GTA_START_TEST
                testFrame();
#endif
                EndDrawing();
                if (leave && GetTime() - left > 0.55)
                {
                    // The button that said "play" must not reach the game.
                    const bool held = IsKeyDown(KEY_ENTER) || IsKeyDown(KEY_KP_ENTER) || IsKeyDown(KEY_SPACE) || IsMouseButtonDown(MOUSE_BUTTON_LEFT) ||
                                      (pad >= 0 && (IsGamepadButtonDown(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN) || IsGamepadButtonDown(pad, GAMEPAD_BUTTON_MIDDLE_RIGHT)));
                    if (!held || GetTime() - left > 3.0)
                        return play;
                }
            }
        }
        void unload()
        {
            for (auto &w : art.words)
                UnloadTexture(w.second.t);
            if (now.id)
                UnloadTexture(now);
            if (before.id)
                UnloadTexture(before);
        }
    };

    inline bool wanted()
    {
        const auto value = [](const char *name) { const char *e = std::getenv(name); return std::string(e ? e : ""); };
        const std::string start = value("PS2X_GTA_START");
        if (!start.empty())
            return start[0] != '0';
        if (value("PS2X_PAD_SCRIPT_ONLY") == "1")
            return false;
#if defined(_WIN32)
        return !value("STEAM_COMPAT_DATA_PATH").empty() || !value("WINEPREFIX").empty(); // Proton, Wine
#else
        return true;
#endif
    }

    // Opens the screen in a fitting window and puts the window back afterwards. false: the player wants to quit.
    inline bool open(Screen &screen)
    {
        const int w = GetScreenWidth(), h = GetScreenHeight(), monitor = GetCurrentMonitor();
        const Vector2 place = GetWindowPosition();
        const int mw = GetMonitorWidth(monitor), mh = GetMonitorHeight(monitor);
        const Vector2 corner = GetMonitorPosition(monitor);
        // A handheld's screen is filled; elsewhere a window of its own size, as the launcher of Windows.
        const int nw = mh <= 1000 ? mw : std::min(mw * 4 / 5, 1280), nh = mh <= 1000 ? mh : nw * 700 / 1180;
        if (mw > 0 && mh > 0)
        {
            SetWindowSize(nw, nh);
            SetWindowPosition(static_cast<int>(corner.x) + (mw - nw) / 2, static_cast<int>(corner.y) + (mh - nh) / 2);
        }
        const bool play = screen.show();
        screen.unload();
        while (GetCharPressed() != 0) {}
        while (GetKeyPressed() != 0) {}
        BeginDrawing();
        ClearBackground(BLACK);
        EndDrawing();
        if (play && mw > 0 && mh > 0)
        {
            SetWindowSize(w, h);
            SetWindowPosition(static_cast<int>(place.x), static_cast<int>(place.y));
        }
        return play;
    }

#ifndef GTA_START_TEST
    inline std::vector<Row> settingRows()
    {
        namespace menu = gta_sa_pcmenu;
        const auto turn = [](int o) { return [o](int by) {
            const int low = menu::kOpts[o].min, n = menu::kOpts[o].max - low + 1;
            menu::setOpt(o, low + (menu::optValue(o) - low + by + n) % n);
        }; };
        const auto onOff = [](int o, int on) { return [o, on] { return std::string(menu::optValue(o) == on ? "on" : "off"); }; };
        std::vector<Row> rows;
        rows.push_back({"frame rate", [] {
            std::string text = menu::kFrameRates[menu::optValue(menu::kFrameRate)].text;
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text; }, turn(menu::kFrameRate)});
#if GTA_HAVE_GS_SCALE
        rows.push_back({"resolution", [] { return std::string(menu::kResolutions[menu::optValue(menu::kResolution)].text); }, turn(menu::kResolution)});
        rows.push_back({"smooth edges", [] {
            static const char *const kNames[] = {"off", "low", "2x", "4x", "8x", "16x"};
            return std::string(kNames[std::clamp(menu::optValue(menu::kAntiAlias), 0, 5)]); }, turn(menu::kAntiAlias)});
#endif
        rows.push_back({"full screen", onOff(menu::kFullscreen, 1), turn(menu::kFullscreen)});
        rows.push_back({"fps number", onOff(menu::kFpsCounter, 1), turn(menu::kFpsCounter)});
        rows.push_back({"stick up looks", [] { return std::string(menu::optValue(menu::kStickAsPs2) ? "down" : "up"); }, turn(menu::kStickAsPs2)});
        return rows;
    }

    void run()
    {
        if (!wanted())
            return;
        Screen screen;
        const std::filesystem::path models = PS2Runtime::getIoPaths().elfDirectory / "MODELS";
        if (!loadArt(screen.art, models))
        {
            std::cout << "[gta_sa:start] no pictures in " << models.string() << ", the game begins at once" << std::endl;
            return;
        }
        screen.settings = settingRows();
        screen.note = "PC port of the PS2 version";
        std::cout << "[gta_sa:start] start screen, " << screen.art.list.size() << " pictures" << std::endl;
        const bool play = open(screen);
        std::cout << "[gta_sa:start] " << (play ? "play" : "quit") << std::endl;
        if (!play)
        {
            CloseWindow();
            std::cout.flush();
            std::_Exit(0);
        }
    }
#endif
} // namespace gta_sa_start
