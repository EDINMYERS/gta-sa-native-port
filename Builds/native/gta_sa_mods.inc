// gta_sa_mods.inc - extras that are not in the PS2 game, asked for by the owner of this port. Own code: the PC mods with these
// ideas cannot run here (they change the PC program), nothing of them is used.
//
//   F6  sleep: the picture fades, eight hours pass, health is full again (on foot, not while the police is after CJ)
//   F7  on foot: buy a vehicle. In a vehicle: change colour, wheels, nitro, hydraulics, repair. Arrows, Enter, F7 = close
//   F8  the fresher look (gta_sa_look.inc), then the same with snow, then off again. Off at the start: the colours are those of the game
//   F9  phone: food, armour, mechanic, taxi home, pizza deliveries     F10  first-person view (on foot, in vehicles, swimming)
//   After sleeping the game's own save page opens. "Park here" in the F7 menu of a vehicle keeps it at that place (own file).
//   by itself: weapons that CJ does not hold are on his back and hip; people in the street stop to talk, take a call or fight; now and then somebody is robbed; after an
//   arrest CJ sits in a cell for a while before he is let out.
// PS2X_GTA_MODS=0 turns all of it off. Parts: PS2X_GTA_MODS_LOOK, _WEAPONS, _PEOPLE, _JAIL (seconds, 0 = off), _LOG=1.
//
// How: like the world tour (gta_sa_tour.inc), with the game's own script commands. A piece of script code lives in a free script
// slot only until it is through (one frame, a few for a fade) and is then taken out of the game's list: a saved game must
// never contain it, because its code does not lie in the script file.
// How many values each command takes was read from the game's own scripts (MAIN.SCM).
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#if defined(GTA_TOUR_SHOTS)
#include "gta_sa_look.inc"
#include "runtime/input_manager.h"
#endif

// The second file of extras, gta_sa_mods2.inc: it uses the helpers below and is called at five places.
namespace gta_sa_mods::detail { struct State; }
namespace gta_sa_mods2
{
inline void keys();
inline void draw(float x, float y, float w, float h);
inline void reset(uint8_t *m);
inline bool inHouse();
inline float wayTo(const uint8_t *m, int32_t handle, const float (&at)[3]);
inline void closed(gta_sa_mods::detail::State &s);
inline void tidy(gta_sa_mods::detail::State &s);
inline void hideMarks(uint8_t *m, const gta_sa_mods::detail::State &s);
inline std::vector<uint32_t> oldMarks(const uint8_t *m);
inline bool choose(const uint8_t *m, gta_sa_mods::detail::State &s, int what, int price);
inline void frame(uint8_t *m, gta_sa_mods::detail::State &s, bool run, double passed, double now);
inline bool idle(uint8_t *m, gta_sa_mods::detail::State &s, bool onFoot, double passed, double now);
inline bool missionOn(const uint8_t *m);
inline bool mission(uint8_t *m, gta_sa_mods::detail::State &s, bool onFoot, double now);
inline void rebuildAll(uint8_t *m);
inline void tidy(gta_sa_mods::detail::State &s);
}
// The third one, gta_sa_phone.inc: the phone on the screen and in CJ's hand, and the call before an order.
namespace gta_sa_phone
{
inline void draw(float x, float y, float w, float h, int keys);
inline void frame(const uint8_t *m, gta_sa_mods::detail::State &s, int32_t handle, bool ready, bool moving, double now);
inline void list(const uint8_t *m, gta_sa_mods::detail::State &s, int32_t handle, int keys, double now);
}

namespace gta_sa_mods
{
#if defined(GTA_TOUR_SHOTS)
namespace detail
{
    using gta_sa_tour::detail::Code;
    using gta_sa_tour::detail::isSlot;
    using gta_sa_tour::detail::kActiveScripts;
    using gta_sa_tour::detail::kBars;
    using gta_sa_tour::detail::kBaseIp;
    using gta_sa_tour::detail::kCode;
    using gta_sa_tour::detail::kControlsOff;
    using gta_sa_tour::detail::kFreeScripts;
    using gta_sa_tour::detail::kIp;
    using gta_sa_tour::detail::kLocals;
    using gta_sa_tour::detail::kName;
    using gta_sa_tour::detail::kPlayerPed;
    using gta_sa_tour::detail::kPlayerState;
    using gta_sa_tour::detail::kSlotCount;
    using gta_sa_tour::detail::kWake;
    using gta_sa_tour::detail::playerHandle;
    using gta_sa_tour::detail::rd;
    using gta_sa_tour::detail::validPtr;
    using gta_sa_tour::detail::wr;

    constexpr uint32_t kTimeMs = 0x0066C19Cu, kUserPause = 0x0066C1BCu, kHour = 0x0066BF2Cu, kMinute = 0x0066BF30u;
    constexpr uint32_t kPedWeapons = 0x5E0u, kPedActiveSlot = 0x758u, kPedFlags = 0x4A4u, kDucking = 0x04000000u;
    constexpr uint32_t kCondition = 0xC5u, kArea = 0x2Fu; // of a script (0x307920 writes it), of an entity (0 = outside)
    constexpr uint32_t kPedPool = 0x0066C098u, kPedSize = 0x810u;
    constexpr uint32_t kObjectPool = 0x0066C0A4u, kObjectSize = 0x19Cu, kAttachedTo = 0xFCu, kBrightness = 0x12Cu, kObjectType = 0x138u;

    inline int setting(const char *name, int normal)
    {
        const char *v = std::getenv(name);
        return v && *v ? std::atoi(v) : normal;
    }
    inline double seconds() { return gta_sa_tour::detail::seconds(); }
    inline bool logging()
    {
        static const bool on = setting("PS2X_GTA_MODS_LOG", 0) != 0;
        return on;
    }

    // ---- the mod menu (Insert): every mod on or off, kept beside the settings of the port ----
    enum Mod { kModAll, kModWeapons, kModShop, kModSleep, kModPhone, kModFuel, kModSignals, kModHelmet, kModView, kModHouses, kModBets, kModPeople, kModJail, kModTired, kModBoom, kModDestroy, kModClouds, kModLook, kModFps, kModCount };
    struct ModRow { const char *key, *variable; };
    // A variable of the environment decides the state at the start of one run; the menu can still change it.
    inline constexpr ModRow kModRows[kModCount] = {{"All", nullptr}, {"Weapons", "PS2X_GTA_MODS_WEAPONS"}, {"Vehicles", nullptr}, {"Sleep", nullptr}, {"Phone", nullptr}, {"Fuel", "PS2X_GTA_MODS_FUEL"},
        {"Signals", "PS2X_GTA_MODS_SIGNALS"}, {"Helmet", "PS2X_GTA_MODS_HELMET"}, {"FirstPerson", nullptr}, {"Houses", "PS2X_GTA_MODS_HOUSES"}, {"Bets", "PS2X_GTA_MODS_BETS"}, {"People", "PS2X_GTA_MODS_PEOPLE"},
        {"Jail", nullptr}, {"Tired", nullptr}, {"Explosions", "PS2X_GTA_MODS_BOOM"}, {"Destroy", "PS2X_GTA_MODS_DESTROY"}, {"Clouds", nullptr}, {"Look", nullptr}, {"Fps", nullptr}};
    inline std::atomic<bool> s_mod[kModCount];
    inline bool on(int mod) { return s_mod[kModAll].load(std::memory_order_relaxed) && s_mod[mod].load(std::memory_order_relaxed); }

    // ---- pieces of script code, one after the other ----
    struct Results // the script's first four variables, and whether its last condition was true
    {
        int32_t i[4];
        bool yes;
        float f(int n) const { float v; std::memcpy(&v, &i[n], 4); return v; }
    };
    struct Piece
    {
        std::function<void(Code &)> make;
        std::function<void(const Results &)> done;
        double pause = 0; // before the next piece
    };
    struct State
    {
        std::deque<Piece> pieces;
        uint32_t script = 0, codeSize = 0;
        double notBefore = 0, scriptSince = 0, after = 0;
        std::function<void(const Results &)> done;
        uint32_t lastTime = 0;
        bool busy = false; // a scene of ours (sleep, jail, shop) runs
        // weapons on the body
        int32_t shown[3] = {}, objects[3] = {};
        float above[3] = {};
        double nextWeapons = 0;
        // people
        double nextPeople = 0;
        int32_t met[12] = {};
        uint32_t metAt = 0;
        // arrest
        bool arrested = false;
        double freeSince = 0, jailLeft = 0, lastTick = 0;
        float outside[3] = {}; int outsideArea = 0;
        int32_t officer = 0; // who opens the cell
        // shop
        int32_t bought = 0;
        uint32_t paint = 0;
        // phone, job, events
        int stop = -1, stops = 0;            // pizza: where to, how many are done
        double timeLeft = 0, nextTired = 0, nextEvent = 0, eventLeft = 0, nextLook = 0;
        int32_t blip = 0, thief = 0, victim = 0;
        bool firstPerson = false;
        uint32_t random = 0x2F6E2B1u;
        int waitingKeys = 0;
        double keysUntil = 0;
        double lastPlaying = -10;
        std::vector<uint8_t> asleep; // see lieDown()
        uint32_t asleepAt = 0;
        double menuSince = 0;
        bool swept = false;
        float listAt[3] = {}; // where CJ was when a list opened
        bool closing = false; // a list was closed by a scene or the pause menu
        bool mission = false; // one runs: nothing of ours but what cannot be in its way
        // the phone, gta_sa_phone.inc
        bool listMission = false, fighters = false; // a mission ran when the list opened; two for a bet are being looked for
        int callRow = -1; // what is being ordered, -1 = nothing
        double callUntil = 0;
        size_t quick = 0; // pieces no order has to wait for
        int hand = 0; // his own phone: 1 he holds it, 2 he puts it away
        uint32_t handTask = 0;
        double handSince = 0, handSeen = 0, handNext = 0;
    };
    // Vehicles left at a place for good. They outlive a loaded game, so they are not part of State.
    struct Parked { int model = 0, first = 0, second = 0; float x = 0, y = 0, z = 0, heading = 0; int32_t handle = 0; };
    inline std::vector<Parked> &parked()
    {
        static std::vector<Parked> v;
        return v;
    }
    inline std::string parkedFile()
    {
        const std::filesystem::path &card = PS2Runtime::getIoPaths().mcRoot; // next to the settings of the port
        return card.empty() ? std::string() : (card.parent_path() / "gta_sa_parked_vehicles.txt").string();
    }
    inline void loadParked()
    {
        const std::string name = parkedFile();
        std::FILE *f = name.empty() ? nullptr : std::fopen(name.c_str(), "r");
        Parked p;
        while (f && parked().size() < 8u && std::fscanf(f, "%d %d %d %f %f %f %f", &p.model, &p.first, &p.second, &p.x, &p.y, &p.z, &p.heading) == 7)
            if (p.model >= 400 && p.model <= 611)
                parked().push_back(p);
        if (f)
            std::fclose(f);
    }
    inline void saveParked()
    {
        const std::string name = parkedFile();
        if (std::FILE *f = name.empty() ? nullptr : std::fopen(name.c_str(), "w"))
        {
            for (const Parked &p : parked())
                std::fprintf(f, "%d %d %d %.2f %.2f %.2f %.1f\n", p.model, p.first, p.second, p.x, p.y, p.z, p.heading);
            std::fclose(f);
        }
    }
    inline State &state()
    {
        static State s;
        return s;
    }
    inline uint32_t dice(State &s, uint32_t sides)
    {
        s.random = s.random * 1664525u + 1013904223u;
        return (s.random >> 8) % sides;
    }

