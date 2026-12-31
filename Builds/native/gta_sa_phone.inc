// gta_sa_phone.inc - the phone of the extras (F9, or D-pad up held + Triangle): a mobile phone of the early nineties on the screen instead of a
// list, a call of a moment before an order, and CJ with his own phone in his hand meanwhile. What an order does is phone() in gta_sa_mods.inc,
// which calls this file: frame() on every tick, list() while the phone is open, draw() after the picture. All drawing and letters are our own.
//
// PS2X_GTA_PHONE_HAND=0   CJ keeps his hands down
// PS2X_GTA_PHONE_BEEP=n   the sound of a key, a number of the game's script sounds (097A); 0 = none
//
// Game memory (SLUS_209.46 v3.00):
//   0729       "use the mobile phone", 1 = take it out, 0 = put it away (0x4D27C0). The game does the same in its own calls (MAIN.SCM 0x2FA4D and
//              0x2FE5E): load model 330, 0729 1 ... 0729 0, model 330 no longer needed. The weapon in his hand is put aside and given back by the task.
//   ped        +0x4B4 his mind, there +4 the five main tasks; the fourth is the one the script commands give (0x1FA4C0, 0x460050)
//   the task   type 0x640; +0x1D = it was told to end (0x422E20). A command given in the same moment as the one before finds no task yet and does nothing:
//              so frame() looks until the task is gone, and says it again if it was not told
//   subtitles  the text on the screen 0x7C3320, empty = none (0x2A9700, drawn by 0x2AEE90: from 0.76 of the height on, 0.23 to 0.96 of the width)

namespace gta_sa_phone
{
#if defined(GTA_TOUR_SHOTS)
namespace detail
{
    using namespace gta_sa_mods::detail;

    constexpr uint32_t kSubtitle = 0x007C3320u, kShowSubtitles = 0x007004E8u, kPhoneModel = 330u, kPhoneTask = 0x640u;
    constexpr double kCallTime = 1.3;
    inline std::atomic<int> s_clock{0};                               // minutes since midnight, in the game
    inline std::atomic<bool> s_calling{false}, s_subtitle{false};

    // ---- the letters of the display: five dots wide, seven high, the first row in the highest bits ----
    struct Letter { char c; uint64_t dots; };
    inline constexpr Letter kLetters[] = {
        {'E', 0x7E10F421Full}, {'M', 0x4775AC631ull}, {'B', 0x7A31F463Eull}, {'T', 0x7C8421084ull}, {'P', 0x7A31F4210ull}, {'F', 0x7E10F4210ull}, {'H', 0x4631FC631ull}, {'S', 0x3E107043Eull},
        {'a', 0x000E0BE2Full}, {'b', 0x421E8C63Eull}, {'c', 0x000F8420Full}, {'d', 0x042F8C62Full}, {'e', 0x000E8FE0Eull}, {'f', 0x1928E2108ull}, {'g', 0x000F8BC2Eull}, {'h', 0x421E8C631ull},
        {'i', 0x100C2108Eull}, {'j', 0x080610A4Cull}, {'k', 0x4212A6292ull}, {'l', 0x30842108Eull}, {'m', 0x001AAD6B5ull}, {'n', 0x001E8C631ull}, {'o', 0x000E8C62Eull}, {'p', 0x001E8FA10ull},
        {'r', 0x0016CC210ull}, {'s', 0x000F8383Eull}, {'t', 0x211C42126ull}, {'u', 0x00118C66Dull}, {'v', 0x00118C544ull}, {'x', 0x001151151ull}, {'z', 0x001F1111Full}, {'0', 0x3A33AE62Eull},
        {'1', 0x11842108Eull}, {'2', 0x3A211111Full}, {'3', 0x78217043Eull}, {'4', 0x08CA97C42ull}, {'5', 0x7E1E0862Eull}, {'6', 0x3A10F462Eull}, {'7', 0x7C2222108ull}, {'8', 0x3A317462Eull},
        {'9', 0x3A317842Eull}, {'$', 0x11F4717C4ull}, {'/', 0x042222210ull}, {':', 0x008401080ull}, {'.', 0x00000018Cull}, {'-', 0x0000F8000ull}, {'*', 0x02AEFBAA0ull}, {'#', 0x295F57D4Aull},
        {'y', 0x00118BC2Eull}, {'q', 0x000F8BC21ull}, {'w', 0x00118D6AAull}
    };
    inline int widthOf(const char *t, int dot) { return (6 * static_cast<int>(std::strlen(t)) - 1) * dot; }
    inline void letters(const char *t, int x, int y, int dotX, int dotY, Color c)
    {
        for (; *t != 0; ++t, x += 6 * dotX)
            for (const Letter &l : kLetters)
                if (l.c == *t)
                {
                    for (int row = 0; row < 7; ++row)
                        for (int col = 0, line = static_cast<int>(l.dots >> (5 * (6 - row))) & 31; col < 5; ++col)
                        {
                            int end = col;
                            while (end < 5 && (line >> (4 - end) & 1) != 0)
                                ++end;
                            if (end > col)
                                DrawRectangle(x + col * dotX, y + row * dotY, (end - col) * dotX, dotY, c), col = end;
                        }
                    break;
                }
    }

