// gta_sa_tour.inc - unattended "world tour": one run shows many places, times of day and weathers.
//
// Included by gta_sa_pcinput.inc, which calls tick() once per game frame (CPad::UpdatePads 0x2479A0).
//   PS2X_GTA_TOUR=<file>    list of stops; unset = this file does nothing. The default list is padscripts\tour_stops.txt:
//                           <seconds> <x> <y> <z> <heading> <hour> <minute> <weather> [area=<n>] [name]   # comment
//                           z = the ground there (a few metres off is fine), heading 0 = north, 90 = west, area = interior.
//                           After the name, optional: | <script commands>, run when the stay begins. A command is its number
//                           in hex (4 digits) and its parameters: ped = the player, i<n> integer, f<x> float, w<ms> = wait, v2 / v3 = a variable.
//                           Example, the credits: 60 2416 -1651 12.5 270 12 0 1 Credits | 0434
//   PS2X_GTA_TOUR_QUIT=1    closes the game after the last stop.
//   PS2X_GTA_MISSIONS=<first>-<last>[:<seconds>]   instead of a tour: starts every mission of the game in turn (command 0417,
//                           numbers as in MAIN.SCM: 11 INTRO1 ... 150), watches it (22 s unless given), takes a picture,
//                           ends it by the player's death and goes on when the player is back. Finds code that no test
//                           reaches otherwise. Give it a pad script that presses Cross now and then: it skips cutscenes.
//   PS2X_GTA_MISSIONS_CAR=<model>   the player arrives in this vehicle (missions 36 and 132 cannot start without one).
// It starts once the player is on foot with controls (skip the opening cutscene with padscripts\tour_play.txt). Each stop
// prints "going to" before anything is loaded and "stop" after the stay, so an error in between belongs to that stop, and
// saves shot_tour_<nn>_<name>.png in the run folder.
//
// How: the game's own script engine does the work. The tour takes a free script slot, exactly as the game's
// StartNewScript does, and gives it a few script commands per stop: the ones missions use to move the player. So no game
// function is called from here, and a command that waits for the disc (load scene) waits as it does in a mission.
// The commands are kept in the script's own local variables, which nothing else uses: no game memory is taken.
//
// Guest addresses (SLUS_209.46 v3.00, gp 0x66B870), each read in the recompiled code:
//   Script lists: active gp+0x418 = 0x66BC88, free gp+0x41C = 0x66BC8C; slots 0x6AD370, 0x60 of 0xE0 bytes (0x1F8B30).
//   StartNewScript 0x1F9C60, CRunningScript::Init 0x1F8680: +0 next, +4 previous, +8 name[8], +0x14 instruction pointer,
//     +0x3C local variables, +0xC4 active, +0xC9 = -1, +0xCC wake time, +0xD3 = 1.
//   Process 0x1F9E30 -> 0x1FA780: when the game time (gp+0x924) has reached +0xCC, runs commands until one returns 1.
//   Command = u16 number, then per parameter a type byte (CollectParameters 0x1F7830): 1 s32, 3 local (u16), 4 s8, 5 s16,
//     6 float. Number / 100 picks the handler from the table at 0x5F9938 (0x1FA8D0):
//   0001 wait 0x1FAFB0            00A1 player position 0x1FD4C8 (adds the height of the feet, 0x1FF6A0)
//   00C0 clock 0x1FE178           0173 heading 0x317FB8            01B6 weather now 0x318E28 -> 0x2BDF60
//   01F0 wanted level limit 0x319890 02AB proofs 0x30DBA0          02CE ground below a point 0x30F068 (0 = none)
//   02EB camera jump 0x30FA88     0373 camera behind 0x312FF0      03CB load scene 0x314F98 -> LoadScene 0x2C42D0
//   04BB visible area 0x3A68A0    04D7 hold in place 0x3A7058      04E4 load collision 0x3A7368 -> 0x39FFD0
//   0860 area of a character 0x505868
//   Character handle = index << 8 | flags[index] in the ped pool (*0x66C098; 0x1FFC10).
//   Models still to load gp+0xD18 = 0x66C588 (+1 in RequestModel 0x2C1530, LoadAllRequestedModels 0x2C3E40 reads it).
//   Clock 0x66BF2C / 0x66BF30 (0x22CD60), weather 0x66C4A8 (0x2BDF60).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#if __has_include("raylib.h") && __has_include("rlgl.h") && __has_include("runtime/host_overlay.h")
#include "raylib.h"
#include "rlgl.h"
#include "runtime/host_overlay.h"
#define GTA_TOUR_SHOTS 1
#endif