    inline bool alive(const uint8_t *m, uint32_t script)
    {
        uint32_t s = rd<uint32_t>(m, kActiveScripts);
        for (uint32_t n = 0; n < kSlotCount && isSlot(s); ++n, s = rd<uint32_t>(m, s))
            if (s == script)
                return std::memcmp(m + s + kName, "mods", 5) == 0;
        return false;
    }
    // What the game does with a script that ends: out of the active list, into the free one.
    inline void remove(uint8_t *m, uint32_t s)
    {
        const uint32_t next = rd<uint32_t>(m, s), before = rd<uint32_t>(m, s + 4u), free = rd<uint32_t>(m, kFreeScripts);
        if (before != 0)
            wr<uint32_t>(m, before, next);
        else
            wr<uint32_t>(m, kActiveScripts, next);
        if (next != 0)
            wr<uint32_t>(m, next + 4u, before);
        wr<uint32_t>(m, s, free);
        wr<uint32_t>(m, s + 4u, 0u);
        if (free != 0)
            wr<uint32_t>(m, free + 4u, s);
        wr<uint32_t>(m, kFreeScripts, s);
        m[s + gta_sa_tour::detail::kActive] = 0u;
    }
    inline void add(State &s, std::function<void(Code &)> make, std::function<void(const Results &)> done = {}, double pause = 0)
    {
        s.pieces.push_back({std::move(make), std::move(done), pause});
    }
    // A menu is open: it may be the save page, and everything in the game's list goes into the file. So a piece that is not through is
    // taken out with all it knows and goes on, in a new slot, when the game does.
    inline void lieDown(uint8_t *m, State &s)
    {
        if (s.script == 0 || !alive(m, s.script))
            return;
        s.asleep.assign(m + s.script, m + s.script + gta_sa_tour::detail::kSlotSize);
        s.asleepAt = s.script;
        remove(m, s.script);
        s.script = 0;
    }
    inline void getUp(uint8_t *m, State &s, double now)
    {
        const uint32_t script = s.asleep.empty() ? 0u : gta_sa_tour::detail::startScript(m);
        if (script == 0)
            return;
        std::memcpy(m + script + kName, s.asleep.data() + kName, s.asleep.size() - kName); // not the two links before the name
        for (const uint32_t at : {kBaseIp, kIp})
            wr<uint32_t>(m, script + at, rd<uint32_t>(m, script + at) - s.asleepAt + script);
        s.script = script;
        s.scriptSince = now;
        s.asleep.clear();
    }
    // The object of a handle, 0 = there is none (any more).
    inline uint32_t objectOf(const uint8_t *m, int32_t handle)
    {
        const uint32_t pool = rd<uint32_t>(m, kObjectPool), index = static_cast<uint32_t>(handle) >> 8;
        if (handle <= 0 || !validPtr(pool) || index >= rd<uint32_t>(m, pool + 8u))
            return 0;
        const uint32_t first = rd<uint32_t>(m, pool), flags = rd<uint32_t>(m, pool + 4u), object = first + index * kObjectSize;
        return validPtr(flags) && rd<uint8_t>(m, flags + index) == (handle & 0xFF) && validPtr(object) ? object : 0u;
    }
    // The person of a handle is there and on foot. Who sits in a vehicle is never asked to talk, to phone or to fight.
    inline bool walks(const uint8_t *m, int32_t handle)
    {
        const uint32_t pool = rd<uint32_t>(m, kPedPool), index = static_cast<uint32_t>(handle) >> 8;
        if (handle <= 0 || !validPtr(pool) || index >= rd<uint32_t>(m, pool + 8u))
            return false;
        const uint32_t ped = rd<uint32_t>(m, pool) + index * kPedSize, flags = rd<uint32_t>(m, pool + 4u);
        return validPtr(flags) && rd<uint8_t>(m, flags + index) == (handle & 0xFF) && validPtr(ped) && (rd<uint8_t>(m, ped + kPedFlags + 1u) & 1u) == 0;
    }
    // Two different ones on foot among those that the game found; the others are its own again.
    inline std::pair<int32_t, int32_t> twoWalkers(const uint8_t *m, State &s, const Results &r)
    {
        int32_t found[2] = {0, 0};
        int n = 0;
        for (int i = 0; i < 3; ++i)
        {
            const int32_t one = r.i[i];
            if (n < 2 && walks(m, one) && (n == 0 || one != found[0]))
                found[n++] = one;
            else if (one > 0 && (n == 0 || one != found[0]) && (n < 2 || one != found[1]))
                add(s, [one](Code &c) { c.op(0x01C2).i32(static_cast<uint32_t>(one)); });
        }
        if (n == 1)
            add(s, [one = found[0]](Code &c) { c.op(0x01C2).i32(static_cast<uint32_t>(one)); });
        return n == 2 ? std::make_pair(found[0], found[1]) : std::make_pair(0, 0);
    }
    // A script lets a person go (0x30B470, from 01C2): a driver's car then gets a new way from where it stands (0x1E0A50). One that
    // drives along the lanes without physics keeps the time of its old stretch, so it stood up to 20 m further on at once, often on
    // top of another car. Whom a piece of ours lets go drives on as before: with the mark for that (+0x4B0, bit 4) the game only counts him out.
    inline PS2Runtime::RecompiledFunction s_letGo = nullptr;
    inline void letGoWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t ped = getRegU32(ctx, 4), script = getRegU32(ctx, 18);
        if (getRegU32(ctx, 31) != 0x00319148u || !validPtr(ped) || !validPtr(script) || std::memcmp(rdram + script + kName, "mods", 5) != 0 ||
            (rd<uint8_t>(rdram, ped + kPedFlags + 1u) & 1u) == 0)
        {
            s_letGo(rdram, ctx, rt);
            return;
        }
        const ps2x_checkpoint::Hold hold; // the mark is for this call only
        const uint8_t before = rd<uint8_t>(rdram, ped + 0x4B0u);
        wr<uint8_t>(rdram, ped + 0x4B0u, static_cast<uint8_t>(before | 0x10u));
        s_letGo(rdram, ctx, rt);
        wr<uint8_t>(rdram, ped + 0x4B0u, static_cast<uint8_t>((rd<uint8_t>(rdram, ped + 0x4B0u) & ~0x10u) | (before & 0x10u)));
    }
    // 0 = saved games are written and loaded as before 2026-12-27, for tests.
    inline bool cleanSaves()
    {
        static const bool on = setting("PS2X_GTA_MODS_CLEANSAVES", 1) != 0;
        return on;
    }
    // Weapons that an older version left in a saved game: every save wrote the ones on CJ's body, and a loaded one hangs in the air
    // where he saved. The file has only objects of type 2, and of the scripts that make such ones only missions make weapons:
    // so nothing is taken while a mission runs.
    inline std::vector<int32_t> looseWeapons(const uint8_t *m, const State &s)
    {
        std::vector<int32_t> found;
        const uint32_t pool = rd<uint32_t>(m, kObjectPool), ped = rd<uint32_t>(m, kPlayerPed);
        if (!cleanSaves() || !validPtr(pool) || !validPtr(ped) || gta_sa_tour::detail::missionRuns(m))
            return found;
        const uint32_t first = rd<uint32_t>(m, pool), flags = rd<uint32_t>(m, pool + 4u), size = std::min(rd<uint32_t>(m, pool + 8u), 1000u);
        for (uint32_t i = 0; validPtr(first) && validPtr(flags) && i < size; ++i)
        {
            const uint32_t object = first + i * kObjectSize, model = rd<uint16_t>(m, object + 0x22u), mark = rd<uint8_t>(m, flags + i), hangsOn = rd<uint32_t>(m, object + kAttachedTo);
            const int32_t handle = static_cast<int32_t>(i << 8 | mark);
            if ((mark & 0x80u) == 0 && ((model >= 346u && model <= 362u) || model == 372u) && rd<uint8_t>(m, object + kObjectType) == 2u && (hangsOn == 0u || hangsOn == ped) &&
                std::find(std::begin(s.objects), std::end(s.objects), handle) == std::end(s.objects))
                found.push_back(handle);
        }
        return found;
    }
    // Pieces that an older version left in a saved game: they wait for ever and hold a slot.
    inline void sweep(uint8_t *m, State &s)
    {
        for (const int32_t handle : looseWeapons(m, s))
        {
            std::fprintf(stderr, "[mods] an old weapon taken out of the loaded game (object %d)\n", handle);
            add(s, [handle](Code &c) { c.op(0x0108).i32(static_cast<uint32_t>(handle)); });
        }
        for (const uint32_t mark : gta_sa_mods2::oldMarks(m))
        {
            std::fprintf(stderr, "[mods] an old mark taken off the radar of the loaded game (%x)\n", mark);
            add(s, [mark](Code &c) { c.op(0x0164).i32(mark); });
        }
        uint32_t one = rd<uint32_t>(m, kActiveScripts);
        for (uint32_t n = 0, gone = 0; n < kSlotCount && isSlot(one); ++n)
        {
            const uint32_t next = rd<uint32_t>(m, one);
            if (one != s.script && std::memcmp(m + one + kName, "mods", 5) == 0)
            {
                remove(m, one);
                ++gone;
                std::fprintf(stderr, "[mods] an old piece of script taken out of the loaded game (%u)\n", gone);
            }
            one = next;
        }
    }
    // One step of the queue; pieces may add more pieces when they are done.
    inline void advance(uint8_t *m, State &s, double now, bool moving)
    {
        if (s.script != 0)
        {
            if (!alive(m, s.script)) // a game was loaded or started: all scripts are gone
            {
                s = State{};
                gta_sa_mods2::reset(m);
                return;
            }
            const bool through = rd<uint32_t>(m, s.script + kIp) == s.script + kCode + s.codeSize;
            if (!through && now - s.scriptSince < 20.0)
                return;
            Results r;
            std::memcpy(r.i, m + s.script + kLocals, sizeof(r.i));
            r.yes = rd<uint8_t>(m, s.script + kCondition) != 0;
            remove(m, s.script);
            s.script = 0;
            s.notBefore = now + s.after;
            if (!through)
            {
                std::fprintf(stderr, "[mods] a piece of script code did not end: dropped\n");
                s.pieces.clear();
                s.busy = false;
                return;
            }
            if (const auto done = std::move(s.done))
                done(r);
        }
        if (!moving || s.pieces.empty() || now < s.notBefore || !s.asleep.empty()) // nothing new while a menu is open
            return;
        const Piece p = std::move(s.pieces.front());
        s.pieces.pop_front();
        Code c;
        p.make(c);
        c.finish();
        const uint32_t script = c.fits ? gta_sa_tour::detail::startScript(m) : 0u;
        if (script == 0)
        {
            std::fprintf(stderr, "[mods] %s\n", c.fits ? "no free script slot" : "script code too long");
            return;
        }
        std::memcpy(m + script + kName, "mods", 5);
        std::memcpy(m + script + kCode, c.bytes, c.size);
        s.codeSize = c.size;
        s.done = p.done;
        s.after = p.pause;
        s.script = script;
        s.scriptSince = now;
        wr<uint32_t>(m, script + kBaseIp, script + kCode);
        wr<uint32_t>(m, script + kIp, script + kCode);
        wr<uint32_t>(m, script + kWake, 0u);
    }

    // ---- between the game thread and the window thread ----
    enum Key { kNone = 0, kSleep = 1, kShop = 2, kUp = 4, kDown = 8, kEnter = 16, kTestJail = 32, kPhone = 64, kView = 128, kMods = 256 };
    inline std::atomic<int> s_keys{0};
    inline double &atTheDoor() { static double until = 0; return until; } // CJ stands at a door of ours: Triangle is for it, not for a car nearby
    inline bool &rawTriangle() { static bool down = false; return down; }
    inline std::atomic<int> s_look{0}; // 0 off: the picture of the game as it is, 1 on, 2 with snow
    inline std::atomic<bool> s_menuOpen{false}, s_playing{false}, s_walking{false}; // playing: no menu, no scene of the game; walking: on foot
    inline std::atomic<int> s_menuKind{0}, s_menuRow{0}, s_money{0}, s_jail{0}, s_meals{0}, s_drinks{0}, s_job{0}, s_jobTime{0}, s_jobWay{0};
    inline std::atomic<const char *> s_note{nullptr};
    inline std::atomic<double> s_noteUntil{0};
    inline void note(const char *text, double howLong = 3.0)
    {
        s_noteUntil.store(seconds() + howLong, std::memory_order_relaxed);
        s_note.store(text, std::memory_order_release);
    }

    // ---- controllers ----
    // PS button held: the D-pad, L1, R1, Square and Triangle are ours. The game must not see them (L1 shoots out of a car, the D-pad gives
    // orders to the gang), nor what is pressed while a list is open, until each is let go: afterPads() takes them out of what the game has just read.
    // Both threads ask here. Like the runtime's own reading: nothing while another window is in front.
    struct PadButton { int button; uint32_t field; bool withPs; }; // raylib's number, its place in the game's CControllerState
    inline constexpr PadButton kPadButtons[] = {
        {GAMEPAD_BUTTON_LEFT_FACE_UP, 0x10u, true},      {GAMEPAD_BUTTON_LEFT_FACE_DOWN, 0x12u, true},   {GAMEPAD_BUTTON_LEFT_FACE_LEFT, 0x14u, true},
        {GAMEPAD_BUTTON_LEFT_FACE_RIGHT, 0x16u, true},   {GAMEPAD_BUTTON_LEFT_TRIGGER_1, 0x08u, true},   {GAMEPAD_BUTTON_RIGHT_TRIGGER_1, 0x0Cu, true},
        {GAMEPAD_BUTTON_RIGHT_FACE_LEFT, 0x1Cu, true},   {GAMEPAD_BUTTON_RIGHT_FACE_UP, 0x1Eu, true},    {GAMEPAD_BUTTON_RIGHT_FACE_DOWN, 0x20u, true},
        {GAMEPAD_BUTTON_RIGHT_FACE_RIGHT, 0x22u, false}, {GAMEPAD_BUTTON_MIDDLE, 0u, false}};
    inline constexpr uint32_t kPadCount = static_cast<uint32_t>(sizeof(kPadButtons) / sizeof(kPadButtons[0])), kPs = 1u << (kPadCount - 1u);
    inline uint32_t bitOf(int button)
    {
        for (uint32_t i = 0; i < kPadCount; ++i)
            if (kPadButtons[i].button == button)
                return 1u << i;
        return 0;
    }
    inline std::atomic<uint32_t> s_testPad{0}, s_padTaken{0};
    inline bool s_noGas = false; // CJ rides a motorcycle with an empty tank (burn() in gta_sa_mods2.inc); game thread
    // The same extras without the PS button (an Xbox controller, a Steam Deck and a Legion Go have none a game can use): D-pad up or down held, then
    // one more button. Never Cross, Square or Triangle in a vehicle: gas, brake, get out. A short tap on the D-pad stays the game's. The game's thread finds
    // them (afterPads), the window's thread takes them.
    enum Combo : int { kComboPhone = 1, kComboShop = 2, kComboView = 4, kComboMods = 8, kComboSleep = 16, kComboLook = 32, kComboBeams = 64, kComboLeft = 128, kComboRight = 256 };
    inline constexpr int kComboLights = kComboBeams | kComboLeft | kComboRight;
    inline std::atomic<int> s_combo{0}, s_comboList{0}; // list: 1 D-pad up is held, 2 down, long enough to show what it does
    struct ComboButton { int direction; uint32_t field; int does; bool onFootOnly; }; // field: its place in the game's CControllerState
    inline constexpr ComboButton kCombos[] = {
        {1, 0x20u, kComboMods, true},   {1, 0x1Eu, kComboPhone, true}, {1, 0x08u, kComboShop, false}, {1, 0x22u, kComboView, false},
        {2, 0x1Cu, kComboSleep, true},  {2, 0x1Eu, kComboLook, true},  {2, 0x22u, kComboBeams, false}, {2, 0x08u, kComboLeft, false}, {2, 0x0Cu, kComboRight, false}};
    inline bool struck(int key) { return IsKeyPressed(key) || ps2x::input::keyWentDown(key); } // window thread; quick taps in a long picture, too
    inline bool padTest() // tests only: controller 0 is what the pad script presses (PS2X_PAD_LIVE), its PS button the Pause key
    {
        static const bool on = setting("PS2X_GTA_MODS_PADTEST", 0) != 0;
        return on;
    }
    inline uint32_t padNow(int pad)
    {
        if (padTest())
            return pad == 0 ? s_testPad.load(std::memory_order_relaxed) | (IsKeyDown(KEY_PAUSE) ? kPs : 0u) : 0u;
        static const bool background = setting("PS2X_PAD_BACKGROUND", 0) != 0;
        if (!IsGamepadAvailable(pad) || !(background || IsWindowFocused()))
            return 0;
        uint32_t down = 0;
        for (uint32_t i = 0; i < kPadCount; ++i)
            down |= IsGamepadButtonDown(pad, kPadButtons[i].button) ? 1u << i : 0u;
        return down;
    }
    struct PadView { uint32_t down[4] = {}, before[4] = {}; }; // window thread, one look per picture
    inline PadView &pads()
    {
        static PadView v;
        return v;
    }
    inline bool padDown(int pad, int button) { return (pads().down[pad] & bitOf(button)) != 0; }
    inline bool padPressed(int pad, int button) { return (pads().down[pad] & ~pads().before[pad] & bitOf(button)) != 0; }
    // The texts name the buttons of the controller or the keys, whichever was used last.
    inline std::atomic<bool> s_byPad{false};
    inline const char *byPad(const char *controller, const char *keyboard) { return s_byPad.load(std::memory_order_relaxed) ? controller : keyboard; }
    // The PS button alone does nothing, and the D-pad alone is the game's. While the PS button is held and nothing else has been pressed yet, a list shows what
    // it does; whoever taps the D-pad is told once in a while what holding it does, three times at most.
    inline int padHelp() // 0 nothing, 1 the list of the PS button, 2 and 3 those of D-pad up and down
    {
        static double s_since = -1.0, s_nextHint = 0.0;
        static int s_hints = 3;
        static bool s_used = false;
        constexpr uint32_t kDirections = 15u; // the first four of kPadButtons
        const double now = seconds();
        bool held = false;
        for (int pad = 0; pad < 4; ++pad)
        {
            const uint32_t down = pads().down[pad], fresh = down & ~pads().before[pad];
            if ((down & kPs) != 0)
            {
                held = true;
                if ((fresh & ~kPs) != 0)
                    s_used = true, s_hints = 0;
            }
            else if ((fresh & kDirections) != 0 && s_hints > 0 && now >= s_nextHint && s_playing.load(std::memory_order_relaxed) && s_walking.load(std::memory_order_relaxed) &&
                     !s_menuOpen.load(std::memory_order_relaxed))
            {
                --s_hints, s_nextHint = now + 15.0;
                note("Phone: HOLD D-pad up, then press Triangle (Y)", 5.0);
            }
        }
        if (!held)
            s_since = -1.0, s_used = false;
        else if (s_since < 0.0)
            s_since = now;
        if (!s_playing.load(std::memory_order_relaxed) && !s_menuOpen.load(std::memory_order_relaxed))
            return 0;
        return held ? (!s_used && now - s_since > 0.15 ? 1 : 0) : s_comboList.load(std::memory_order_relaxed) != 0 ? 1 + s_comboList.load(std::memory_order_relaxed) : 0;
    }
    inline void lookAtPads()
    {
        PadView &v = pads();
        for (const int key : {KEY_W, KEY_A, KEY_S, KEY_D, KEY_UP, KEY_DOWN, KEY_ENTER, KEY_SPACE, KEY_F6, KEY_F7, KEY_F9, KEY_F10, KEY_INSERT})
            if (struck(key))
                s_byPad.store(false, std::memory_order_relaxed);
        for (int pad = 0; pad < 4; ++pad)
        {
            v.before[pad] = v.down[pad];
            v.down[pad] = padNow(pad);
            if ((v.down[pad] & ~v.before[pad]) != 0)
                s_byPad.store(true, std::memory_order_relaxed);
            if ((v.down[pad] & kPs) != 0) // a short tap, down and up between two looks of the game
                for (uint32_t i = 0; i < kPadCount; ++i)
                    if (kPadButtons[i].withPs && (v.down[pad] & ~v.before[pad] & 1u << i) != 0)
                        s_padTaken.fetch_or(1u << i, std::memory_order_relaxed);
        }
    }