    // ---- CJ's own phone ----
    inline uint32_t orderedTask(const uint8_t *m, uint32_t ped) // what a script told him to do, 0 = nothing
    {
        const uint32_t mind = validPtr(ped) ? rd<uint32_t>(m, ped + 0x4B4u) : 0u, task = validPtr(mind) ? rd<uint32_t>(m, mind + 0x10u) : 0u;
        return validPtr(task) ? task : 0u;
    }
    inline bool isPhone(const uint8_t *m, uint32_t task) // the kind of a task is what its method +0x18 gives back: jr ra, li v0, kind
    {
        const uint32_t methods = task != 0 ? rd<uint32_t>(m, task) : 0u, kind = validPtr(methods) ? rd<uint32_t>(m, methods + 0x18u) : 0u;
        return validPtr(kind) && rd<uint32_t>(m, kind) == 0x03E00008u && rd<uint32_t>(m, kind + 4u) == (0x24020000u | kPhoneTask);
    }
    // A piece no order has to wait for: s.quick counts them.
    inline void quick(State &s, std::function<void(Code &)> make, bool first)
    {
        ++s.quick;
        Piece p{std::move(make), [&s](const Results &) { s.quick -= s.quick > 0 ? 1 : 0; }, 0.0};
        if (first)
            s.pieces.push_front(std::move(p));
        else
            s.pieces.push_back(std::move(p));
    }
    inline void putAway(State &s, int32_t handle, double now)
    {
        s.handNext = now + 0.25;
        quick(s, [handle](Code &c) { c.op(0x0729).i32(static_cast<uint32_t>(handle)).i8(0).op(0x0249).shortest(kPhoneModel); }, true);
    }
    inline void hand(const uint8_t *m, State &s, int32_t handle, bool ready, bool moving, bool open, double now)
    {
        static const bool on = setting("PS2X_GTA_PHONE_HAND", 1) != 0;
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed), task = orderedTask(m, ped);
        const bool his = isPhone(m, task);
        if (s.hand == 0)
        {
            // Only while he stands there with nothing else to do: a mission, a door, a vehicle or a call of the story keeps what it told him. Not
            // with the view out of his own eyes, the phone would be in front of them.
            if (!on || !open || !ready || !moving || handle == 0 || s.mission || s.firstPerson || !validPtr(ped) || task != 0 || (rd<uint32_t>(m, ped + kPedFlags) & (kDucking | 1u)) != 1u)
                return;
            s.hand = 1;
            s.handTask = 0;
            quick(s, [handle](Code &c) { c.op(0x0247).shortest(kPhoneModel).op(0x038B).op(0x0729).i32(static_cast<uint32_t>(handle)).i8(1); }, false);
            if (logging())
                std::fprintf(stderr, "[mods] phone in his hand: wanted\n");
            return;
        }
        if (his && s.handTask == 0)
        {
            s.handTask = task;
            if (logging())
                std::fprintf(stderr, "[mods] phone in his hand: yes\n");
        }
        if (s.hand == 1)
        {
            if (open && ready && !s.mission)
                return;
            s.hand = 2;
            s.handSince = s.handSeen = now;
            if (handle != 0 && (!his || task == s.handTask)) // a call of the story took the place of ours: that one goes on
                putAway(s, handle, now);
            if (logging())
                std::fprintf(stderr, "[mods] phone in his hand: told to put it away\n");
        }
        s.nextWeapons = std::max(s.nextWeapons, now + 0.3); // his weapon comes back to his hand first: not on his back for that moment
        if (!moving)
            s.handSince = s.handSeen = now; // the pause menu: nothing goes on
        else if (his && task == s.handTask)
        {
            s.handSeen = now;
            if (rd<uint8_t>(m, task + 0x1Du) == 0 && s.quick == 0 && now >= s.handNext && handle != 0)
            {
                putAway(s, handle, now);
                if (logging())
                    std::fprintf(stderr, "[mods] phone in his hand: told once more\n");
            }
            if (now - s.handSince > 8.0)
            {
                s.hand = 0;
                std::fprintf(stderr, "[mods] phone in his hand: STILL THERE after 8 s\n");
            }
        }
        else if (s.quick > 0)
            s.handSeen = now; // what he was told is still on its way
        else if (now - s.handSeen > 0.5)
        {
            s.hand = 0;
            if (logging())
                std::fprintf(stderr, "[mods] phone in his hand: gone\n");
        }
    }
    inline void beep(const uint8_t *m, State &s)
    {
        static const int sound = setting("PS2X_GTA_PHONE_BEEP", 1056); // the count before a race: one short tone, always loaded (0x58F884: sound 44 of the menus)
        float at[3];
        if (sound > 0 && s.quick < 2 && position(m, at))
            quick(s, [x = at[0], y = at[1], z = at[2]](Code &c) { c.op(0x097A).f(x).f(y).f(z).shortest(sound); }, false);
    }
}