namespace gta_sa_tour
{
namespace detail
{
    constexpr uint32_t kActiveScripts = 0x0066BC88u, kFreeScripts = 0x0066BC8Cu;
    constexpr uint32_t kSlots = 0x006AD370u, kSlotSize = 0xE0u, kSlotCount = 0x60u;
    constexpr uint32_t kName = 0x08u, kBaseIp = 0x10u, kIp = 0x14u, kLocals = 0x3Cu, kActive = 0xC4u, kMission = 0xC6u, kExternal = 0xC9u,
                       kWake = 0xCCu, kDeathCheck = 0xD3u;
    constexpr uint32_t kCode = kLocals + 4u * 4u, kCodeEnd = 0xBCu; // locals 4..31; 32 and 33 are the game's timers
    constexpr uint32_t kPlayerPed = 0x0070A160u, kPlayerState = 0x0070A268u, kPedPool = 0x0066C098u, kPedSize = 0x810u;
    constexpr uint32_t kControlsOff = 0x0070172Eu; // pad 0 +0x6E (u16)
    constexpr uint32_t kBars = 0x006FF0CDu;        // cutscene bars
    constexpr uint32_t kModelsToLoad = 0x0066C588u, kHour = 0x0066BF2Cu, kMinute = 0x0066BF30u, kWeather = 0x0066C4A8u;
    constexpr double kStepTimeout = 60.0, kSettleTimeout = 8.0, kGroundTimeout = 4.0;

    inline bool validPtr(uint32_t p) { return p >= 0x00100000u && p < 0x01FFFFF0u; }
    template <typename T>
    inline T rd(const uint8_t *m, uint32_t a)
    {
        T v;
        std::memcpy(&v, m + (a & 0x01FFFFFFu), sizeof(T));
        return v;
    }
    template <typename T>
    inline void wr(uint8_t *m, uint32_t a, T v) { std::memcpy(m + (a & 0x01FFFFFFu), &v, sizeof(T)); }

    struct Stop
    {
        float seconds = 0, x = 0, y = 0, z = 0, heading = 0;
        int hour = 0, minute = 0, weather = 0, area = 0;
        std::string name;
        std::string commands; // see the top; empty = none
    };

    // One piece of script code. finish() ends it with a wait of 24 days, so the game never runs past it.
    struct Code
    {
        uint8_t bytes[kCodeEnd - kCode] = {};
        uint32_t size = 0;
        bool fits = true;

        Code &raw(const void *p, uint32_t n)
        {
            if (size + n > sizeof(bytes))
                fits = false;
            else
                std::memcpy(bytes + size, p, n), size += n;
            return *this;
        }
        Code &type(uint8_t t) { return raw(&t, 1); }
        Code &op(uint16_t v) { return raw(&v, 2); }
        Code &i8(int v) { const int8_t b = static_cast<int8_t>(v); return type(4).raw(&b, 1); }
        Code &i32(uint32_t v) { return type(1).raw(&v, 4); }
        Code &shortest(long v) // room is scarce, see kCodeEnd
        {
            const int16_t s = static_cast<int16_t>(v);
            return v >= -128 && v <= 127 ? i8(static_cast<int>(v)) : v == s ? type(5).raw(&s, 2) : i32(static_cast<uint32_t>(v));
        }
        Code &f(float v) { return type(6).raw(&v, 4); }
        Code &local(uint16_t v) { return type(3).raw(&v, 2); }
        Code &wait(uint32_t ms) { return op(0x0001).i32(ms); }
        Code &finish() { return wait(0x7FFFFFFFu); }
    };

    enum class Step { Off, WaitForPlayer, Prepare, Load, Ground, Place, Settle, Stay, Shot };

    struct Tour
    {
        std::string path;
        bool quit = false;
        std::vector<Stop> stops;
        size_t at = 0;
        Step step = Step::Off;
        uint32_t script = 0, codeSize = 0;
        int area = 0;
        double notReady = 0, stepStart = 0, stopStart = 0, stayStart = 0, lastFrame = 0, worst = 0;
        bool sawBars = false, cutscene = false;
        int quietFrames = 0, frames = 0, groundAsked = 0;
        float groundZ = 0, lastBelow = 0;
        std::string note, seenFrom;
    };
    inline Tour &tour()
    {
        static Tour t = [] {
            Tour x;
            if (const char *e = std::getenv("PS2X_GTA_TOUR"); e && *e)
            {
                x.path = e;
                x.step = Step::WaitForPlayer;
            }
            const char *q = std::getenv("PS2X_GTA_TOUR_QUIT");
            x.quit = q && q[0] == '1';
            return x;
        }();
        return t;
    }