    struct Offer { const char *name; int model, price; };
    inline constexpr Offer kVehicles[] = {
        {"Sanchez (motocross)", 468, 6000}, {"Freeway (chopper)", 463, 10000}, {"NRG-500 (racing bike)", 522, 15000}, {"Savanna (lowrider)", 567, 19000},
        {"Buffalo", 402, 35000}, {"Elegy", 562, 35000}, {"Sultan", 560, 35000}, {"Hotknife", 434, 35000}, {"Huntley (off-road)", 579, 40000},
        {"Banshee", 429, 45000}, {"Infernus", 411, 95000}, {"Turismo", 451, 95000}, {"Cheetah", 415, 105000}, {"Bullet", 541, 105000},
        {"Number plate", 1, 0}}; // the last row: typed by the player
    // Top speed and engine from the game's HANDLING.CFG, seats from the models.
    struct Figures { int speed, engine, seats; };
    inline constexpr Figures kFigures[] = {{190, 10, 2}, {190, 8, 2}, {190, 10, 2}, {160, 5, 4}, {200, 6, 2}, {200, 6, 2}, {200, 7, 4},
                                           {200, 6, 2}, {160, 6, 4}, {200, 7, 2}, {240, 8, 2}, {240, 8, 2}, {230, 7, 2}, {230, 7, 2}};
    inline constexpr Offer kBets[] = {{"$50 on the red one", 20, 50}, {"$50 on the green one", 21, 50}, {"$250 on the red one", 22, 250},
                                      {"$250 on the green one", 23, 250}, {"$1000 on the red one", 24, 1000}, {"$1000 on the green one", 25, 1000}};
    inline constexpr Offer kWork[] = {{"New colour", 0, 150}, {"New wheels", 1, 820}, {"Nitro", 2, 1000}, {"Hydraulics", 3, 1500}, {"Repair", 4, 500}, {"Park here (it stays)", 5, 0},
                                      {"Fuel can (a third of a tank)", 10, 60}, {"Heavy handling: on / off", 14, 0}};
    inline constexpr Offer kPhoneList[] = {{"Eat a meal", 0, 0}, {"3 meals", 1, 30}, {"Body armour", 2, 200}, {"Mechanic", 3, 250}, // brings the last vehicle he bought
                                           {"Taxi home", 4, 50}, {"Pizza job", 5, 0},
                                           {"Fuel can", 10, 60}, {"3 drinks", 11, 12}, {"Have a drink", 12, 0}, {"Street bet", 13, 0}};
    inline constexpr Offer kModList[kModCount] = {{"ALL MODS", kModAll, 0}, {"Weapons on the body", kModWeapons, 0}, {"Buy and work on vehicles (F7)", kModShop, 0}, {"Sleep and save (F6)", kModSleep, 0},
                                                  {"Phone, pizza job (F9)", kModPhone, 0}, {"Fuel", kModFuel, 0}, {"Turn signals, high beams", kModSignals, 0}, {"Helmet", kModHelmet, 0},
                                                  {"First person (F10)", kModView, 0}, {"Houses in Grove Street", kModHouses, 0}, {"Bets on street fights", kModBets, 0}, {"Livelier streets", kModPeople, 0},
                                                  {"Jail after an arrest", kModJail, 0}, {"Tired at low health", kModTired, 0}, {"Stronger explosions", kModBoom, 0}, {"Rockets bring down houses", kModDestroy, 0}, {"Clouds in the cities", kModClouds, 0},
                                                  {"Fresh look, snow (F8)", kModLook, 0}, {"FPS counter (F5)", kModFps, 0}};
    inline constexpr int kVehicleCount = static_cast<int>(sizeof(kVehicles) / sizeof(kVehicles[0]));
    inline constexpr int kPhoneCount = static_cast<int>(sizeof(kPhoneList) / sizeof(kPhoneList[0]));
    inline constexpr int kWorkCount = static_cast<int>(sizeof(kWork) / sizeof(kWork[0]));
    inline constexpr int kBetCount = static_cast<int>(sizeof(kBets) / sizeof(kBets[0]));
    inline const Offer *offersOf(int kind) { return kind == 4 ? kModList : kind == 3 ? kBets : kind == 2 ? kPhoneList : kind == 1 ? kWork : kVehicles; }
    inline int countOf(int kind) { return kind == 4 ? kModCount : kind == 3 ? kBetCount : kind == 2 ? kPhoneCount : kind == 1 ? kWorkCount : kVehicleCount; }