// Game thread, on every tick, also in scenes and in the pause menu. ready: CJ is on foot and the player has him.
inline void frame(const uint8_t *m, gta_sa_mods::detail::State &s, int32_t handle, bool ready, bool moving, double now)
{
    using namespace detail;
    s_clock.store(rd<uint8_t>(m, kHour) * 60 + rd<uint8_t>(m, kMinute), std::memory_order_relaxed);
    s_subtitle.store(rd<uint8_t>(m, kSubtitle) != 0 && (rd<uint8_t>(m, kShowSubtitles) != 0 || std::memcmp(m + kSubtitle, "~z~", 3) != 0), std::memory_order_relaxed);
    const bool open = s_menuOpen.load(std::memory_order_relaxed) && s_menuKind.load(std::memory_order_relaxed) == 2;
    if (!open && s.callRow >= 0) // closed by a scene, a walk, the pause menu: nothing was ordered, nothing is paid
    {
        s.callRow = -1;
        if (logging())
            std::fprintf(stderr, "[mods] call broken off\n");
    }
    if (s.callRow < 0)
        s_calling.store(false, std::memory_order_relaxed);
    if (s.script == 0 && s.pieces.empty())
        s.quick = 0;
    hand(m, s, handle, ready, moving, open, now);
}

// Game thread, while the phone is open and CJ is on foot where he opened it.
inline void list(const uint8_t *m, gta_sa_mods::detail::State &s, int32_t handle, int keys, double now)
{
    using namespace detail;
    const size_t under = s.pieces.size() + (s.script != 0 ? 1u : 0u); // on their way: orders, and what no order has to wait for
    const bool free = under <= s.quick;
    s.fighters = s.fighters && !free;
    static bool s_told = false;
    if (!s_told)
    {
        s_told = true;
        note(byPad("Cross = call   Circle = hang up", "Enter = call   F9 = hang up"), 4.0);
    }
    const bool begins = s.mission && !s.listMission;
    if (begins || ((keys & (kShop | kPhone | kMods)) != 0 && !s.fighters)) // not while two for a bet are looked for: their marks would stay on the radar
    {
        if (logging())
            std::fprintf(stderr, "[mods] phone closed%s\n", begins ? ": a mission begins" : "");
        gta_sa_mods2::closed(s);
        closeShop(s);
        return;
    }
    if (s.callRow < 0) // during a call no key but the red one does anything
    {
        const int step = ((keys & kDown) != 0 ? 1 : 0) - ((keys & kUp) != 0 ? 1 : 0), row = (s_menuRow.load(std::memory_order_relaxed) + step + kPhoneCount) % kPhoneCount;
        if (step != 0 && logging())
            std::fprintf(stderr, "[mods] row %d\n", row);
        s_menuRow.store(row, std::memory_order_relaxed);
        if (step != 0 || (keys & kEnter) != 0)
            beep(m, s);
        if ((keys & kEnter) != 0 && free)
        {
            const Offer &o = kPhoneList[row];
            if (s_money.load(std::memory_order_relaxed) < o.price)
                note("Not enough money");
            else if (s.mission && !inMissionToo(o.model))
                note("Not during a mission");
            else
            {
                const bool call = o.model != 0 && o.model != 12; // he eats and drinks what he has
                s.callRow = row;
                s.callUntil = now + (call ? kCallTime : 0.0);
                s_calling.store(call, std::memory_order_relaxed);
                if (logging() && call)
                    std::fprintf(stderr, "[mods] calling: %s\n", o.name);
            }
        }
    }
    if (s.callRow < 0 || now < s.callUntil || s.script != 0 || !s.pieces.empty())
        return;
    const Offer &o = kPhoneList[s.callRow];
    s.callRow = -1;
    s_calling.store(false, std::memory_order_relaxed);
    if (logging())
        std::fprintf(stderr, "[mods] order: %s\n", o.name);
    if (s_money.load(std::memory_order_relaxed) < o.price)
        return note("Not enough money");
    s.fighters = o.model == 13;
    phone(m, s, handle, o);
}