    inline double seconds()
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    inline std::string wallClock() // matches the times of the PS2X_SCREENSHOT_EVERY files
    {
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char s[16];
        std::strftime(s, sizeof(s), "%H:%M:%S", &tm);
        return s;
    }

    inline void loadStops(Tour &t)
    {
        std::FILE *f = std::fopen(t.path.c_str(), "r");
        if (!f)
        {
            std::fprintf(stderr, "[tour] cannot open %s\n", t.path.c_str());
            return;
        }
        char line[512];
        for (int number = 1; std::fgets(line, sizeof(line), f); ++number)
        {
            line[std::strcspn(line, "#\r\n")] = '\0';
            if (line[std::strspn(line, " \t")] == '\0')
                continue;
            Stop s;
            int used = 0, usedArea = 0;
            const int got = std::sscanf(line, "%f %f %f %f %f %d %d %d%n", &s.seconds, &s.x, &s.y, &s.z, &s.heading, &s.hour,
                                        &s.minute, &s.weather, &used);
            if (got != 8 || !(s.seconds > 0.0f) || !(std::fabs(s.x) < 3000.0f) || !(std::fabs(s.y) < 3000.0f) ||
                !(std::fabs(s.z) < 2000.0f) || !std::isfinite(s.heading) || s.hour < 0 || s.hour > 23 || s.minute < 0 ||
                s.minute > 59 || s.weather < 0 || s.weather > 22)
            {
                std::fprintf(stderr, "[tour] line %d skipped: want seconds x y z heading hour minute weather [area=n] [name]\n",
                             number);
                continue;
            }
            if (char *bar = std::strchr(line, '|'))
            {
                s.commands = bar + 1;
                *bar = '\0';
            }
            const char *rest = line + used;
            if (std::sscanf(rest, " area=%d%n", &s.area, &usedArea) == 1)
                rest += usedArea;
            s.name = rest + std::strspn(rest, " \t");
            while (!s.name.empty() && (s.name.back() == ' ' || s.name.back() == '\t'))
                s.name.pop_back();
            t.stops.push_back(s);
        }
        std::fclose(f);
        std::fprintf(stderr, "[tour] %zu stops from %s\n", t.stops.size(), t.path.c_str());
    }

    // ---- the tour's script slot ----
    inline bool isSlot(uint32_t s)
    {
        return s >= kSlots && s < kSlots + kSlotCount * kSlotSize && (s - kSlots) % kSlotSize == 0;
    }
    inline bool scriptAlive(const uint8_t *m, uint32_t script)
    {
        uint32_t s = rd<uint32_t>(m, kActiveScripts);
        for (uint32_t n = 0; n < kSlotCount && isSlot(s); ++n, s = rd<uint32_t>(m, s))
            if (s == script)
                return std::memcmp(m + s + kName, "tour", 5) == 0;
        return false;
    }
    // The same writes as StartNewScript 0x1F9C60 (with Init 0x1F8680). Safe here: scripts run later in the frame.
    inline uint32_t startScript(uint8_t *m)
    {
        const uint32_t s = rd<uint32_t>(m, kFreeScripts), active = rd<uint32_t>(m, kActiveScripts);
        if (!isSlot(s) || !isSlot(active))
            return 0;
        const uint32_t nextFree = rd<uint32_t>(m, s);
        wr<uint32_t>(m, kFreeScripts, nextFree);
        if (nextFree != 0)
            wr<uint32_t>(m, nextFree + 4u, 0u);
        std::memset(m + s, 0, kSlotSize);
        std::memcpy(m + s + kName, "tour", 5);
        m[s + kExternal] = 0xFFu;
        m[s + kDeathCheck] = 1u;
        wr<uint32_t>(m, s + kIp, s + kCode);
        wr<uint32_t>(m, s + kWake, 0xFFFFFFFFu); // asleep until run() gives it something to do
        wr<uint32_t>(m, s, active);
        wr<uint32_t>(m, active + 4u, s);
        wr<uint32_t>(m, kActiveScripts, s);
        m[s + kActive] = 1u;
        return s;
    }
    inline void run(uint8_t *m, Tour &t, Code code)
    {
        code.finish();
        if (!code.fits)
        {
            std::fprintf(stderr, "[tour] internal error: script code too long\n");
            t.step = Step::Off;
            return;
        }
        std::memcpy(m + t.script + kCode, code.bytes, code.size);
        t.codeSize = code.size;
        wr<uint32_t>(m, t.script + kBaseIp, t.script + kCode);
        wr<uint32_t>(m, t.script + kIp, t.script + kCode);
        wr<uint32_t>(m, t.script + kWake, 0u);
    }
    inline bool finished(const uint8_t *m, const Tour &t)
    {
        return rd<uint32_t>(m, t.script + kIp) == t.script + kCode + t.codeSize;
    }
    inline uint32_t playerHandle(const uint8_t *m)
    {
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed), pool = rd<uint32_t>(m, kPedPool);
        if (!validPtr(ped) || !validPtr(pool))
            return 0;
        const uint32_t objects = rd<uint32_t>(m, pool), flags = rd<uint32_t>(m, pool + 4u), size = rd<uint32_t>(m, pool + 8u);
        if (ped < objects || (ped - objects) % kPedSize != 0 || (ped - objects) / kPedSize >= size || !validPtr(flags))
            return 0;
        const uint32_t index = (ped - objects) / kPedSize;
        return index << 8 | m[(flags + index) & 0x01FFFFFFu];
    }