    // The number plate of the vehicles CJ buys: typed in the list of vehicles, kept beside the settings. The window thread writes it while
    // s_typing is set, the game thread reads it only when it is not.
    inline std::atomic<bool> s_typing{false};
    inline const char *switchedOff() { return byPad("Switched off in the mod menu (HOLD D-pad up + Cross)", "Switched off in the mod menu (Insert)"); }
    inline char s_plate[9] = "GROVE 4L";
    inline std::string plateFile()
    {
        const std::filesystem::path &card = PS2Runtime::getIoPaths().mcRoot;
        return card.empty() ? std::string() : (card.parent_path() / "gta_sa_number_plate.txt").string();
    }
    inline std::string modsFile()
    {
        const std::filesystem::path &card = PS2Runtime::getIoPaths().mcRoot;
        return card.empty() ? std::string() : (card.parent_path() / "gta_sa_mods.txt").string();
    }
    inline void loadMods()
    {
        for (std::atomic<bool> &m : s_mod)
            m.store(true, std::memory_order_relaxed);
        int look = 0;
        const std::string name = modsFile();
        if (std::FILE *f = name.empty() ? nullptr : std::fopen(name.c_str(), "r"))
        {
            char line[64], key[32];
            int v = 0;
            while (std::fgets(line, sizeof(line), f) != nullptr)
                if (std::sscanf(line, "%31[A-Za-z]=%d", key, &v) == 2)
                    for (int i = 0; i < kModCount; ++i)
                        if (std::strcmp(key, kModRows[i].key) == 0)
                        {
                            if (i == kModLook)
                                look = v;
                            else
                                s_mod[i].store(v != 0, std::memory_order_relaxed);
                        }
            std::fclose(f);
        }
        for (int i = 0; i < kModCount; ++i)
            if (kModRows[i].variable != nullptr)
                s_mod[i].store(setting(kModRows[i].variable, s_mod[i].load(std::memory_order_relaxed) ? 1 : 0) != 0, std::memory_order_relaxed);
        s_look.store(std::clamp(setting("PS2X_GTA_MODS_LOOK", look), 0, 2), std::memory_order_relaxed);
        gta_sa_clouds::s_on.store(on(kModClouds), std::memory_order_relaxed);
    }
    inline void saveMods()
    {
        const std::string name = modsFile();
        if (std::FILE *f = name.empty() ? nullptr : std::fopen(name.c_str(), "w"))
        {
            for (int i = 0; i < kModCount; ++i)
                if (i != kModFps) // the port keeps this one with its Display settings
                    std::fprintf(f, "%s=%d\n", kModRows[i].key, i == kModLook ? s_look.load(std::memory_order_relaxed) : s_mod[i].load(std::memory_order_relaxed) ? 1 : 0);
            std::fclose(f);
        }
    }
    inline const char *modState(int i)
    {
        if (i == kModFps)
            return gta_sa_pcmenu::g_showFps.load(std::memory_order_relaxed) != 0 ? "on" : "off";
        if (i == kModLook)
        {
            const int look = s_look.load(std::memory_order_relaxed);
            return look == 2 ? "with snow" : look == 1 ? "on" : "off";
        }
        return s_mod[i].load(std::memory_order_relaxed) ? "on" : "off";
    }
    inline void switchMod(int i) // game thread
    {
        if (i == kModFps)
            gta_sa_pcmenu::g_showFps.store(gta_sa_pcmenu::g_showFps.load(std::memory_order_relaxed) != 0 ? 0 : 1, std::memory_order_relaxed);
        else if (i == kModLook)
            s_look.store((s_look.load(std::memory_order_relaxed) + 1) % 3, std::memory_order_relaxed);
        else
            s_mod[i].store(!s_mod[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
        gta_sa_clouds::s_on.store(on(kModClouds), std::memory_order_relaxed);
        saveMods();
        if (logging())
            std::fprintf(stderr, "[mods] menu: %s %s\n", kModRows[i].key, modState(i));
    }
    inline void loadPlate()
    {
        const std::string name = plateFile();
        if (std::FILE *f = name.empty() ? nullptr : std::fopen(name.c_str(), "r"))
        {
            char t[16] = {};
            if (std::fgets(t, sizeof(t), f) != nullptr)
                for (int i = 0, end = 0; i < 8; ++i)
                {
                    const char c = t[i];
                    end = end != 0 || c == 0 || c == '\n' || c == '\r';
                    s_plate[i] = !end && ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) ? c : ' ';
                }
            std::fclose(f);
        }
    }
    inline void savePlate()
    {
        const std::string name = plateFile();
        if (std::FILE *f = name.empty() ? nullptr : std::fopen(name.c_str(), "w"))
        {
            std::fprintf(f, "%s\n", s_plate);
            std::fclose(f);
        }
    }
    inline int s_at = -1; // the next letter, -1 = nobody types. Window thread
    inline char s_plateBefore[9] = "";
    inline void typingEnded() // window thread: a scene, the pause menu or a walk closed the list before ENTER
    {
        if (s_at < 0)
            return;
        s_at = -1;
        std::memcpy(s_plate, s_plateBefore, sizeof(s_plate));
        if (logging())
            std::fprintf(stderr, "[mods] plate not confirmed: %s again\n", s_plate);
    }
    inline void typePlate() // window thread, while s_typing
    {
        if (s_at < 0)
        {
            s_at = 0;
            std::memcpy(s_plateBefore, s_plate, sizeof(s_plate));
            std::memset(s_plate, ' ', 8);
        }
        const auto put = [](char c) { if (s_at < 8) s_plate[s_at++] = c; };
        for (int k = KEY_A; k <= KEY_Z; ++k)
            if (struck(k))
                put(static_cast<char>('A' + k - KEY_A));
        for (int k = KEY_ZERO; k <= KEY_NINE; ++k)
            if (struck(k))
                put(static_cast<char>('0' + k - KEY_ZERO));
        if (struck(KEY_SPACE))
            put(' ');
        bool back = struck(KEY_BACKSPACE), done = struck(KEY_ENTER) || struck(KEY_KP_ENTER);
        for (int pad = 0; pad < 4; ++pad) // D-pad: up and down change the letter, right = the next one, left = back; X = done
        {
            const auto pressed = [pad](int button) { return padPressed(pad, button); };
            const int by = pressed(GAMEPAD_BUTTON_LEFT_FACE_UP) ? 1 : pressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN) ? -1 : 0;
            if (by != 0)
            {
                static const char kAll[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
                if (s_at == 0)
                    ++s_at;
                const char *now = std::strchr(kAll, s_plate[s_at - 1]);
                s_plate[s_at - 1] = kAll[((now != nullptr ? now - kAll : 0) + by + 37) % 37];
            }
            if (pressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT))
                put('A');
            back = back || pressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT);
            done = done || pressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
        }
        if (back && s_at > 0)
            s_plate[--s_at] = ' ';
        if (done)
        {
            if (std::strspn(s_plate, " ") == 8)
                std::memcpy(s_plate, "GROVE 4L", 8);
            s_at = -1;
            savePlate();
            s_typing.store(false, std::memory_order_release);
        }
    }

    // Window thread, after the picture.
    inline ps2x::overlay::Fn s_next = nullptr;
    inline void overlay(PS2Runtime &rt, float x, float y, float w, float h)
    {
        lookAtPads();
        const int help = padHelp();
        const bool typing = s_typing.load(std::memory_order_acquire);
        if (typing)
            typePlate();
        else
            typingEnded();
        int keys = 0;
        keys |= struck(KEY_F6) ? kSleep : 0;
        keys |= struck(KEY_F7) ? kShop : 0;
        keys |= struck(KEY_F9) ? kPhone : 0;
        keys |= struck(KEY_F10) ? kView : 0;
        keys |= struck(KEY_INSERT) && (s_walking.load(std::memory_order_relaxed) || s_menuOpen.load(std::memory_order_relaxed)) ? kMods : 0; // in a vehicle: the radio, as on the PC
        if (s_menuOpen.load(std::memory_order_relaxed))
        {
            keys |= struck(KEY_UP) || struck(KEY_W) ? kUp : 0;
            keys |= struck(KEY_DOWN) || struck(KEY_S) ? kDown : 0;
            keys |= struck(KEY_ENTER) || struck(KEY_KP_ENTER) ? kEnter : 0;
            keys |= struck(KEY_BACKSPACE) ? kShop : 0;
        }
        // Controller: hold the PS button (the game has no use for it) and press the D-pad or Triangle. Windows keeps the Guide button of an Xbox one to itself.
        gta_sa_mods2::keys();
        bool lookKey = struck(KEY_F8);
        for (int pad = 0; pad < 4; ++pad)
        {
            const auto pressed = [pad](int button) { return padPressed(pad, button); };
            if (s_menuOpen.load(std::memory_order_relaxed))
            {
                keys |= pressed(GAMEPAD_BUTTON_LEFT_FACE_UP) ? kUp : 0;
                keys |= pressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN) ? kDown : 0;
                keys |= pressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN) ? kEnter : 0;
                keys |= pressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT) || pressed(GAMEPAD_BUTTON_RIGHT_FACE_UP) ? kShop : 0;
            }
            else if (padDown(pad, GAMEPAD_BUTTON_MIDDLE))
            {
                keys |= pressed(GAMEPAD_BUTTON_LEFT_FACE_UP) ? kPhone : 0;
                keys |= pressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT) ? kShop : 0;
                keys |= pressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN) ? kSleep : 0;
                keys |= pressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT) ? kView : 0;
                keys |= pressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN) ? kMods : 0;
                lookKey = lookKey || pressed(GAMEPAD_BUTTON_RIGHT_FACE_UP);
            }
        }
        const int combo = s_combo.fetch_and(kComboLights, std::memory_order_acquire); // D-pad up or down + a button; the lights: gta_sa_mods2::keys
        if (combo != 0)
        {
            s_byPad.store(true, std::memory_order_relaxed);
            keys |= (combo & kComboPhone) != 0 ? kPhone : 0;
            keys |= (combo & kComboShop) != 0 ? kShop : 0;
            keys |= (combo & kComboSleep) != 0 ? kSleep : 0;
            keys |= (combo & kComboView) != 0 ? kView : 0;
            keys |= (combo & kComboMods) != 0 ? kMods : 0;
            lookKey = lookKey || (combo & kComboLook) != 0;
        }
        if (typing)
            keys = 0;
        static const bool test = setting("PS2X_GTA_MODS_TEST", 0) != 0;
        keys |= test && struck(KEY_END) ? kTestJail : 0;
        if (keys != 0)
        {
            s_keys.fetch_or(keys, std::memory_order_release);
            if (logging())
                std::fprintf(stderr, "[mods] key %d\n", keys);
        }
        if (lookKey && s_mod[kModAll].load(std::memory_order_relaxed))
        {
            const int next = (s_look.load(std::memory_order_relaxed) + 1) % 3;
            s_look.store(next, std::memory_order_relaxed);
            note(next == 2 ? "Fresh look with snow" : next == 1 ? "Fresh look: on" : "Fresh look: off", 2.0);
        }
        gta_sa_look::view().shape.store(w / std::max(h, 1.0f), std::memory_order_relaxed);
        if (const int look = s_look.load(std::memory_order_relaxed); look != 0 && s_mod[kModAll].load(std::memory_order_relaxed))
            gta_sa_look::look().draw(x, y, w, h, look == 2 ? 1.0f : 0.0f);
        if (s_next != nullptr)
            s_next(rt, x, y, w, h);

        gta_sa_mods2::draw(x, y, w, h);
        gta_sa_phone::draw(x, y, w, h, keys);
        const int unit = std::max(1, static_cast<int>(h / 450.0f + 0.5f)), line = 13 * unit, size = 10 * unit;
        const auto text = [&](const char *t, int tx, int ty, Color c) {
            DrawText(t, tx + unit, ty + unit, size, Color{0, 0, 0, 210});
            DrawText(t, tx, ty, size, c);
        };
        const bool list = s_menuOpen.load(std::memory_order_acquire), phoneOpen = list && s_menuKind.load(std::memory_order_relaxed) == 2;
        if (list && !phoneOpen)
        {
            const int kind = s_menuKind.load(std::memory_order_relaxed), row = s_menuRow.load(std::memory_order_relaxed);
            const Offer *offers = offersOf(kind);
            const int count = countOf(kind);
            const int width = 210 * unit, height = (count + (kind == 0 ? 5 : 4)) * line, left = static_cast<int>(x) + 14 * unit, top = static_cast<int>(y) + 40 * unit;
            DrawRectangle(left, top, width, height, Color{0, 0, 0, 175});
            text(kind == 4 ? "MODS" : kind == 3 ? "WHO WINS?" : kind == 1 ? "WORK ON THIS VEHICLE" : "BUY A VEHICLE", left + 8 * unit, top + 6 * unit, Color{250, 215, 90, 255});
            char t[64];
            for (int i = 0; i < count; ++i)
            {
                const int ty = top + (i + 2) * line;
                if (i == row)
                    DrawRectangle(left + 4 * unit, ty - 2 * unit, width - 8 * unit, line, Color{60, 110, 60, 220});
                const bool dark = kind == 4 && i != kModAll && i != kModFps && !s_mod[kModAll].load(std::memory_order_relaxed);
                text(offers[i].name, left + 8 * unit, ty, dark ? Color{140, 140, 140, 255} : WHITE);
                if (kind == 4)
                    std::snprintf(t, sizeof(t), "%s", modState(i));
                else if (kind == 0 && offers[i].model == 1)
                    std::snprintf(t, sizeof(t), "%s%s", s_plate, typing && std::fmod(GetTime(), 0.8) < 0.4 ? "_" : "");
                else if (offers[i].price == 0)
                    std::snprintf(t, sizeof(t), "free");
                else
                    std::snprintf(t, sizeof(t), "$%d", offers[i].price);
                text(t, left + width - 8 * unit - MeasureText(t, size), ty, dark || (kind == 4 && std::strcmp(t, "off") == 0) ? Color{170, 170, 170, 255} : Color{140, 220, 140, 255});
            }
            if (kind == 0)
            {
                if (row < static_cast<int>(sizeof(kFigures) / sizeof(kFigures[0])))
                    std::snprintf(t, sizeof(t), "%d km/h, engine %d of 10, %d seats", kFigures[row].speed, kFigures[row].engine, kFigures[row].seats);
                else
                    std::snprintf(t, sizeof(t), "%s", typing ? byPad("D-pad = letters, then Cross", "Type 8 letters, then Enter") : byPad("Cross = type a new one", "Enter = type a new one"));
                text(t, left + 8 * unit, top + (count + 2) * line + 4 * unit, Color{170, 200, 235, 255});
            }
            if (kind == 4)
                std::snprintf(t, sizeof(t), "%s", byPad("Cross = on / off   Circle = close", "Enter = on / off   Insert = close"));
            else
                std::snprintf(t, sizeof(t), "You have $%d   %s = OK", s_money.load(std::memory_order_relaxed), byPad("Cross", "Enter"));
            text(t, left + 8 * unit, top + (count + (kind == 0 ? 3 : 2)) * line + 8 * unit, Color{200, 200, 200, 255});
        }
        else if (help > 1 && !phoneOpen)
        {
            static constexpr const char *kLists[2][4][2] = {{{"Cross (A)", "Mods on / off"}, {"Triangle (Y)", "Phone"}, {"L1 (LB)", "Vehicles"}, {"Circle (B)", "First person"}},
                                                            {{"Square (X)", "Sleep and save"}, {"Triangle (Y)", "Fresh look, snow"}, {"Circle (B)", "High beams"}, {"L1, R1", "Turn signals"}}};
            const int width = 210 * unit, left = static_cast<int>(x) + 14 * unit, top = static_cast<int>(y) + 40 * unit;
            DrawRectangle(left, top, width, 7 * line, Color{0, 0, 0, 175});
            text(help == 2 ? "D-PAD UP HELD, NOW PRESS" : "D-PAD DOWN HELD, NOW PRESS", left + 8 * unit, top + 6 * unit, Color{250, 215, 90, 255});
            for (int i = 0; i < 4; ++i)
            {
                text(kLists[help - 2][i][0], left + 8 * unit, top + (i + 2) * line, WHITE);
                text(kLists[help - 2][i][1], left + width - 8 * unit - MeasureText(kLists[help - 2][i][1], size), top + (i + 2) * line, Color{140, 220, 140, 255});
            }
        }
        else if (help == 1 && !phoneOpen)
        {
            static constexpr const char *kHelp[][2] = {{"D-pad up", "Phone"}, {"D-pad right", "Vehicles"}, {"D-pad down", "Sleep and save"}, {"D-pad left", "First person"}, {"Cross", "Mods on / off"},
                                                       {"Triangle", "Fresh look, snow"}, {"L1, R1, Square", "Signals, beams"}};
            constexpr int count = static_cast<int>(sizeof(kHelp) / sizeof(kHelp[0]));
            const int width = 210 * unit, left = static_cast<int>(x) + 14 * unit, top = static_cast<int>(y) + 40 * unit;
            DrawRectangle(left, top, width, (count + 3) * line, Color{0, 0, 0, 175});
            text("KEEP HOLDING PS, AND PRESS", left + 8 * unit, top + 6 * unit, Color{250, 215, 90, 255});
            for (int i = 0; i < count; ++i)
            {
                text(kHelp[i][0], left + 8 * unit, top + (i + 2) * line, WHITE);
                text(kHelp[i][1], left + width - 8 * unit - MeasureText(kHelp[i][1], size), top + (i + 2) * line, Color{140, 220, 140, 255});
            }
        }
        if (const int job = s_job.load(std::memory_order_relaxed); job > 0 && s_playing.load(std::memory_order_relaxed))
        {
            char t[64];
            std::snprintf(t, sizeof(t), "Pizza %d of 5: %d m, %d s", job, s_jobWay.load(std::memory_order_relaxed), s_jobTime.load(std::memory_order_relaxed));
            text(t, static_cast<int>(x + w * 0.5f) - MeasureText(t, size) / 2, static_cast<int>(y + h * 0.05f), Color{250, 215, 90, 255});
        }
        char jail[48];
        const char *say = nullptr;
        if (const int left = s_jail.load(std::memory_order_relaxed); left > 0 && s_playing.load(std::memory_order_relaxed))
        {
            std::snprintf(jail, sizeof(jail), "In jail: %d s left", left);
            say = jail;
        }
        else if (seconds() < s_noteUntil.load(std::memory_order_relaxed) && s_playing.load(std::memory_order_relaxed)) // not over the pause menu
            say = s_note.load(std::memory_order_acquire);
        if (say != nullptr)
            text(say, static_cast<int>(x + w * 0.5f) - MeasureText(say, size) / 2, static_cast<int>(y + h * 0.86f), WHITE);
    }

    // ---- the parts, game thread ----
    inline void fade(Code &c, bool in, int ms) { c.op(0x016A).shortest(ms).i8(in ? 1 : 0); }
    inline void controls(Code &c, bool on) { c.op(0x01B4).i8(0).i8(on ? 1 : 0); }

    inline bool withSave()
    {
        static const bool on = setting("PS2X_GTA_MODS_SAVE", 1) != 0;
        return on;
    }
    inline void sleep(uint8_t *m, State &s, int32_t ped)
    {
        s.busy = true;
        const int hour = (rd<uint8_t>(m, kHour) + 8) % 24, minute = rd<uint8_t>(m, kMinute);
        add(s, [](Code &c) { c.op(0x01C0).i8(0).local(0); }, [&s, ped, hour, minute](const Results &r) {
            if (r.i[0] > 0)
            {
                note("Not while the police is looking for you");
                s.busy = false;
                return;
            }
            add(s, [](Code &c) {
                controls(c, false);
                c.op(0x0169).i8(0).i8(0).i8(0);
                fade(c, false, 1200);
                c.wait(1500);
            });
            add(s, [ped, hour, minute](Code &c) {
                c.op(0x00C0).i8(hour).i8(minute);
                c.op(0x0226).i32(static_cast<uint32_t>(ped)).local(0);
                c.wait(700);
            }, [&s, ped](const Results &health) {
                const bool weak = health.i[0] < 100;
                add(s, [weak, ped](Code &c) {
                    if (weak)
                        c.op(0x0223).i32(static_cast<uint32_t>(ped)).i8(100);
                    fade(c, true, 1200);
                    controls(c, true);
                }, [&s](const Results &) {
                    note("You slept for eight hours");
                    if (withSave())
                    {
                        gta_sa_mods2::tidy(s);
                        add(s, [](Code &save) { save.op(0x03D8); }, {}, 0.5); // the game's own save page; it can be left without saving
                    }
                    add(s, [](Code &) {}, [&s](const Results &) { s.busy = false; });
                });
            });
        });
    }

    inline void closeShop(State &s)
    {
        s_menuOpen.store(false, std::memory_order_release);
        add(s, [](Code &c) { c.wait(250); }, [&s](const Results &) { s.busy = false; });
    }
    inline bool position(const uint8_t *m, float (&at)[3]);
    inline void openShop(const uint8_t *m, State &s, int kind)
    {
        s.busy = true;
        s.listMission = s.mission;
        position(m, s.listAt);
        s_menuKind.store(kind, std::memory_order_relaxed);
        s_menuRow.store(0, std::memory_order_relaxed);
        // CJ stands still because afterPads() keeps the keys from the game: the game's own switch belongs to the missions.
        add(s, [](Code &c) { c.op(0x010B).i8(0).local(0); }, [](const Results &r) {
            s_money.store(r.i[0], std::memory_order_relaxed);
            s_menuOpen.store(true, std::memory_order_release);
            if (logging())
                std::fprintf(stderr, "[mods] list %d open, money %d\n", s_menuKind.load(std::memory_order_relaxed), r.i[0]);
        });
    }
    inline void pay(State &s, int price)
    {
        add(s, [price](Code &c) { c.op(0x0109).i8(0).i32(static_cast<uint32_t>(-price)); c.op(0x010B).i8(0).local(0); },
            [price](const Results &r) {
                s_money.store(r.i[0], std::memory_order_relaxed);
                if (logging() && price != 0)
                    std::fprintf(stderr, "[mods] paid %d, money %d\n", price, r.i[0]);
            });
    }
    // A free place for a vehicle near CJ: level with him, nothing between him and it, no vehicle or object in it. The first
    // one that is free is taken; without one there is a note and nothing is bought.
    struct Room
    {
        float at[3], ahead[2]; // CJ's feet and the way he looks; the vehicle will look the same way
        size_t next = 0;
    };
    struct Place { float x, y, z, heading; };
    inline constexpr float kPlaces[][2] = {{5.5f, 0}, {5.5f, 3.6f}, {5.5f, -3.6f}, {0, 3.6f}, {0, -3.6f}, {-5.5f, 0}, {9.0f, 0}, {9.0f, 4.0f}, {9.0f, -4.0f},
                                           {0, 7.0f}, {0, -7.0f}, {-9.0f, 0}, {13.0f, 0}, {13.0f, 5.0f}, {13.0f, -5.0f}, {-13.0f, 0}};
    inline bool roomFor(const uint8_t *m, Room &r)
    {
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed), matrix = validPtr(ped) ? rd<uint32_t>(m, ped + 0x14u) : 0u;
        if (!validPtr(matrix) || rd<uint8_t>(m, ped + kArea) != 0)
            return false;
        const float x = rd<float>(m, matrix + 0x10u), y = rd<float>(m, matrix + 0x14u), length = std::hypot(x, y);
        if (!(length > 0.1f))
            return false;
        r.ahead[0] = x / length, r.ahead[1] = y / length;
        for (uint32_t i = 0; i < 3u; ++i)
            r.at[i] = rd<float>(m, matrix + 0x30u + 4u * i);
        r.at[2] -= 1.0f;
        return true;
    }
    inline Code &line(Code &c, const float (&a)[3], const float (&b)[3], bool people) // true when nothing is in between
    {
        c.op(0x06BD).f(a[0]).f(a[1]).f(a[2]).f(b[0]).f(b[1]).f(b[2]);
        return c.i8(1).i8(1).i8(people ? 1 : 0).i8(1).i8(0);
    }
    inline void findRoom(State &s, Room r, std::function<void(const Place &)> found)
    {
        if (r.next >= sizeof(kPlaces) / sizeof(kPlaces[0]))
        {
            closeShop(s);
            note("No room here");
            if (logging())
                std::fprintf(stderr, "[mods] no room\n");
            return;
        }
        const float fx = r.ahead[0], fy = r.ahead[1], ahead = kPlaces[r.next][0], right = kPlaces[r.next][1];
        const float x = r.at[0] + fx * ahead + fy * right, y = r.at[1] + fy * ahead - fx * right;
        ++r.next;
        add(s, [x, y, r](Code &c) { c.op(0x02CE).f(x).f(y).f(r.at[2] + 2.5f).local(0); }, [&s, r, x, y, fx, fy, found](const Results &ground) {
            const float z = ground.f(0);
            if (!(std::fabs(z - r.at[2]) < 2.0f))
                return findRoom(s, r, found);
            constexpr float kLong = 3.0f, kWide = 1.3f; // half of a large car
            struct Test { float from[3], middle[3], corner[4][3], low[3], high[3]; } t = {{r.at[0], r.at[1], r.at[2] + 1.2f}, {x, y, z + 0.9f}};
            for (int i = 0; i < 4; ++i)
            {
                const float a = i == 0 || i == 2 ? kLong : -kLong, b = i == 0 || i == 3 ? kWide : -kWide; // 0-1 and 2-3 lie across
                t.corner[i][0] = x + fx * a + fy * b, t.corner[i][1] = y + fy * a - fx * b, t.corner[i][2] = z + 0.8f;
            }
            const float sx = std::fabs(fx) * kLong + std::fabs(fy) * kWide, sy = std::fabs(fy) * kLong + std::fabs(fx) * kWide;
            t.low[0] = x - sx * 0.8f, t.low[1] = y - sy * 0.8f, t.low[2] = z + 0.3f;
            t.high[0] = x + sx * 0.8f, t.high[1] = y + sy * 0.8f, t.high[2] = z + 1.8f;
            add(s, [t](Code &c) { c.op(0x00D6).i8(1); line(c, t.from, t.middle, false); line(c, t.corner[0], t.corner[1], true); },
                [&s, r, t, x, y, z, fx, fy, found](const Results &clear) {
                    if (!clear.yes)
                        return findRoom(s, r, found);
                    add(s, [t](Code &c) {
                        c.op(0x00D6).i8(1);
                        line(c, t.corner[2], t.corner[3], true);
                        c.op(0x8339).f(t.low[0]).f(t.low[1]).f(t.low[2]).f(t.high[0]).f(t.high[1]).f(t.high[2]).i8(0).i8(1).i8(0).i8(1).i8(0);
                    }, [&s, r, x, y, z, fx, fy, found](const Results &empty) {
                        if (!empty.yes)
                            return findRoom(s, r, found);
                        if (logging())
                            std::fprintf(stderr, "[mods] room at place %zu: %.1f %.1f %.1f\n", r.next, x, y, z);
                        found({x, y, z, std::atan2(-fx, fy) * 57.29578f});
                    });
                });
        });
    }
    inline int s_lastModel = 0;
    inline void buyVehicle(const uint8_t *m, State &s, const Offer &o, std::function<void()> then = {})
    {
        Room r;
        if (!roomFor(m, r))
        {
            note("No room here");
            return;
        }
        s_menuOpen.store(false, std::memory_order_release);
        findRoom(s, r, [&s, o, then](const Place &p) {
            // What is parked for good is not given back: its place in that list looks after it.
            const auto &kept = parked();
            const int32_t before = std::any_of(kept.begin(), kept.end(), [&s](const Parked &p) { return p.handle == s.bought; }) ? 0 : s.bought;
            s.bought = 0;
            add(s, [before, o](Code &c) {
                if (before != 0)
                    c.op(0x01C3).i32(static_cast<uint32_t>(before)); // the last one is the game's again
                c.op(0x0247).shortest(o.model);
                c.op(0x038B);
                c.op(0x0674).shortest(o.model).type(14).raw("\x08", 1).raw(s_plate, 8); // his own number plate
            });
            add(s, [o, p](Code &c) {
                c.op(0x00A5).shortest(o.model).f(p.x).f(p.y).f(p.z + 0.1f).local(3);
                c.op(0x0175).local(3).f(p.heading);
                c.op(0x0249).shortest(o.model);
            }, [&s, o, job = static_cast<bool>(then)](const Results &r) {
                s.bought = r.i[3];
                if (!job)
                    s_lastModel = o.model;
                if (logging())
                    std::fprintf(stderr, "[mods] bought %s, vehicle %d\n", o.name, r.i[3]);
            });
            pay(s, o.price);
            closeShop(s);
            note("It is yours: right next to you");
            if (then)
                then();
        });
    }
    inline void work(const uint8_t *m, State &s, int32_t ped, const Offer &o)
    {
        if (gta_sa_mods2::choose(m, s, o.model, o.price))
            return;
        add(s, [ped](Code &c) { c.op(0x03C0).i32(static_cast<uint32_t>(ped)).local(0); }, [&s, o](const Results &r) {
            const uint32_t car = static_cast<uint32_t>(r.i[0]);
            if (r.i[0] <= 0)
                return;
            if (o.model == 5)
            {
                add(s, [car](Code &c) { c.op(0x0441).i32(car).local(0); c.op(0x03F3).i32(car).local(1).local(2); c.op(0x0174).i32(car).local(3); },
                    [&s, car](const Results &a) {
                        Parked p;
                        p.model = a.i[0], p.first = a.i[1], p.second = a.i[2], p.heading = a.f(3), p.handle = static_cast<int32_t>(car);
                        add(s, [car](Code &c) { c.op(0x00AA).i32(car).local(0).local(1).local(2); }, [&s, p](const Results &at) mutable {
                            p.x = at.f(0), p.y = at.f(1), p.z = at.f(2);
                            auto &all = parked();
                            size_t place = all.size();
                            for (size_t i = 0; i < all.size(); ++i)
                                if (all[i].handle == p.handle)
                                    place = i;
                            if (place == all.size() && all.size() >= 8u) // the ninth takes the place of the first, which is the game's again
                            {
                                if (const int32_t first = all.front().handle; first > 0)
                                    add(s, [first](Code &c) { c.op(0x01C3).i32(static_cast<uint32_t>(first)); });
                                all.erase(all.begin()), --place;
                            }
                            if (place == all.size())
                                all.push_back(p);
                            else
                                all[place] = p;
                            saveParked();
                            note("Parked. You find it here again, also after loading");
                        });
                    });
                return;
            }
            // Clear colours, one after the other; most of the game's 126 are shades of grey.
            static constexpr int kPaint[][2] = {{3, 0}, {6, 0}, {2, 1}, {1, 1}, {0, 0}, {5, 1}, {7, 1}, {16, 0}, {3, 1}, {79, 1}};
            const int *paint = kPaint[s.paint];
            if (o.model == 0)
                s.paint = (s.paint + 1) % 10u;
            const int first = paint[0], second = paint[1], wheel = 1073 + static_cast<int>(dice(s, 13));
            if (o.model == 0)
                add(s, [car, first, second](Code &c) { c.op(0x0229).i32(car).shortest(first).shortest(second); });
            else if (o.model == 4)
                add(s, [car](Code &c) { c.op(0x0A30).i32(car); });
            else
            {
                // Can this vehicle be changed at all (bikes and boats cannot)? Then its list of parts has a first entry.
                const int place = 0, part = o.model == 1 ? wheel : o.model == 2 ? 1010 : 1087;
                add(s, [car, place](Code &c) { c.op(0x06E5).i32(car).i8(place).local(0); }, [&s, car, part, place, o](const Results &can) {
                    if (logging())
                        std::fprintf(stderr, "[mods] vehicle %u, place %d: part %d\n", car, place, can.i[0]);
                    if (can.i[0] <= 0)
                    {
                        note("This vehicle does not take that part");
                        return;
                    }
                    add(s, [part](Code &c) { c.op(0x06E9).shortest(part); c.op(0x038B); }, {}, 0.3);
                    add(s, [car, part](Code &c) { c.op(0x06E7).i32(car).shortest(part).local(0); c.op(0x06EB).shortest(part); });
                    pay(s, o.price);
                });
                return;
            }
            pay(s, o.price);
        });
    }

    // Weapons that are not in the hand: rifle or heavy weapon and shotgun on the back, pistol on the hip.
    inline int modelOf(int type)
    {
        switch (type)
        {
        case 22: return 346; case 23: return 347; case 24: return 348; case 25: return 349; case 26: return 350; case 27: return 351;
        case 28: return 352; case 29: return 353; case 30: return 355; case 31: return 356; case 32: return 372; case 33: return 357;
        case 34: return 358; case 35: return 359; case 36: return 360; case 37: return 361; case 38: return 362;
        default: return 0;
        }
    }
    // Place and angles in degrees while he stands, seen from the middle of his body: right, ahead, up.
    inline constexpr float kPlace[3][6] = {
        {-0.02f, -0.19f, 0.22f, 0.0f, 55.0f, 0.0f}, {0.04f, -0.15f, 0.20f, 0.0f, 125.0f, 0.0f}, {0.21f, 0.02f, -0.06f, 0.0f, 75.0f, 90.0f}};
    // In a mission nothing is loaded or given back: 0249 would take a model away that the mission has asked for and waits for. CJ's own weapons are in memory.
    inline bool loaded(const uint8_t *m, int model) { return (rd<uint8_t>(m, 0x007C4806u + 12u * static_cast<uint32_t>(model)) & 7u) == 1u; } // as command 0248
    inline void weapons(const uint8_t *m, State &s, int32_t handle, bool visible)
    {
        int32_t want[3] = {};
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed);
        if (visible && validPtr(ped))
        {
            const int active = static_cast<int8_t>(rd<uint8_t>(m, ped + kPedActiveSlot));
            const auto held = [&](int slot) {
                const uint32_t w = ped + kPedWeapons + static_cast<uint32_t>(slot) * 0x1Cu;
                return slot != active && rd<int32_t>(m, w + 0xCu) > 0 ? modelOf(rd<int32_t>(m, w)) : 0;
            };
            for (const int slot : {5, 6, 7})
                if (want[0] == 0)
                    want[0] = held(slot);
            want[1] = held(3) != 0 ? held(3) : held(4);
            want[2] = held(2);
        }
        for (int i = 0; i < 3; ++i)
        {
            if (want[i] == s.shown[i])
                continue;
            const int32_t old = s.objects[i], model = want[i];
            const bool mission = s.mission;
            if (mission && model != 0 && !loaded(m, model))
                continue;
            s.shown[i] = model;
            s.objects[i] = 0;
            add(s, [old, model, handle, mission](Code &c) {
                if (old != 0)
                    c.op(0x0108).i32(static_cast<uint32_t>(old));
                if (model == 0)
                    return;
                if (!mission)
                {
                    c.op(0x0247).shortest(model);
                    c.op(0x038B);
                }
                c.op(0x04C4).i32(static_cast<uint32_t>(handle)).f(0.0f).f(0.0f).f(3.0f).local(0).local(1).local(2);
            }, [&s](const Results &r) {
                for (int k = 0; k < 3; ++k)
                    s.above[k] = r.f(k);
            });
            if (model == 0)
                continue;
            add(s, [&s, model, handle, i, mission](Code &c) {
                c.op(0x0107).shortest(model).f(s.above[0]).f(s.above[1]).f(s.above[2]).local(3);
                c.op(0x0382).local(3).i8(0);
                c.op(0x069B).local(3).i32(static_cast<uint32_t>(handle));
                for (const float v : kPlace[i])
                    c.f(v);
                if (!mission)
                    c.op(0x0249).shortest(model);
                c.op(0x0750).local(3).i8(0); // not seen before lightWeapons() has had it
            }, [&s, i, model](const Results &r) {
                s.objects[i] = r.i[3];
                add(s, [object = r.i[3]](Code &c) { c.op(0x0750).i32(static_cast<uint32_t>(object)).i8(1); });
                if (logging())
                    std::fprintf(stderr, "[mods] weapon place %d: model %d object %d\n", i, model, r.i[3]);
            });
        }
    }

    // The game fastens an object to the place and the heading of a character, not to his body: when CJ bends down to get into a car or climbs,
    // it stays where his back was. So its place is worked out anew every frame from the bone it hangs on: the upper back, the hips for the pistol.
    struct Pose { float x[3], y[3], z[3], at[3]; };
    inline float dot(const float *p, const float *q) { return p[0] * q[0] + p[1] * q[1] + p[2] * q[2]; }
    inline Pose poseAt(const uint8_t *m, uint32_t matrix)
    {
        Pose p;
        for (uint32_t i = 0; i < 3u; ++i)
            p.x[i] = rd<float>(m, matrix + 4u * i), p.y[i] = rd<float>(m, matrix + 0x10u + 4u * i), p.z[i] = rd<float>(m, matrix + 0x20u + 4u * i), p.at[i] = rd<float>(m, matrix + 0x30u + 4u * i);
        return p;
    }
    // The skeleton: clump, its first atomic, the list of 32 bones with their matrices in the world.
    inline uint32_t bonesOf(const uint8_t *m, uint32_t ped)
    {
        const uint32_t clump = rd<uint32_t>(m, ped + 0x18u), atomic = validPtr(clump) ? rd<uint32_t>(m, clump + 8u) : 0u;
        const uint32_t skeleton = validPtr(atomic) ? rd<uint32_t>(m, atomic + 0x3Cu) : 0u;
        const uint32_t bones = validPtr(skeleton) && rd<uint32_t>(m, skeleton + 4u) == 32u ? rd<uint32_t>(m, skeleton + 8u) : 0u;
        return validPtr(bones) ? bones : 0u;
    }
    inline void fasten(uint8_t *m, uint32_t ped, uint32_t object, int which)
    {
        const uint32_t matrix = rd<uint32_t>(m, ped + 0x14u), bones = bonesOf(m, ped);
        if (bones == 0 || !validPtr(matrix))
            return;
        const Pose body = poseAt(m, matrix), bone = poseAt(m, bones + (which == 2 ? 1u : 3u) * 0x40u);
        // The bone as the body sees it.
        const auto seen = [&body](const float *v, float *to) { to[0] = dot(v, body.x), to[1] = dot(v, body.y), to[2] = dot(v, body.z); };
        const float way[3] = {bone.at[0] - body.at[0], bone.at[1] - body.at[1], bone.at[2] - body.at[2]};
        if (!(dot(way, way) < 4.0f) || !(dot(bone.x, bone.x) > 0.5f && dot(bone.x, bone.x) < 2.0f))
            return;
        Pose now;
        seen(bone.x, now.x), seen(bone.y, now.y), seen(bone.z, now.z), seen(way, now.at);
        // Standing, the bone's x points up, y ahead and z to the left; the back is 0.21 above the middle of the body, the hips 0.02.
        const float *place = kPlace[which];
        const float rest[3] = {which == 2 ? 0.0f : -0.01f, 0.0f, which == 2 ? 0.02f : 0.21f};
        const auto carried = [&now](const float *v, float *to) { // from the body of a standing man to the bone, and with the bone to where it is now
            const float a = v[2], b = v[1], c = -v[0];
            for (int i = 0; i < 3; ++i)
                to[i] = a * now.x[i] + b * now.y[i] + c * now.z[i];
        };
        const float ry = place[4] * 0.01745329f, rz = place[5] * 0.01745329f;
        const float right[3] = {std::cos(rz) * std::cos(ry), std::sin(rz) * std::cos(ry), -std::sin(ry)}, ahead[3] = {-std::sin(rz), std::cos(rz), 0.0f},
                    up[3] = {std::cos(rz) * std::sin(ry), std::sin(rz) * std::sin(ry), std::cos(ry)}, from[3] = {place[0] - rest[0], place[1] - rest[1], place[2] - rest[2]};
        float r[3], f[3], u[3], at[3];
        carried(right, r), carried(ahead, f), carried(up, u), carried(from, at);
        const float sx = std::fmin(std::fmax(f[2], -1.0f), 1.0f);
        const bool upright = std::fabs(sx) > 0.999f;
        const float angles[3] = {std::asin(sx), upright ? 0.0f : std::atan2(-r[2], u[2]), upright ? std::atan2(r[1], r[0]) : std::atan2(-f[0], f[1])};
        for (uint32_t i = 0; i < 3u; ++i)
        {
            wr<float>(m, object + kAttachedTo + 4u + 4u * i, at[i] + now.at[i]);
            wr<float>(m, object + kAttachedTo + 0x10u + 4u * i, angles[i]);
        }
    }
    // How bright the ground makes an object is worked out by the game (0x1B2B80), but not for one that is fastened to
    // somebody: it keeps the 1.0 of a new one and shines, twice as bright as anything by day, more at night. So a weapon on
    // the body gets the value of CJ himself, which is also the one of the weapon in his hand.
    inline void lightWeapons(uint8_t *m, const State &s)
    {
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed);
        if (!validPtr(ped))
            return;
        const bool atWardrobe = rd<uint8_t>(m, ped + kArea) != 0 && rd<uint16_t>(m, kControlsOff) != 0; // he stands behind the door of the changing room
        for (int which = 0; which < 3; ++which)
        {
            const uint32_t object = objectOf(m, s.objects[which]);
            if (object != 0 && rd<uint32_t>(m, object + kAttachedTo) == ped)
            {
                fasten(m, ped, object, which);
                wr<float>(m, object + kBrightness, rd<float>(m, ped + kBrightness));
                // Objects of type 2 go into a saved game. A menu is open: it may be the save page, so they get the type of the
                // shops' objects, which the game treats alike but does not save.
                m[(object + kObjectType) & 0x01FFFFFFu] = static_cast<uint8_t>(s.menuSince != 0 ? 6u : 2u);
                // Hidden with him in a scene (0x66C7F8: a cutscene runs, somebody else plays CJ in it), and in the same rooms as he.
                uint8_t &flags = m[(object + 0x1Cu) & 0x01FFFFFFu];
                const bool seen = !atWardrobe && (rd<uint8_t>(m, ped + kPedFlags + 1u) & 1u) == 0 && (rd<uint8_t>(m, ped + 0x1Cu) & 0x80u) != 0 && rd<uint8_t>(m, 0x0066C7F8u) == 0;
                flags = static_cast<uint8_t>(seen ? flags | 0x80u : flags & ~0x80u);
                m[(object + kArea) & 0x01FFFFFFu] = rd<uint8_t>(m, ped + kArea);
            }
        }
    }

    // Every few seconds somebody nearby stops for a talk with the next passer-by, or for a call.
    inline void people(const uint8_t *m, State &s)
    {
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed), matrix = validPtr(ped) ? rd<uint32_t>(m, ped + 0x14u) : 0u;
        if (!validPtr(matrix))
            return;
        const float x = rd<float>(m, matrix + 0x30u), y = rd<float>(m, matrix + 0x34u), z = rd<float>(m, matrix + 0x38u);
        const float turn = static_cast<float>(dice(s, 628)) * 0.01f, away = 6.0f + static_cast<float>(dice(s, 14));
        const float px = x + away * std::cos(turn), py = y + away * std::sin(turn);
        add(s, [px, py, z](Code &c) {
            c.op(0x073F).f(px).f(py).f(z).f(14.0f).i8(1).i8(0).i8(0).local(0);
            c.op(0x073F).f(px).f(py).f(z).f(14.0f).i8(1).i8(0).i8(0).local(1);
        }, [&s, m](const Results &r) {
            const int32_t first = r.i[0], second = r.i[1];
            if (first <= 0)
                return;
            int32_t one = walks(m, first) ? first : 0, two = walks(m, second) ? second : 0;
            if (one == 0)
                std::swap(one, two);
            bool known = one == 0; // nobody on foot: nothing to do

            for (const int32_t h : s.met)
                known = known || h == one || (two > 0 && h == two);
            const bool fight = !known && two > 0 && two != one && dice(s, 7) == 0;
            const bool talk = !known && !fight && two > 0 && two != one, call = !known && !fight && !talk && dice(s, 3) != 0;
            if (talk || call || fight)
            {
                s.met[s.metAt++ % 12u] = one;
                if (talk || fight)
                    s.met[s.metAt++ % 12u] = two;
            }
            if (logging())
                std::fprintf(stderr, "[mods] people: %d %d %s, %d in vehicles\n", first, second, fight ? "fight" : talk ? "talk" : call ? "call" : "walk on",
                             (first != one && first != two) + (second > 0 && second != one && second != two));
            add(s, [one, two, first, second, talk, call, fight](Code &c) {
                const uint32_t a = static_cast<uint32_t>(one), b = static_cast<uint32_t>(two);
                if (talk)
                {
                    c.op(0x0677).i32(a).i32(b).i8(1).i8(1);
                    c.op(0x0677).i32(b).i32(a).i8(0).i8(1);
                }
                else if (fight)
                {
                    c.op(0x05E2).i32(a).i32(b);
                    c.op(0x05E2).i32(b).i32(a);
                }
                else if (call)
                    c.op(0x0729).i32(a).i8(1);
                c.op(0x01C2).i32(static_cast<uint32_t>(first)); // the game's own again; it goes on with what it was told
                if (second > 0)
                    c.op(0x01C2).i32(static_cast<uint32_t>(second));
            });
        });
    }

    inline bool position(const uint8_t *m, float (&at)[3])
    {
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed);
        uint32_t entity = ped;
        if (validPtr(ped) && (rd<uint8_t>(m, ped + 0x4A5u) & 1u) != 0 && validPtr(rd<uint32_t>(m, ped + 0x5CCu)))
            entity = rd<uint32_t>(m, ped + 0x5CCu); // his vehicle
        const uint32_t matrix = validPtr(entity) ? rd<uint32_t>(m, entity + 0x14u) : 0u;
        if (!validPtr(matrix))
            return false;
        for (uint32_t i = 0; i < 3u; ++i)
            at[i] = rd<float>(m, matrix + 0x30u + 4u * i);
        return true;
    }
    inline void money(State &s, int amount) { add(s, [amount](Code &c) { c.op(0x0109).i8(0).i32(static_cast<uint32_t>(amount)); }); }

    // Pizza: five of nine places in Los Santos, one after the other, each with a dot on the radar and a time.
    inline constexpr float kStops[][3] = {{2416.0f, -1651.4f, 13.4f}, {1502.9f, -1309.9f, 14.0f}, {2230.0f, -1720.0f, 13.5f}, {2220.0f, -1150.0f, 25.8f},
                                          {1480.0f, -1735.0f, 13.5f}, {1830.0f, -2030.0f, 13.5f}, {2420.0f, -1250.0f, 24.0f}, {1000.0f, -1310.0f, 13.4f},
                                          {1388.6f, -928.8f, 34.0f}};
    inline void endJob(State &s, const char *why)
    {
        if (const int32_t blip = s.blip; blip != 0)
            add(s, [blip](Code &c) { c.op(0x0164).i32(static_cast<uint32_t>(blip)); });
        s.blip = 0;
        s.stop = -1;
        s_job.store(0, std::memory_order_relaxed);
        note(why, 4.0);
    }
    inline void nextStop(State &s, const float (&at)[3])
    {
        const int before = s.stop;
        int next = before;
        for (int i = 0; i < 20 && (next == before || std::hypot(kStops[next][0] - at[0], kStops[next][1] - at[1]) < 150.0f); ++i)
            next = static_cast<int>(dice(s, sizeof(kStops) / sizeof(kStops[0])));
        s.stop = next;
        s.timeLeft = 40.0 + std::hypot(kStops[next][0] - at[0], kStops[next][1] - at[1]) / 8.0;
        s_job.store(s.stops + 1, std::memory_order_relaxed);
        const int32_t old = s.blip;
        s.blip = 0;
        add(s, [old, next](Code &c) {
            if (old != 0)
                c.op(0x0164).i32(static_cast<uint32_t>(old));
            c.op(0x018A).f(kStops[next][0]).f(kStops[next][1]).f(kStops[next][2]).local(0);
        }, [&s](const Results &r) { s.blip = r.i[0]; });
    }
    inline void job(State &s, const float (&at)[3], double passed)
    {
        const float way = std::hypot(kStops[s.stop][0] - at[0], kStops[s.stop][1] - at[1]);
        s.timeLeft -= passed;
        s_jobWay.store(static_cast<int>(way), std::memory_order_relaxed);
        s_jobTime.store(static_cast<int>(s.timeLeft), std::memory_order_relaxed);
        if (s.timeLeft <= 0)
            endJob(s, "Too late, the pizza is cold");
        else if (way < 14.0f)
        {
            money(s, 60 + static_cast<int>(s.timeLeft));
            if (++s.stops >= 5)
            {
                money(s, 300);
                endJob(s, "All pizzas delivered: $300 extra");
            }
            else
            {
                note("Delivered! On to the next one");
                nextStop(s, at);
            }
        }
    }

    // Somebody near CJ is robbed. Who stops the thief gets a reward.
    inline void letGo(State &s, const char *say)
    {
        const uint32_t one = static_cast<uint32_t>(s.thief), two = static_cast<uint32_t>(s.victim), blip = static_cast<uint32_t>(s.blip);
        add(s, [one, two, blip](Code &c) {
            if (blip != 0)
                c.op(0x0164).i32(blip);
            c.op(0x01C2).i32(one);
            c.op(0x01C2).i32(two);
        });
        s.thief = s.victim = s.blip = 0;
        note(say, 4.0);
    }
    inline void robbery(const uint8_t *m, State &s, const float (&at)[3])
    {
        const float x = at[0], y = at[1], z = at[2];
        add(s, [x, y, z](Code &c) {
            c.op(0x073F).f(x).f(y).f(z).f(28.0f).i8(1).i8(0).i8(0).local(0);
            c.op(0x073F).f(x).f(y).f(z).f(28.0f).i8(1).i8(0).i8(0).local(1);
            c.op(0x073F).f(x).f(y).f(z).f(28.0f).i8(1).i8(0).i8(0).local(2);
        }, [&s, m](const Results &r) {
            const auto found = twoWalkers(m, s, r);
            const int32_t one = found.first, two = found.second;
            if (one == 0)
            {
                s.nextEvent = seconds() + 15.0;
                return;
            }
            s.thief = one, s.victim = two, s.eventLeft = 60.0;
            if (logging())
                std::fprintf(stderr, "[mods] robbery: %d takes from %d\n", one, two);
            note("Help! A robbery: stop the thief (see the radar)", 5.0);
            add(s, [one, two](Code &c) {
                c.op(0x05E2).i32(static_cast<uint32_t>(one)).i32(static_cast<uint32_t>(two));
                c.op(0x0187).i32(static_cast<uint32_t>(one)).local(0);
            }, [&s](const Results &b) { s.blip = b.i[0]; });
        });
    }
    inline void watchRobbery(State &s)
    {
        const uint32_t one = static_cast<uint32_t>(s.thief), two = static_cast<uint32_t>(s.victim);
        add(s, [one, two](Code &c) { c.op(0x0226).i32(one).local(0); c.op(0x0226).i32(two).local(1); }, [&s](const Results &r) {
            if (s.thief == 0)
                return;
            if (r.i[0] <= 0)
            {
                letGo(s, "Thank you! Take these $150");
                money(s, 150);
            }
            else if (r.i[1] <= 0)
                letGo(s, "The thief got what he wanted");
        });
    }

    // Vehicles that were parked for good: there when CJ comes near, given back to the game when he is far away.
    inline bool parkedVehicles(const uint8_t *m, State &s, const float (&at)[3])
    {
        auto &all = parked();
        for (size_t i = 0; i < all.size(); ++i)
        {
            const Parked p = all[i];
            const float way = std::hypot(p.x - at[0], p.y - at[1]);
            if (p.handle == 0 && way < 90.0f && std::fabs(p.z - at[2]) < 60.0f)
            {
                all[i].handle = -1;
                add(s, [p](Code &c) {
                    c.op(0x0247).shortest(p.model);
                    c.op(0x038B);
                    c.op(0x0674).shortest(p.model).type(14).raw("\x08", 1).raw(s_plate, 8);
                    c.op(0x00A5).shortest(p.model).f(p.x).f(p.y).f(p.z).local(3);
                    c.op(0x0175).local(3).f(p.heading);
                    c.op(0x0229).local(3).shortest(p.first).shortest(p.second);
                    c.op(0x0249).shortest(p.model);
                }, [i, p](const Results &r) {
                    if (i < parked().size())
                        parked()[i].handle = r.i[3];
                    if (logging())
                        std::fprintf(stderr, "[mods] parked vehicle %d is there: %d\n", p.model, r.i[3]);
                });
                return true;
            }
            const float away = p.handle > 0 ? gta_sa_mods2::wayTo(m, p.handle, at) : 0.0f; // to the vehicle itself, wherever CJ took it
            if (away < 0.0f && way > 100.0f) // burnt out, or it was never ours: a new one, not before his eyes
            {
                if (logging())
                    std::fprintf(stderr, "[mods] parked vehicle %d is gone\n", p.model);
                all[i].handle = 0;
                continue;
            }
            if (away > 220.0f)
            {
                all[i].handle = 0;
                add(s, [p](Code &c) { c.op(0x01C3).i32(static_cast<uint32_t>(p.handle)); });
                return true;
            }
        }
        return false;
    }

    // Weak: CJ stops for breath now and then when he stands around.
    inline void tired(State &s, int32_t ped)
    {
        add(s, [ped](Code &c) { c.op(0x0226).i32(static_cast<uint32_t>(ped)).local(0); }, [&s, ped](const Results &r) {
            if (r.i[0] <= 0 || r.i[0] >= 25)
                return;
            if (logging())
                std::fprintf(stderr, "[mods] weak: health %d\n", r.i[0]);
            add(s, [ped](Code &c) {
                c.op(0x0605).i32(static_cast<uint32_t>(ped)).type(14).raw("\x0AIDLE_TIRED", 11).type(14).raw("\x03PED", 4);
                c.f(4.0f).i8(0).i8(0).i8(0).i8(0).shortest(2600);
            });
        });
    }

    // After an arrest: a cell of the police station in Los Santos (interior 6), then back to where the game let CJ out.
    inline void goTo(State &s, int32_t handle, int area, float x, float y, float z, std::function<void()> then)
    {
        const uint32_t ped = static_cast<uint32_t>(handle);
        add(s, [](Code &c) { controls(c, false); c.op(0x0169).i8(0).i8(0).i8(0); fade(c, false, 500); c.wait(700); });
        add(s, [ped, area, x, y, z](Code &c) {
            c.op(0x04D7).i32(ped).i8(1);
            c.op(0x04BB).i8(area);
            c.op(0x0860).i32(ped).i8(area);
            c.op(0x04E4).f(x).f(y);
            c.op(0x03CB).f(x).f(y).f(z);
            c.op(0x00A1).i32(ped).f(x).f(y).f(z);
            c.wait(600);
        });
        add(s, [ped, x, y, z](Code &c) {
            c.op(0x04E4).f(x).f(y);
            c.op(0x03CB).f(x).f(y).f(z);
            c.op(0x00A1).i32(ped).f(x).f(y).f(z);
            c.op(0x04D7).i32(ped).i8(0);
            c.op(0x0373);
            c.wait(300);
            fade(c, true, 900);
            controls(c, true);
        }, [then](const Results &) { then(); });
    }
    inline void jail(const uint8_t *m, State &s, int32_t handle, int howLong)
    {
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed), matrix = validPtr(ped) ? rd<uint32_t>(m, ped + 0x14u) : 0u;
        if (!validPtr(matrix))
            return;
        s.busy = true;
        for (uint32_t i = 0; i < 3u; ++i)
            s.outside[i] = rd<float>(m, matrix + 0x30u + 4u * i);
        s.outsideArea = rd<uint8_t>(m, ped + kArea); // the street, as far as the game itself lets him out
        goTo(s, handle, 6, 264.6f, 77.6f, 1000.0f, [&s, howLong] { s.jailLeft = howLong; });
    }
    inline constexpr float kOfficer[5] = {268.5f, 79.5f, 1001.0f, 265.9f, 77.8f}; // where he appears, where he walks to
    inline void release(uint8_t *m, State &s, int32_t handle)
    {
        const int hour = (rd<uint8_t>(m, kHour) + 12) % 24, minute = rd<uint8_t>(m, kMinute);
        s_jail.store(0, std::memory_order_relaxed);
        const float x = kOfficer[0], y = kOfficer[1], z = kOfficer[2], tx = kOfficer[3], ty = kOfficer[4];
        note("Get up! You can go", 3.0);
        add(s, [](Code &c) { c.op(0x0247).shortest(280); c.op(0x038B); });
        add(s, [&s, x, y, z, tx, ty, playerPed = handle](Code &c) { // an officer of the station comes to the cell; CJ turns to the bars, which are east of him
            c.op(0x0173).i32(static_cast<uint32_t>(playerPed)).f(270.0f);
            c.op(0x0373);
            c.op(0x009A).i8(6).shortest(280).f(x).f(y).f(z).local(3);
            c.op(0x05D3).local(3).f(tx).f(ty).f(z).i8(4).shortest(5000);
            c.op(0x0249).shortest(280);
            c.wait(3800);
        }, [&s](const Results &r) { s.officer = r.i[3]; });
        goTo(s, handle, s.outsideArea, s.outside[0], s.outside[1], s.outside[2] - 1.0f, [&s, hour, minute] {
            const int32_t officer = s.officer;
            s.officer = 0;
            add(s, [hour, minute, officer](Code &c) {
                c.op(0x00C0).i8(hour).i8(minute);
                if (officer > 0)
                    c.op(0x009B).i32(static_cast<uint32_t>(officer));
            }, [&s](const Results &) {
                s.busy = false;
                note("You are free again. Stay out of trouble.");
            });
        });
    }
    inline void eat(State &s, int32_t ped, int more)
    {
        add(s, [ped](Code &c) { c.op(0x0226).i32(static_cast<uint32_t>(ped)).local(0); }, [&s, ped, more](const Results &r) {
            if (logging())
                std::fprintf(stderr, "[mods] health %d, %d more\n", r.i[0], more);
            if (r.i[0] < 100)
                add(s, [ped, more, now = r.i[0]](Code &c) { c.op(0x0223).i32(static_cast<uint32_t>(ped)).shortest(std::min(100, now + more)); });
        });
    }
    inline bool inMissionToo(int model) { return model == 0 || model == 1 || model == 2 || model == 11 || model == 12; } // food, drinks and armour change nothing in it
    inline void phone(const uint8_t *m, State &s, int32_t ped, const Offer &o)
    {
        float at[3];
        if (!position(m, at))
            return;
        const auto close = [&s] { closeShop(s); };
        if (s.mission && !inMissionToo(o.model))
        {
            note("Not during a mission");
            return;
        }
        if (gta_sa_mods2::choose(m, s, o.model, o.price))
            return;
        switch (o.model)
        {
        case 0:
            if (s_meals.load(std::memory_order_relaxed) <= 0)
            {
                note("Nothing left to eat: order something");
                return;
            }
            s_meals.fetch_sub(1, std::memory_order_relaxed);
            eat(s, ped, 40);
            note("That was good");
            return;
        case 12:
            if (s_drinks.load(std::memory_order_relaxed) <= 0)
            {
                note("Nothing left to drink: order something");
                return;
            }
            s_drinks.fetch_sub(1, std::memory_order_relaxed);
            eat(s, ped, 15);
            note("Refreshing");
            return;
        case 1:
            s_meals.fetch_add(3, std::memory_order_relaxed);
            note("Three meals are in your pockets");
            break;
        case 2:
            add(s, [ped](Code &c) { c.op(0x035F).i32(static_cast<uint32_t>(ped)).i8(100); });
            break;
        case 3:
            if (s_lastModel == 0)
            {
                note("You have not bought a vehicle yet");
                return;
            }
            buyVehicle(m, s, Offer{"from the mechanic", s_lastModel, o.price}); // closes the menu itself, too
            return;
        case 4:
            pay(s, o.price);
            close();
            goTo(s, ped, 0, 2495.3f, -1668.0f, 12.5f, [] { note("Home"); });
            return;
        default:
            if (s.stop < 0 && s.thief == 0)
            {
                buyVehicle(m, s, Offer{"Pizzaboy", 448, 0}, [&s, x = at[0], y = at[1], z = at[2]] {
                    s.stops = 0;
                    nextStop(s, {x, y, z});
                });
                return;
            }
            close();
            if (s.stop >= 0)
                endJob(s, "Enough pizza for today");
            else
                note("First the thief, then the pizza");
            return;
        }
        pay(s, o.price);
    }
}
#endif