// Window thread, after the picture (x, y, w, h). The drawing is 380 x 470 units, the body of the phone 160 x 392 of them.
inline void draw(float x, float y, float w, float h, int keys)
{
    using namespace detail;
    static float s_out = 0.0f, s_aside = 0.0f; // 0 = below the picture, 1 = up; 1 = beside the money, above a subtitle
    static double s_last = 0.0, s_litUntil = 0.0;
    static int s_row = 0, s_top = 0, s_lit = -1;
    const double now = seconds();
    const float step = static_cast<float>(std::min(now - s_last, 0.1) / 0.25);
    s_last = now;
    const int row = s_menuRow.load(std::memory_order_relaxed);
    const bool open = s_menuOpen.load(std::memory_order_acquire) && s_menuKind.load(std::memory_order_relaxed) == 2, aside = s_subtitle.load(std::memory_order_relaxed);
    if (open && s_out <= 0.0f)
        s_top = 0, s_lit = -1, s_aside = aside ? 1.0f : 0.0f;
    s_out = std::clamp(s_out + (open ? step : -step), 0.0f, 1.0f);
    s_aside = std::clamp(s_aside + (aside ? step : -step), 0.0f, 1.0f);
    if (!open && !s_playing.load(std::memory_order_relaxed)) // not over the pause menu
        s_out = 0.0f;
    if (s_out <= 0.0f)
        return;
    const bool calling = s_calling.load(std::memory_order_relaxed);
    if (open)
    {
        s_row = row;
        s_top = std::clamp(s_top, row - 3, row);
        const int lit = (keys & (kShop | kPhone | kMods)) != 0 ? 2 : calling ? -1 : (keys & kEnter) != 0 ? 0 : (keys & kUp) != 0 ? 1 : (keys & kDown) != 0 ? 7 : -1;
        if (lit >= 0)
            s_lit = lit, s_litUntil = now + 0.18;
    }

    // Where: at the bottom right. A subtitle can be as wide as that corner: then the phone moves up, and to the left of the money.
    const auto soft = [](float t) { return t * t * (3.0f - 2.0f * t); };
    const float u = std::max(0.6f * h / 392.0f, 0.79f), side = soft(s_aside);
    const float right = (1.0f - side) * (x + w - 0.03f * h) + side * (x + 0.785f * w), bottom = y + h * (0.975f - 0.23f * side), left = std::floor(right - 270.0f * u);
    const float high = bottom - 462.0f * u, top = std::floor(high + (1.0f - soft(s_out)) * (y + h - high - 6.0f * u));
    constexpr Color kDark{0x2C, 0x2C, 0x2C, 255}, kPanel{0x44, 0x44, 0x44, 255}, kEdge{0x5E, 0x5E, 0x5E, 255}, kGreen{0x97, 0xC4, 0x59, 255}, kInk{0x17, 0x34, 0x04, 255},
        kPale{0xEA, 0xF3, 0xDE, 255}, kWhite{0xEF, 0xEF, 0xEF, 255}, kCall{0x3B, 0x6D, 0x11, 255}, kEnd{0xA3, 0x2D, 0x2D, 255};
    const auto box = [&](float bx, float by, float bw, float bh, float corner, Color c) {
        DrawRectangleRounded(Rectangle{left + bx * u, top + by * u, bw * u, bh * u}, 2.0f * corner / std::min(bw, bh), 8, c);
    };
    const auto bar = [&](float bx, float by, float bw, float bh, Color c) {
        DrawRectangleRec(Rectangle{std::floor(left + bx * u), std::floor(top + by * u), std::max(1.0f, std::floor(bw * u + 0.5f)), std::max(1.0f, std::floor(bh * u + 0.5f))}, c);
    };
    const auto px = [&](float bx) { return static_cast<int>(std::floor(left + bx * u)); };
    const auto text = [&](const char *t, int tx, float middle, int dotX, int dotY, Color c) { letters(t, tx, static_cast<int>(top + middle * u - 3.5f * static_cast<float>(dotY)), dotX, dotY, c); };

    box(232, 6, 14, 92, 6, kEdge);
    box(233.5f, 7.5f, 11, 89, 5, kDark);
    box(110, 70, 160, 392, 18, kEdge);
    box(111.5f, 71.5f, 157, 389, 17, kDark);
    box(118, 78, 144, 376, 13, kPanel);
    for (int i = 0; i < 3; ++i)
        box(160, 88.0f + 6.0f * static_cast<float>(i), 60, 3, 1.5f, kDark);
    box(124, 112, 132, 122, 5, kDark);
    bar(129, 117, 122, 112, kGreen);

    // The display: the letters are whole dots of the screen, narrow ones, so that the longest line (Body armour, $200) fits.
    const int dotX = std::max(1, static_cast<int>(1.275f * u)), dotY = std::max(1, static_cast<int>(1.6f * u + 0.5f));
    char t[32];
    for (int i = 0; i < 4; ++i)
        bar(133.0f + 4.6f * static_cast<float>(i), 129.0f - 3.0f * static_cast<float>(i), 3.2f, 3.5f + 3.0f * static_cast<float>(i), kInk);
    const int clock = s_clock.load(std::memory_order_relaxed);
    std::snprintf(t, sizeof(t), "%02d:%02d", clock / 60 % 24, clock % 60);
    text(t, px(190) - widthOf(t, dotX) / 2, 125.5f, dotX, dotY, kInk);
    bar(226, 121, 19, 10, kInk);
    bar(245, 124, 2, 4, kInk);
    bar(227.2f, 122.2f, 16.6f, 7.6f, kGreen);
    for (int i = 0; i < 3; ++i)
        bar(228.4f + 5.0f * static_cast<float>(i), 123.4f, 4, 5.2f, kInk);
    bar(130, 134.5f, 120, 0.9f, kInk);
    if (calling)
    {
        const char *const name = kPhoneList[s_row].name;
        text(name, px(190) - widthOf(name, dotX) / 2, 159, dotX, dotY, kInk);
        std::snprintf(t, sizeof(t), "calling%.*s", 1 + static_cast<int>(std::fmod(now * 3.0, 3.0)), "...");
        text(t, px(190) - widthOf("calling...", dotX) / 2, 186, dotX, dotY, kInk);
    }
    else
        for (int i = 0; i < 4 && s_top + i < kPhoneCount; ++i)
        {
            const Offer &o = kPhoneList[s_top + i];
            const bool chosen = s_top + i == s_row;
            const float line = 136.5f + 18.5f * static_cast<float>(i);
            if (chosen)
                bar(130, line, 120, 17.5f, kInk);
            if (o.model == 0 || o.model == 12)
                std::snprintf(t, sizeof(t), "x%d", (o.model == 0 ? s_meals : s_drinks).load(std::memory_order_relaxed));
            else if (o.model == 5)
                std::snprintf(t, sizeof(t), "%s", s_job.load(std::memory_order_relaxed) > 0 ? "stop" : "start");
            else if (o.price == 0)
                std::snprintf(t, sizeof(t), "free");
            else
                std::snprintf(t, sizeof(t), "$%d", o.price);
            text(o.name, px(132), line + 8.75f, dotX, dotY, chosen ? kPale : kInk);
            text(t, px(248) - widthOf(t, dotX), line + 8.75f, dotX, dotY, chosen ? kPale : kInk);
        }
    bar(130, 210.8f, 120, 0.9f, kInk);
    std::snprintf(t, sizeof(t), "$%d", s_money.load(std::memory_order_relaxed));
    text(t, px(132), 220, dotX, dotY, kInk);
    std::snprintf(t, sizeof(t), "%d/%d", s_row + 1, kPhoneCount);
    text(t, px(248) - widthOf(t, dotX), 220, dotX, dotY, kInk);

    // The keys: 2 = up, 8 = down, the green one calls, the red one closes.
    static constexpr const char *kKeys[12] = {"", "2", "", "4", "5", "6", "7", "8", "9", "*", "0", "#"};
    const int bigX = std::max(1, static_cast<int>(2.0f * u + 0.5f)), bigY = std::max(1, static_cast<int>(2.4f * u + 0.5f));
    for (int i = 0; i < 12; ++i)
    {
        const float kx = 128.0f + 43.0f * static_cast<float>(i % 3), ky = 246.0f + 45.0f * static_cast<float>(i / 3), cx = kx + 19.0f, cy = ky + 18.0f;
        const bool lit = i == s_lit && now < s_litUntil;
        const Color ink = lit ? kInk : kWhite;
        box(kx, ky, 38, 36, 6, lit ? kGreen : i == 0 ? kCall : i == 2 ? kEnd : kDark);
        if (i == 0) // a receiver taken off
            box(cx - 6, cy - 11, 5, 22, 2, ink), box(cx - 6, cy - 11, 11, 7, 2, ink), box(cx - 6, cy + 4, 11, 7, 2, ink);
        else if (i == 2) // and one put down
            box(cx - 11, cy - 5, 22, 5, 2, ink), box(cx - 11, cy - 5, 7, 11, 2, ink), box(cx + 4, cy - 5, 7, 11, 2, ink);
        else
            text(kKeys[i], px(cx) - widthOf(kKeys[i], bigX) / 2, cy, bigX, bigY, ink);
    }
    text("grove tel 92", px(190) - widthOf("grove tel 92", dotX) / 2, 436, dotX, dotY, kWhite);
}
#endif
} // namespace gta_sa_phone