    // ---- one screenshot per stop, taken on the window thread by the overlay callback ----
    inline std::atomic<int> s_shot{0}; // 0 nothing, 1 wanted, 2 done
    inline char s_shotName[96] = {};
#if defined(GTA_TOUR_SHOTS)
    inline std::atomic<ps2x::overlay::Fn> s_nextOverlay{nullptr}; // the weapon wheel's drawing
    inline void overlay(PS2Runtime &rt, float x, float y, float w, float h)
    {
        if (const ps2x::overlay::Fn next = s_nextOverlay.load(std::memory_order_acquire))
            next(rt, x, y, w, h);
        if (s_shot.load(std::memory_order_acquire) == 1)
        {
            rlDrawRenderBatchActive(); // the picture is still queued at this point
            TakeScreenshot(s_shotName);
            s_shot.store(2, std::memory_order_release);
        }
    }
#endif
    inline void startShots()
    {
#if defined(GTA_TOUR_SHOTS)
        const ps2x::overlay::Fn now = ps2x::overlay::callback();
        if (now == &overlay)
            return;
        s_nextOverlay.store(now, std::memory_order_release);
        ps2x::overlay::setCallback(&overlay);
#endif
    }
    inline void requestShot(const Tour &t)
    {
        std::string slug;
        for (const char c : t.stops[t.at].name)
        {
            const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
            if (letter)
                slug += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            else if (!slug.empty() && slug.back() != '_')
                slug += '_';
        }
        std::snprintf(s_shotName, sizeof(s_shotName), "shot_tour_%02zu_%.60s.png", t.at + 1, slug.c_str());
#if defined(GTA_TOUR_SHOTS)
        s_shot.store(1, std::memory_order_release);
#else
        s_shot.store(2, std::memory_order_release);
#endif
    }

    // ---- the stops ----
    inline void enter(Tour &t, Step step)
    {
        t.step = step;
        t.stepStart = seconds();
    }
    inline void nextStop(PS2Runtime *rt, Tour &t)
    {
        ++t.at;
        if (t.at < t.stops.size())
        {
            enter(t, Step::Prepare);
            return;
        }
        std::fprintf(stderr, "[tour] done\n");
        t.step = Step::Off;
        if (t.quit)
            rt->requestStop();
    }

    // The ground below the listed point, from the answers of Step::Ground; 0 = none yet, or far below (another floor).
    inline float groundBelow(const uint8_t *m, const Tour &t)
    {
        const float below = rd<float>(m, t.script + kLocals);
        return below > t.stops[t.at].z - 8.0f ? below : 0.0f;
    }
    // Its collision can arrive a little after the load: asked again until two answers agree. (batinium/gta-sa-ps2-recompiled
    // does the same after its teleports, 4 s at most: docs/TRAINER.md, "safe teleport".)
    inline bool groundKnown(const uint8_t *m, Tour &t, double now)
    {
        if (t.groundAsked == 1)
            t.stepStart = now; // the time limit does not include the load
        const float below = groundBelow(m, t);
        const bool agree = t.groundAsked > 1 && below != 0.0f && std::fabs(below - t.lastBelow) < 0.2f;
        t.lastBelow = below;
        return agree || now - t.stepStart > kGroundTimeout;
    }