// Once per frame, after gta_sa_fps::tick (whose drawing ours calls) and before gta_sa_tour::tick.
inline void tick(uint8_t *m, bool onFoot, bool inVehicle)
{
#if defined(GTA_TOUR_SHOTS)
    using namespace detail;
    static const bool any = setting("PS2X_GTA_MODS", 1) != 0; // 0: nothing of ours at all, not even the menu
    static const int jailSeconds = setting("PS2X_GTA_MODS_JAIL", 40);
    if (!any)
    {
        gta_sa_clouds::s_on.store(false, std::memory_order_relaxed); // the clouds are drawn elsewhere and do not ask for the variable
        return;
    }
    static bool s_hooked = false;
    if (!s_hooked)
    {
        s_hooked = true;
        loadMods();
        loadParked();
        loadPlate();
        s_next = ps2x::overlay::callback();
        ps2x::overlay::setCallback(&overlay);
    }
    if (s_look.load(std::memory_order_relaxed) != 0 && s_mod[kModAll].load(std::memory_order_relaxed))
        gta_sa_look::watch(m);
    State &s = state();
    const double now = seconds();
    const uint32_t time = rd<uint32_t>(m, kTimeMs);
    // Another game was loaded: nothing of ours is in it. Its clock is behind ours, or far ahead: from one frame to the next it moves less than a second.
    if (time < s.lastTime || (s.lastTime != 0 && time - s.lastTime > 3000u))
    {
        gta_sa_mods2::reset(m);
        if (s.script != 0 && alive(m, s.script))
            remove(m, s.script);
        s = State{};
        s_menuOpen.store(false, std::memory_order_relaxed);
        s_jail.store(0, std::memory_order_relaxed);
        s_job.store(0, std::memory_order_relaxed);
        for (Parked &p : parked())
            p.handle = 0;
    }
    if (const bool mission = gta_sa_mods2::missionOn(m); mission != s.mission)
    {
        s.mission = mission;
        if (logging())
            std::fprintf(stderr, "[mods] mission: %s\n", mission ? "begins" : "over");
    }
    const bool moving = time != s.lastTime && s.lastTime != 0; // false in the pause menu
    s.lastTime = time;
    const double passed = moving ? std::min(now - s.lastTick, 0.25) : 0.0;
    s.lastTick = now;
    // The clock alone does not tell: it goes on for a moment while the save page opens, and in it.
    const bool inGame = onFoot || inVehicle;
    if (inGame)
        s.menuSince = 0;
    else if (s.menuSince == 0)
        s.menuSince = now;
    gta_sa_mods2::hideMarks(m, s);
    if (inGame && moving && !s.asleep.empty())
        getUp(m, s, now);
    advance(m, s, now, inGame && moving);
    if (s.menuSince != 0 && now - s.menuSince > 0.1)
        lieDown(m, s);
    if (inGame && moving && !s.swept)
        s.swept = true, sweep(m, s);
    lightWeapons(m, s);

    static const bool testing = setting("PS2X_GTA_MODS_TEST", 0) != 0;
    const auto bodyWeapons = [m](bool loose) { // weapon objects that would go into a saved game (types 2 and 6); loose = they hang on nobody
        const uint32_t pool = rd<uint32_t>(m, kObjectPool), first = validPtr(pool) ? rd<uint32_t>(m, pool) : 0u, flags = validPtr(pool) ? rd<uint32_t>(m, pool + 4u) : 0u;
        int found = 0;
        for (uint32_t i = 0; validPtr(first) && validPtr(flags) && i < std::min(rd<uint32_t>(m, pool + 8u), 1000u); ++i)
        {
            const uint32_t object = first + i * kObjectSize, model = rd<uint16_t>(m, object + 0x22u);
            if ((rd<uint8_t>(m, flags + i) & 0x80u) == 0 && model >= 346u && model <= 372u && (rd<uint8_t>(m, object + kObjectType) & ~4u) == 2u && (!loose || rd<uint32_t>(m, object + kAttachedTo) == 0u))
                ++found;
        }
        return found;
    };
    if (testing) // tests only: how many scripts run, how many of them are ours, and the opening mission can be ended at once
    {
        static double s_nextState = 0;
        static int s_intro = setting("PS2X_GTA_MODS_TEST_INTRO", 0); // 1 = at once, more = after so many seconds
        static const double s_begin = now;
        if (now >= s_nextState)
        {
            s_nextState = now + 5.0;
            int all = 0, ours = 0, free = 0;
            std::string missions;
            uint32_t one = rd<uint32_t>(m, kActiveScripts);
            for (uint32_t n = 0; n < kSlotCount && isSlot(one); ++n, one = rd<uint32_t>(m, one))
            {
                ++all, ours += std::memcmp(m + one + kName, "mods", 5) == 0;
                if (rd<uint8_t>(m, one + gta_sa_tour::detail::kMission) != 0)
                    missions += std::string(" ") + reinterpret_cast<const char *>(m + one + kName);
            }
            one = rd<uint32_t>(m, kFreeScripts);
            for (uint32_t n = 0; n < kSlotCount && isSlot(one); ++n, one = rd<uint32_t>(m, one))
                ++free;
            const uint32_t at = rd<uint32_t>(m, 0x0066BC90u), ped = rd<uint32_t>(m, kPlayerPed);
            std::fprintf(stderr, "[mods] state: scripts %d, ours %d, free %d, mission variable %d, script%s, state %u, area %u, busy %d, pieces %zu, list %d, weapon objects %d, loose %d, up and down %.1f m/s\n", all, ours, free,
                         at != 0 && at < 0x20000u ? rd<int32_t>(m, 0x006B2770u + at) : -1, missions.empty() ? " none" : missions.c_str(), rd<uint8_t>(m, kPlayerState),
                         validPtr(ped) ? rd<uint8_t>(m, ped + kArea) : 0u, s.busy ? 1 : 0, s.pieces.size(), s_menuOpen.load(std::memory_order_relaxed) ? 1 : 0, bodyWeapons(false), bodyWeapons(true), validPtr(ped) ? 50.0f * rd<float>(m, ped + 0x4Cu) : 0.0f);
        }
        static const char *const s_boom = std::getenv("PS2X_GTA_MODS_TEST_BOOM"); // seconds into a mission, then the place: a rocket hits there
        static double s_boomAt = 0;
        static bool s_boomDone = false;
        static float b[4] = {};
        s_boomAt = !s.mission ? 0.0 : s_boomAt == 0 ? now : s_boomAt;
        if (s_boom != nullptr && s_boomAt != 0 && !s_boomDone && std::sscanf(s_boom, "%f %f %f %f", b, b + 1, b + 2, b + 3) == 4 && now - s_boomAt > b[0])
        {
            s_boomDone = true;
            std::fprintf(stderr, "[mods] test: a rocket in the mission\n");
            add(s, [x = b[1], y = b[2], z = b[3]](Code &c) { c.op(0x020C).f(x).f(y).f(z).i8(2); });
        }
        const bool afterRocket = s_intro < 0 && s_boomDone && s_boomAt != 0 && now - s_boomAt > b[0] + 0.7;
        if (((s_intro > 0 && now - s_begin >= s_intro) || afterRocket) && s.script == 0 && s.pieces.empty() && onFoot && rd<uint8_t>(m, kPlayerState) == 0u && rd<uint8_t>(m, kBars) == 0 && rd<uint16_t>(m, kControlsOff) == 0)
        {
            s_intro = 0;
            std::fprintf(stderr, "[mods] test: the opening mission is ended\n");
            const uint16_t at = static_cast<uint16_t>(rd<uint32_t>(m, 0x0066BC90u));
            add(s, [at](Code &c) { c.op(0x0459).type(14).raw("\x05INTRO", 6); c.op(0x0004).type(2).raw(&at, 2).i8(0); fade(c, true, 0); });
        }
    }
    int keys = s_keys.exchange(0, std::memory_order_acquire);
    if (keys == 0 && now < s.keysUntil) // pressed while a piece of script ran
        keys = s.waitingKeys;
    s.waitingKeys = 0;
    const uint8_t player = rd<uint8_t>(m, kPlayerState);
    if (player == 2u)
        s.arrested = true;
    const int32_t handle = static_cast<int32_t>(playerHandle(m));
    const bool playing = moving && (onFoot || inVehicle) && player == 0u && handle != 0 && rd<uint8_t>(m, kBars) == 0;
    // The game's clock stands still for single frames while it loads something: that is not a pause.
    const bool still = !playing && now - s.lastPlaying < 0.2;
    if (playing)
        s.lastPlaying = now;
    s_playing.store(playing || still, std::memory_order_relaxed);
    s_walking.store(onFoot, std::memory_order_relaxed);
    if (player != 0u) // dead or arrested
    {
        s.firstPerson = false;
        gta_sa_mods2::rebuildAll(m);
    }
    else if (moving && !on(kModDestroy)) // switched off in the menu: what came down stands again
        gta_sa_mods2::rebuildAll(m);
    if (moving)
        gta_sa_mouselook::s_firstPerson = s.firstPerson && playing; // off in a scene
    gta_sa_mods2::frame(m, s, playing || still, passed, now);
    gta_sa_phone::frame(m, s, handle, (playing || still) && onFoot, moving, now);
    if (!playing)
    {
        if (keys != 0 && now >= s.keysUntil)
            s.keysUntil = now + 2.5;
        s.waitingKeys = still ? keys : 0;
        if (!still)
            s.freeSince = 0;
        if (!still && s_menuOpen.load(std::memory_order_relaxed)) // the pause menu or a scene: closed, the controls come back afterwards
        {
            if (logging())
                std::fprintf(stderr, "[mods] list closed: a scene or a menu\n");
            s_typing.store(false, std::memory_order_release);
            s_menuOpen.store(false, std::memory_order_release);
            s.closing = true;
        }
        return;
    }
    if (s.freeSince == 0)
        s.freeSince = now;
    if (s.closing)
    {
        s.closing = false;
        gta_sa_mods2::closed(s);
        closeShop(s);
    }

    if (s_menuOpen.load(std::memory_order_relaxed))
    {
        const int kind = s_menuKind.load(std::memory_order_relaxed);
        // A list belongs to the place where it was opened: out of the vehicle, into another one or moved by a scene, and it closes.
        float here[3] = {};
        const bool moved = position(m, here) && std::hypot(here[0] - s.listAt[0], here[1] - s.listAt[1], here[2] - s.listAt[2]) > (inVehicle ? 60.0f : 5.0f);
        if ((kind == 1 ? !inVehicle : !onFoot) || moved)
        {
            if (logging())
                std::fprintf(stderr, "[mods] list %d closed by itself\n", kind);
            s_typing.store(false, std::memory_order_release);
            gta_sa_mods2::closed(s);
            closeShop(s);
            return;
        }
        if (kind == 2)
            return gta_sa_phone::list(m, s, handle, keys, now);
        const int count = countOf(kind);
        if (s_typing.load(std::memory_order_acquire))
            return;
        int row = s_menuRow.load(std::memory_order_relaxed);
        row = (row + ((keys & kDown) ? 1 : 0) - ((keys & kUp) ? 1 : 0) + count) % count;
        if (logging() && (keys & (kUp | kDown)) != 0)
            std::fprintf(stderr, "[mods] row %d\n", row);
        s_menuRow.store(row, std::memory_order_relaxed);
        if ((keys & kEnter) && s.script == 0 && s.pieces.empty())
        {
            const Offer &o = offersOf(kind)[row];
            if (kind == 4)
                switchMod(o.model);
            else if (s_money.load(std::memory_order_relaxed) < o.price)
                note("Not enough money");
            else if (kind == 0 && o.model == 1)
                s_typing.store(true, std::memory_order_release);
            else if (kind == 3)
                gta_sa_mods2::choose(m, s, o.model, o.price);
            else if (kind == 1)
                work(m, s, handle, o);
            else
                buyVehicle(m, s, o);
        }
        else if (keys & (kShop | kPhone | kMods))
        {
            gta_sa_mods2::closed(s);
            closeShop(s);
        }
        return;
    }
    if (s.jailLeft > 0)
    {
        s.jailLeft -= passed;
        s_jail.store(static_cast<int>(s.jailLeft + 0.99), std::memory_order_relaxed);
        if (s.jailLeft <= 0)
            release(m, s, handle);
        return;
    }
    float at[3] = {};
    const bool known = position(m, at);
    if (s.stop >= 0 && known)
    {
        if ((keys & kTestJail) && s.script == 0 && s.pieces.empty()) // tests only: at the customer at once
            goTo(s, handle, 0, kStops[s.stop][0], kStops[s.stop][1], kStops[s.stop][2] - 1.0f, [] {});
        if (s.script == 0 && s.pieces.empty())
            job(s, at, passed);
    }
    else if (s.thief != 0)
    {
        s.eventLeft -= passed;
        if (s.script == 0 && s.pieces.empty() && now >= s.nextLook)
        {
            s.nextLook = now + 1.0;
            if (s.eventLeft <= 0)
                letGo(s, "The thief is gone");
            else
                watchRobbery(s);
        }
    }
    // The player must have had the controls for a moment: no scene, no mission text of the first second.
    if (s.busy || s.script != 0 || !s.pieces.empty() || rd<uint16_t>(m, kControlsOff) != 0 || now - s.freeSince < 2.0)
    {
        if (keys != 0 && now >= s.keysUntil)
            s.keysUntil = now + 2.5;
        s.waitingKeys = keys;
        return;
    }
    s.keysUntil = 0;
    if (!on(kModView) && s.firstPerson)
        s.firstPerson = false;
    const bool off = ((keys & kSleep) && !on(kModSleep)) || ((keys & kShop) && !on(kModShop)) || ((keys & kPhone) && !on(kModPhone)) || ((keys & kView) && !on(kModView));
    if (s.mission) // what waits until it is over: the cell, sleeping, buying, everything with people
    {
        if (gta_sa_mods2::mission(m, s, onFoot, now))
            return;
        if (s.thief != 0)
            letGo(s, "The thief is gone");
        else if (s.stop >= 0)
            endJob(s, "No more pizza: you have something else to do");
        else if (keys & (kSleep | kShop | kMods))
            note("Not during a mission");
        else if (off)
            note(switchedOff());
        else if ((keys & kPhone) && onFoot)
            openShop(m, s, 2);
        else if (keys & kPhone)
            note("Phone: get out of the vehicle first");
        else if (keys & kView)
            s.firstPerson = !s.firstPerson;
        else if (on(kModWeapons) && now >= s.nextWeapons)
        {
            s.nextWeapons = now + 0.25;
            weapons(m, s, handle, onFoot && !s.firstPerson);
        }
        return;
    }
    if ((s.arrested || (keys & kTestJail)) && onFoot)
    {
        s.arrested = false;
        if (jailSeconds > 0 && on(kModJail))
        {
            if (logging())
                std::fprintf(stderr, "[mods] to the cell\n");
            jail(m, s, handle, jailSeconds);
            return;
        }
    }
    if (keys & kMods)
    {
        // Not while something runs that a switch would cut off in the middle.
        if (!onFoot)
            note("Mod menu: get out of the vehicle first");
        else if (gta_sa_mods2::inHouse())
            note("Mod menu: not in the house of somebody else");
        else if (s.stop >= 0 || s.thief != 0)
            note("Mod menu: first finish the job");
        else
            openShop(m, s, 4);
    }
    else if (off)
        note(switchedOff());
    else if ((keys & kSleep) && onFoot && gta_sa_mods2::inHouse())
        note("Not in the house of somebody else"); // a game saved in here could not be continued
    else if ((keys & kSleep) && onFoot)
        sleep(m, s, handle);
    else if (keys & kShop)
        openShop(m, s, inVehicle ? 1 : 0);
    else if ((keys & kPhone) && onFoot)
        openShop(m, s, 2);
    else if (keys & (kSleep | kPhone))
        note(keys & kPhone ? "Phone: get out of the vehicle first" : "Sleep: get out of the vehicle first");
    else if (keys & kView)
    {
        s.firstPerson = !s.firstPerson;
        if (logging())
            std::fprintf(stderr, "[mods] first person %s\n", s.firstPerson ? "on" : "off");
    }
    else if (gta_sa_mods2::idle(m, s, onFoot, passed, now))
        ;
    else if (on(kModShop) && known && now >= s.nextLook && s.thief == 0 && !parked().empty() && parkedVehicles(m, s, at))
        s.nextLook = now + 0.5;
    else if (now >= s.nextWeapons)
    {
        s.nextWeapons = now + 0.25;
        weapons(m, s, handle, on(kModWeapons) && onFoot && !s.firstPerson); // off: what CJ carries is taken away
    }
    else if (on(kModPeople) && now >= s.nextPeople)
    {
        s.nextPeople = now + 2.5;
        people(m, s);
    }
    else if (on(kModTired) && onFoot && now >= s.nextTired)
    {
        s.nextTired = now + 7.0;
        tired(s, handle);
    }
    else if (on(kModPeople) && known && s.thief == 0 && s.stop < 0 && now >= s.nextEvent)
    {
        static const int every = setting("PS2X_GTA_MODS_EVENTS", 180); // seconds between two robberies
        if (s.nextEvent != 0 && every > 0)
            robbery(m, s, at);
        s.nextEvent = now + (every > 0 ? every * (0.6 + 0.01 * dice(s, 80)) : 1e9);
    }
#else
    (void)m, (void)onFoot, (void)inVehicle;
#endif
}
// Right after the game has read its controllers (CPad::UpdatePads): what belongs to the extras is taken out, before anything of the game looks.
// CPad 0x7016C0, the next one 0x94 behind it (0x248ED0): twenty s16, the first four are the sticks, +0x18 is Start.
inline void afterPads(uint8_t *m)
{
#if defined(GTA_TOUR_SHOTS)
    using namespace detail;
    static const bool on = setting("PS2X_GTA_MODS", 1) != 0;
    if (!on)
        return;
    constexpr uint32_t kPad = 0x7016C0u, kPadSize = 0x94u;
    static uint32_t s_hidden = 0, s_down[4] = {}; // hidden: one bit for each of the twenty values
    static double s_listSeen = 0;
    uint32_t held = 0;
    for (uint32_t i = 0; i < 20u; ++i)
        held |= rd<int16_t>(m, kPad + 2u * i) != 0 || rd<int16_t>(m, kPad + kPadSize + 2u * i) != 0 ? 1u << i : 0u;
    if (padTest())
    {
        uint32_t down = 0;
        for (uint32_t i = 0; i + 1u < kPadCount; ++i)
            down |= rd<int16_t>(m, kPad + kPadButtons[i].field) != 0 ? 1u << i : 0u;
        s_testPad.store(down, std::memory_order_relaxed);
    }
    uint32_t ours = s_padTaken.exchange(0, std::memory_order_relaxed);
    for (int pad = 0; pad < 4; ++pad)
    {
        const uint32_t now = padNow(pad);
        if ((now & kPs) != 0)
            ours |= now & ~s_down[pad];
        s_down[pad] = now;
    }
    for (uint32_t i = 0; i < kPadCount; ++i)
        if (kPadButtons[i].withPs && (ours & 1u << i) != 0)
            s_hidden |= 1u << (kPadButtons[i].field / 2u);
    const double now = seconds();
    uint32_t hide = 0;
    if (s_menuOpen.load(std::memory_order_acquire))
        s_listSeen = now;
    if (now - s_listSeen < 0.25)
        hide = 0xFu, s_hidden |= held & ~0xFu & ~(1u << 12); // the sticks only as long as the list is open
    if (atTheDoor() > now)
        rawTriangle() = rd<int16_t>(m, kPad + 0x1Eu) != 0, s_hidden |= held & 1u << 15;
    // D-pad up or down held, then one more button (kCombos). The game gets the D-pad a little later: a short tap when it is let go, a long one
    // after `wait` (on foot the list of the buttons is on the screen before that). With a combination it gets neither the D-pad nor the button.
    {
        static uint32_t s_before = 0;
        static int s_direction = 0, s_tapLooks = 0, s_tapDirection = 0; // looks: how often the game still has to see a short tap
        static double s_since = 0.0;
        static bool s_used = false, s_given = false, s_triangleTaken = false, s_onPad = false; // onPad: a controller holds the D-pad, not the keyboard
        static int s_looks = 0;
        uint32_t first = 0; // controller 1
        for (uint32_t i = 4; i < 20u; ++i)
            first |= rd<int16_t>(m, kPad + 2u * i) != 0 ? 1u << i : 0u;
        const uint32_t fresh = first & ~s_before;
        s_before = first;
        const bool walking = s_walking.load(std::memory_order_relaxed);
        const double wait = walking ? 1.0 : 0.5;
        const bool ps = ((padNow(0) | padNow(1) | padNow(2) | padNow(3)) & kPs) != 0;
        if (!s_playing.load(std::memory_order_relaxed) || s_menuOpen.load(std::memory_order_relaxed) || ps || rd<uint16_t>(m, kControlsOff) != 0) // also shops and lists of the game
        {
            if (s_direction != 0 && (s_used || !s_given))
                s_hidden |= first & 1u << (7 + s_direction); // a menu or list has just opened: it must not take the held D-pad for a new press
            s_direction = s_tapLooks = 0;
        }
        else if (s_direction == 0 && (fresh & 3u << 8) != 0 && (first & 3u << 8) != 3u << 8)
        {
            s_direction = (fresh & 1u << 8) != 0 ? 1 : 2;
            s_since = now;
            s_used = s_given = s_onPad = false;
            s_tapLooks = s_looks = 0;
        }
        if (s_direction != 0)
        {
            const uint32_t bit = 1u << (7 + s_direction);
            if ((first & bit) == 0)
            {
                if (!s_used && !s_given)
                    s_tapLooks = 2, s_tapDirection = s_direction;
                s_direction = 0;
            }
            else
            {
                // The keyboard has keys for the D-pad, too (radio, orders to the gang): those go to the game as they are. A controller may be seen here
                // a picture later than in the game's own pad.
                for (int pad = 0; pad < 4; ++pad)
                    s_onPad = s_onPad || (padNow(pad) & 1u << (s_direction - 1)) != 0;
                ++s_looks;
                for (const ComboButton &c : kCombos)
                    if (s_onPad && c.direction == s_direction && (fresh & 1u << (c.field / 2u)) != 0 && (walking || !c.onFootOnly))
                    {
                        s_combo.fetch_or(c.does, std::memory_order_release);
                        s_hidden |= 1u << (c.field / 2u);
                        s_used = true;
                        s_triangleTaken = s_triangleTaken || c.field == 0x1Eu;
                    }
                if (s_used)
                    s_hidden |= bit;
                else if (now - s_since >= wait || (!s_onPad && s_looks > 2))
                    s_given = true;
                else
                    hide |= bit;
            }
        }
        if (s_tapLooks > 0)
        {
            --s_tapLooks;
            wr<int16_t>(m, kPad + 14u + 2u * static_cast<uint32_t>(s_tapDirection), 255);
        }
        s_triangleTaken = s_triangleTaken && (first & 1u << 15) != 0;
        if (s_triangleTaken) // it opened the phone: not the door as well
            rawTriangle() = false;
        s_comboList.store(s_direction != 0 && s_onPad && !s_used && walking && now - s_since > 0.4 ? s_direction : 0, std::memory_order_relaxed);
    }
    s_hidden &= held;
    hide |= s_hidden;
    if (s_noGas)
        hide |= 1u << 16; // Cross, the gas: a car with its engine off does not drive, a motorcycle does
    static uint32_t s_logged = 0;
    if (padTest() && (held & ~0xFu) != s_logged) // tests only: what was pressed, and what of it the game gets
    {
        static constexpr const char *kNames[20] = {"", "", "", "", "L1", "L2", "R1", "R2", "Up", "Down", "Left", "Right", "Start", "Select", "Square", "Triangle", "Cross", "Circle", "L3", "R3"};
        s_logged = held & ~0xFu;
        std::string pressed, gets;
        for (uint32_t i = 4; i < 20u; ++i)
            if ((held >> i & 1u) != 0)
                pressed += std::string(" ") + kNames[i], gets += (hide >> i & 1u) != 0 ? "" : std::string(" ") + kNames[i];
        if (!pressed.empty())
            std::fprintf(stderr, "[mods] pad:%s%s, the game gets%s\n", (padNow(0) & kPs) != 0 ? " PS +" : "", pressed.c_str(), gets.empty() ? " nothing" : gets.c_str());
    }
    for (uint32_t i = 0; i < 20u && hide != 0; ++i)
        if ((hide >> i & 1u) != 0)
            wr<int16_t>(m, kPad + 2u * i, 0), wr<int16_t>(m, kPad + kPadSize + 2u * i, 0);
#else
    (void)m;
#endif
}
inline void apply(PS2Runtime &runtime)
{
#if defined(GTA_TOUR_SHOTS)
    detail::s_letGo = runtime.hasFunction(0x0030B470u) ? runtime.lookupFunction(0x0030B470u) : nullptr;
    if (detail::s_letGo == nullptr || !runtime.replaceFunction(0x0030B470u, &detail::letGoWrap))
        std::fprintf(stderr, "[mods] FAILED to hook the letting go of people (0x30B470)\n");
#else
    (void)runtime;
#endif
}
} // namespace gta_sa_mods

#include "gta_sa_mods2.inc"
#include "gta_sa_phone.inc"