    inline void runStep(uint8_t *m, Tour &t)
    {
        const Stop &s = t.stops[t.at];
        const uint32_t ped = playerHandle(m);
        Code c;
        switch (t.step)
        {
        case Step::Prepare:
            c.op(0x01F0).i8(0); // no police: San Fierro, Las Venturas and Area 69 are forbidden this early in the game
            c.op(0x02AB).i32(ped).i8(1).i8(1).i8(1).i8(1).i8(1);
            c.op(0x04D7).i32(ped).i8(1); // held in place until there is ground below
            c.op(0x00C0).i8(s.hour).i8(s.minute);
            c.op(0x01B6).i8(s.weather);
            if (s.area != t.area)
            {
                c.op(0x04BB).i8(s.area);
                c.op(0x0860).i32(ped).i8(s.area);
                t.area = s.area;
            }
            break;
        case Step::Load:
            c.op(0x04E4).f(s.x).f(s.y);
            c.op(0x03CB).f(s.x).f(s.y).f(s.z);
            c.op(0x00A1).i32(ped).f(s.x).f(s.y).f(s.z);
            c.wait(300); // the map pieces around the player come in now
            break;
        case Step::Ground:
            if (t.groundAsked++ != 0)
                c.wait(130);
            c.op(0x04E4).f(s.x).f(s.y);
            if (t.groundAsked == 1)
                c.op(0x03CB).f(s.x).f(s.y).f(s.z); // again, for the models and collision of those pieces
            // From just above; lower inside, where the next floor can be three metres up.
            c.op(0x02CE).f(s.x).f(s.y).f(s.z + (s.area != 0 ? 1.5f : 2.0f)).local(0);
            c.op(0x02CE).f(s.x).f(s.y).f(1000.0f).local(1);
            break;
        default: // Step::Place
        {
            // Below the listed point; else (listed too low) the highest surface there, as the game's own search does.
            const float below = groundBelow(m, t), top = rd<float>(m, t.script + kLocals + 4u);
            const bool useBelow = below != 0.0f;
            const bool useTop = !useBelow && s.area == 0 && top != 0.0f;
            t.groundZ = useBelow ? below : useTop ? top : s.z;
            if (useTop)
                t.note += " ground-from-above";
            else if (!useBelow)
                t.note += " NO-GROUND(held in place)";
            c.op(0x00A1).i32(ped).f(s.x).f(s.y).f(t.groundZ);
            c.op(0x0173).i32(ped).f(s.heading);
            if (useBelow || useTop)
                c.op(0x04D7).i32(ped).i8(0);
            c.op(0x0373);
            c.op(0x02EB);
            break;
        }
        }
        run(m, t, c);
    }

    // The commands behind the '|' of a stop. False: one of them cannot be read.
    inline bool readCommands(const std::string &text, uint32_t ped, Code &c)
    {
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
        for (char *next = buffer; *(next += std::strspn(next, " \t")) != '\0';)
        {
            const size_t length = std::strcspn(next, " \t");
            const std::string word(next, length);
            next += length;
            char *end = nullptr;
            if (word == "ped")
                c.i32(ped);
            else if (word[0] == 'i')
                c.shortest(std::strtol(word.c_str() + 1, &end, 10));
            else if (word[0] == 'f')
                c.f(std::strtof(word.c_str() + 1, &end));
            else if (word == "v2" || word == "v3") // the script's locals 2 and 3: what one command returns, the next one takes
                c.local(static_cast<uint16_t>(word[1] - '0'));
            else if (word[0] == 'w')
                c.wait(static_cast<uint32_t>(std::strtoul(word.c_str() + 1, &end, 10)));
            else if (word.size() == 4u)
                c.op(static_cast<uint16_t>(std::strtoul(word.c_str(), &end, 16)));
            else
                return false;
            if (end != nullptr && *end != '\0')
                return false;
        }
        return c.fits;
    }

    inline void report(const uint8_t *m, Tour &t, double now)
    {
        const Stop &s = t.stops[t.at];
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed);
        const uint32_t matrix = validPtr(ped) ? rd<uint32_t>(m, ped + 0x14u) : 0u;
        const uint32_t pos = validPtr(matrix) ? matrix + 0x30u : ped + 4u;
        float x = 0, y = 0, z = 0;
        if (validPtr(ped))
            x = rd<float>(m, pos), y = rd<float>(m, pos + 4u), z = rd<float>(m, pos + 8u);
        if (!(std::fabs(x - s.x) + std::fabs(y - s.y) + std::fabs(z - t.groundZ) < 10.0f))
            t.note += " MOVED";
        if (t.cutscene)
            t.note += " cutscene";
        if (s_shot.load(std::memory_order_acquire) != 2)
            t.note += " no-screenshot";
        const double stay = now - t.stayStart;
        std::fprintf(stderr,
                     "[tour] stop %zu/%zu '%s' %.1f %.1f %.1f heading %.0f %02d:%02d weather %d area %d fps=%.1f worst=%.0fms "
                     "load=%.1fs seen %s-%s%s\n",
                     t.at + 1, t.stops.size(), s.name.c_str(), x, y, z, s.heading, rd<uint8_t>(m, kHour), rd<uint8_t>(m, kMinute),
                     rd<int16_t>(m, kWeather), s.area, stay > 0 ? t.frames / stay : 0.0, t.worst * 1000.0,
                     t.stayStart - t.stopStart, t.seenFrom.c_str(), wallClock().c_str(), t.note.c_str());
    }
    // ---- every mission in turn ----
    struct Missions
    {
        enum class Step { Off, Wait, Watch, Shot, End } step = Step::Off;
        int at = 0, last = -1, frames = 0, deaths = 0;
        double seconds = 22.0, ready = 0, since = 0, lastFrame = 0, worst = 0;
        bool sawBars = false, cutscene = false, introChecked = false;
        std::vector<std::string> before; // names of the scripts that run already
        std::string names;               // those the mission started
    };
    inline Missions &missions()
    {
        static Missions m = [] {
            Missions x;
            const char *e = std::getenv("PS2X_GTA_MISSIONS");
            double seconds = 0.0;
            const int got = e != nullptr ? std::sscanf(e, "%d-%d:%lf", &x.at, &x.last, &seconds) : 0;
            if (got >= 2 && x.at >= 0 && x.last >= x.at)
                x.step = Missions::Step::Wait;
            if (got == 3 && seconds > 0.0)
                x.seconds = seconds;
            return x;
        }();
        return m;
    }
    inline std::vector<std::string> scriptNames(const uint8_t *m)
    {
        std::vector<std::string> names;
        uint32_t s = rd<uint32_t>(m, kActiveScripts);
        for (uint32_t n = 0; n < kSlotCount && isSlot(s); ++n, s = rd<uint32_t>(m, s))
        {
            char name[9] = {};
            std::memcpy(name, m + s + kName, 8);
            names.emplace_back(name);
        }
        return names;
    }
    // True while a mission's script runs. The next one is loaded to the same place, so starting it then makes the old script
    // run on in the new one's code (seen with 113, the shooting range).
    inline bool missionRuns(const uint8_t *m)
    {
        uint32_t s = rd<uint32_t>(m, kActiveScripts);
        for (uint32_t n = 0; n < kSlotCount && isSlot(s); ++n, s = rd<uint32_t>(m, s))
            if (rd<uint8_t>(m, s + kMission) != 0)
                return true;
        return false;
    }
    inline void missionsTick(uint8_t *m, PS2Runtime *rt, bool onFoot)
    {
        using Step = Missions::Step;
        Missions &x = missions();
        Tour &t = tour(); // its script slot
        const double now = seconds();
        const bool bars = rd<uint8_t>(m, kBars) != 0;
        const bool playing = onFoot && !bars && rd<uint16_t>(m, kControlsOff) == 0 && rd<uint8_t>(m, kPlayerState) == 0 &&
                             playerHandle(m) != 0;
        if (x.step == Step::Wait)
        {
            x.sawBars = x.sawBars || bars;
            if (x.since == 0)
                x.since = now;
            if (!playing || x.ready == 0 || (x.introChecked && missionRuns(m)))
                x.ready = now;
            if (now - x.ready < (x.sawBars ? 3.0 : 15.0))
            {
                if (now - x.since > 75.0)
                {
                    std::fprintf(stderr, "[missions] %s before mission %d: stopped\n",
                                 missionRuns(m) ? "the last mission did not end" : "the player did not come back", x.at);
                    x.step = Step::Off;
                    rt->requestStop();
                }
                return;
            }
            if (!x.introChecked)
            {
                // A new game begins inside a mission ("intro", the way to Grove Street). Another one loaded over it would
                // leave it running in the new one's code, so end it first, as if it were the mission before the first.
                x.introChecked = true;
                const std::vector<std::string> running = scriptNames(m);
                if (std::find(running.begin(), running.end(), "intro") != running.end())
                {
                    std::fprintf(stderr, "[missions] ending the opening mission first\n");
                    --x.at;
                    x.step = Step::End;
                    x.since = now;
                    x.lastFrame = 0;
                    return;
                }
            }
            if (t.script == 0 || !scriptAlive(m, t.script))
                t.script = startScript(m);
            if (t.script == 0)
            {
                std::fprintf(stderr, "[missions] no free script slot: stopped\n");
                x.step = Step::Off;
                rt->requestStop();
                return;
            }
            startShots();
            x.before = scriptNames(m);
            x.names.clear();
            x.sawBars = true;
            x.cutscene = false;
            x.frames = x.deaths = 0;
            x.worst = 0;
            x.since = x.lastFrame = now;
            std::fprintf(stderr, "[missions] start %d at %s\n", x.at, wallClock().c_str());
            Code c;
            c.op(0x01F0).i8(6);
            c.op(0x0223).i32(playerHandle(m)).i32(100);
            static const char *const model = std::getenv("PS2X_GTA_MISSIONS_CAR");
            if (model != nullptr && std::atoi(model) > 0)
            {
                // Some missions take the vehicle the player arrives in (36 a race, 132 the bike courier). On foot they get the
                // number of "no car", and the game itself then calls address 0.
                const long id = std::atol(model);
                c.op(0x00A0).i32(playerHandle(m)).local(5).local(6).local(7);
                c.op(0x0247).shortest(id).op(0x038B);
                c.op(0x00A5).shortest(id).local(5).local(6).local(7).local(2);
                c.op(0x036A).i32(playerHandle(m)).local(2);
            }
            c.op(0x0417).i32(static_cast<uint32_t>(x.at));
            run(m, t, c);
            x.step = Step::Watch;
            return;
        }
        if (x.step == Step::Watch)
        {
            ++x.frames;
            x.worst = std::fmax(x.worst, now - x.lastFrame);
            x.lastFrame = now;
            x.cutscene = x.cutscene || bars;
            for (const std::string &name : scriptNames(m))
                if (name != "tour" && std::find(x.before.begin(), x.before.end(), name) == x.before.end() &&
                    (x.names + ' ').find(' ' + name + ' ') == std::string::npos)
                    x.names += ' ' + name;
            if (now - x.since < x.seconds)
                return;
            std::snprintf(s_shotName, sizeof(s_shotName), "shot_mission_%03d.png", x.at);
#if defined(GTA_TOUR_SHOTS)
            s_shot.store(1, std::memory_order_release);
#else
            s_shot.store(2, std::memory_order_release);
#endif
            std::fprintf(stderr, "[missions] seen %d%s: fps=%.1f worst=%.0fms%s%s\n", x.at, x.names.empty() ? " (no script of its own)" : x.names.c_str(),
                         x.frames / (now - x.since), x.worst * 1000.0, x.cutscene ? " cutscene" : "", playing ? " playing" : "");
            x.step = Step::Shot;
            x.since = now;
            return;
        }
        if (x.step == Step::Shot)
        {
            if (s_shot.load(std::memory_order_acquire) != 2 && now - x.since < 3.0)
                return;
            x.step = Step::End;
            x.since = now;
            x.lastFrame = 0;
        }
        if (x.step == Step::End)
        {
            // Dead: the game ends the mission and puts the player in front of a hospital. During a cutscene it takes a while.
            const bool dead = rd<uint8_t>(m, kPlayerState) != 0;
            if (!dead && now - x.lastFrame > 2.0 && playerHandle(m) != 0)
            {
                x.lastFrame = now;
                ++x.deaths;
                if (t.script == 0 || !scriptAlive(m, t.script))
                    t.script = startScript(m);
                if (t.script != 0)
                {
                    const uint32_t ped = playerHandle(m);
                    Code c;
                    c.op(0x02AB).i32(ped).i8(0).i8(0).i8(0).i8(0).i8(0);
                    c.op(0x0223).i32(ped).i32(0);
                    run(m, t, c);
                }
            }
            if (!dead && now - x.since < 60.0)
                return;
            if (!dead)
                std::fprintf(stderr, "[missions] mission %d could not be ended\n", x.at);
            x.since = x.ready = 0;
            if (++x.at > x.last || !dead)
            {
                std::fprintf(stderr, "[missions] %s\n", dead ? "done" : "stopped");
                x.step = Step::Off;
                rt->requestStop();
                return;
            }
            x.step = Step::Wait;
        }
    }
} // namespace detail

// Once per game frame, before the game's scripts run.
inline void tick(uint8_t *m, PS2Runtime *rt, bool onFoot)
{
    using namespace detail;
    if (missions().step != Missions::Step::Off)
    {
        missionsTick(m, rt, onFoot);
        return;
    }
    Tour &t = tour();
    if (t.step == Step::Off)
        return;
    const double now = seconds();
    const bool bars = rd<uint8_t>(m, kBars) != 0;

    if (t.step == Step::WaitForPlayer)
    {
        t.sawBars = t.sawBars || bars;
        const bool ready = onFoot && !bars && rd<uint16_t>(m, kControlsOff) == 0 && rd<uint8_t>(m, kPlayerState) == 0 &&
                           playerHandle(m) != 0;
        if (!ready || t.notReady == 0)
            t.notReady = now;
        // The opening cutscene begins a little after the player exists: without having seen it, wait longer.
        if (now - t.notReady < (t.sawBars ? 3.0 : 15.0))
            return;
        loadStops(t);
        if (t.stops.empty())
        {
            t.step = Step::Off;
            return;
        }
        startShots();
        enter(t, Step::Prepare);
    }

    if (t.script == 0 || !scriptAlive(m, t.script)) // first time, or the game threw all scripts away (new game, load)
    {
        t.script = startScript(m);
        if (t.script == 0 || playerHandle(m) == 0)
        {
            std::fprintf(stderr, "[tour] no free script slot or no player: stopped\n");
            t.step = Step::Off;
            return;
        }
        t.codeSize = 0;
        t.area = 0;
        enter(t, Step::Prepare);
    }

    switch (t.step)
    {
    case Step::Prepare:
    case Step::Load:
    case Step::Ground:
    case Step::Place:
        if (t.codeSize == 0) // not given to the script yet
        {
            if (t.step == Step::Prepare)
            {
                t.stopStart = now;
                t.groundAsked = 0;
                t.note.clear();
                t.cutscene = false;
                std::fprintf(stderr, "[tour] going to %zu/%zu '%s' at %s\n", t.at + 1, t.stops.size(),
                             t.stops[t.at].name.c_str(), wallClock().c_str());
            }
            if (playerHandle(m) != 0)
                runStep(m, t);
        }
        else if (finished(m, t))
        {
            t.codeSize = 0;
            t.quietFrames = 0;
            if (t.step == Step::Ground && !groundKnown(m, t, now))
                break; // ask again
            enter(t, t.step == Step::Prepare ? Step::Load
                     : t.step == Step::Load  ? Step::Ground
                     : t.step == Step::Ground ? Step::Place
                                              : Step::Settle);
            break;
        }
        if (now - t.stepStart > kStepTimeout)
        {
            std::fprintf(stderr, "[tour] stop %zu '%s' given up: its script did not finish step %d (pc +%d of %u)\n", t.at + 1,
                         t.stops[t.at].name.c_str(), static_cast<int>(t.step),
                         static_cast<int>(rd<uint32_t>(m, t.script + kIp) - t.script - kCode), t.codeSize);
            t.codeSize = 0;
            nextStop(rt, t);
        }
        break;

    case Step::Settle:
        // Streaming never stops entirely; a handful of models for ten frames counts as settled.
        t.quietFrames = rd<int32_t>(m, kModelsToLoad) <= 2 ? t.quietFrames + 1 : 0;
        if (t.quietFrames < 10 && now - t.stepStart < kSettleTimeout)
            break;
        if (t.quietFrames < 10)
            t.note += " still-loading";
        t.stayStart = t.lastFrame = now;
        t.worst = 0;
        t.frames = 0;
        t.seenFrom = wallClock();
        s_shot.store(0, std::memory_order_release);
        if (const std::string &commands = t.stops[t.at].commands; !commands.empty())
        {
            Code c;
            if (readCommands(commands, playerHandle(m), c))
            {
                std::fprintf(stderr, "[tour] script commands:%s\n", commands.c_str());
                run(m, t, c);
                t.codeSize = 0; // the next step gives the script new code in any case
            }
            else
                std::fprintf(stderr, "[tour] cannot read the script commands:%s\n", commands.c_str());
        }
        enter(t, Step::Stay);
        break;

    case Step::Stay:
        ++t.frames;
        t.worst = std::fmax(t.worst, now - t.lastFrame);
        t.lastFrame = now;
        t.cutscene = t.cutscene || bars;
        if (now - t.stayStart < t.stops[t.at].seconds)
            break;
        t.lastFrame = now; // the speed is measured up to here, without the screenshot
        requestShot(t);
        enter(t, Step::Shot);
        break;

    case Step::Shot:
        if (s_shot.load(std::memory_order_acquire) != 2 && now - t.stepStart < 3.0)
            break;
        report(m, t, t.lastFrame);
        nextStop(rt, t);
        break;

    default:
        break;
    }
}
} // namespace gta_sa_tour
