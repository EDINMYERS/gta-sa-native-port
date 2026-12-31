// Included by gta_sa_framerate.inc. PS2X_GTA_DIAG_TRAFFIC=1, for tests: what the cars of others do within 60 m of CJ. Only reads; changes nothing.
//
//   [traffic] car    twice a game second, each vehicle but the player's: speed along its own forward axis (m/s), the driver's temporary
//                    action and how long it still lasts, driver, time since it last touched something
//   [traffic] turned a temporary action "reverse" (3, 13 and 14 = with steering) has ended: length, way along its own axis
//   [traffic] rolled it went backwards, whatever the reason: length, way, top speed, the temporary actions seen
//   [traffic] crash  two vehicles touch that had not touched each other for a second
//   [traffic] horn   a horn of others is silent again: how long it was heard
//   [traffic] count  twice a game second: cars as the game counts them (random: the number its generator compares with 30; police, mission,
//                    parked), all in the pool, those within 60 m; since the last such line: tries for a random car (two calls a frame, and the
//                    filling after a black screen), random cars made and gone; the density a script asks for (01EB)
//   [traffic] sum    every ten game seconds: vehicle seconds watched, and how many of each so far
//
// Read in our ELF (v3.00): vehicle +0x3B4 the clock of the 1 s (20 s and more for drivers that stop for cars) until a stuck car reverses,
// +0x3C1 way of driving, +0x3C2 mission, +0x3C3 temporary action (table 0x64C9A0), +0x3C4 its end in ms, +0x3D8 speed it wants, +0x468 driver,
// +0x3C when it last touched something (set by 0x24FD00), +0x4AC who made it (1 = the generator), +0x51C frames the horn still sounds.
// The generator 0x1C0510 calls 0x1C0690 for each try, twice a frame below 30 random cars; the counters are kept by 0x1E25F0.

namespace gta_sa_diag_traffic
{
namespace detail
{
    using namespace gta_sa_framerate::detail;

    constexpr uint32_t kPool = 0x0066C09Cu, kSize = 0xA80u, kCount = 256u, kPlayer = 0x0070A160u;
    constexpr uint32_t kTouch = 0x0024FD00u, kTry = 0x001C0690u, kFillingReturns = 0x001C0608u;
    constexpr uint32_t kCars = 0x0066BBD8u, kDensity = 0x006658B4u; // gp + 0x368 (random, police, mission, parked, ...), gp - 0x5FBC
    constexpr float kNear = 60.0f;

    inline bool wanted()
    {
        static const bool s_wanted = []() { const char *e = std::getenv("PS2X_GTA_DIAG_TRAFFIC"); return e != nullptr && *e != '\0' && *e != '0'; }();
        return s_wanted;
    }

    struct Car
    {
        uint32_t name = 0u; // 0x10000 | slot << 8 | how often the slot was used; 0 = nothing there
        bool random = false, rolls = false;
        int action = 0;
        uint32_t nextLine = 0u, turnedAt = 0u, rolledAt = 0u, hornAt = 0u;
        uint32_t actions = 0u; // bits, while it rolls
        float turned = 0.0f, rolled = 0.0f, top = 0.0f;
    };
    inline std::array<Car, kCount> s_cars{};
    inline std::unordered_map<uint64_t, uint32_t> s_pairs; // two slots: when they last touched
    inline bool s_known = false; // the pool has been looked through once
    inline uint32_t s_now = 0u, s_nextCount = 0u, s_nextSum = 0u;
    inline uint32_t s_tries = 0u, s_fillings = 0u, s_made = 0u, s_gone = 0u; // since the last count
    inline uint32_t s_turns = 0u, s_rolls = 0u, s_crashes = 0u, s_horns = 0u; // since the start
    inline double s_watched = 0.0, s_turnTime = 0.0, s_turnWay = 0.0, s_rollWay = 0.0, s_hornTime = 0.0;

    struct Pose { Vec at, forward; };
    inline Pose poseOf(const uint8_t *m, uint32_t entity)
    {
        const uint32_t matrix = rd<uint32_t>(m, entity + 0x14u);
        if (inRam(matrix))
            return {rd<Vec>(m, matrix + 0x30u), rd<Vec>(m, matrix + 0x10u)};
        const float heading = rd<float>(m, entity + 0x10u);
        return {rd<Vec>(m, entity + 4u), Vec{-std::sin(heading), std::cos(heading), 0.0f}};
    }
    inline double ahead(const uint8_t *m, uint32_t vehicle, const Vec &forward) // m/s
    {
        const Vec v = rd<Vec>(m, vehicle + kMove);
        return static_cast<double>(v.x * forward.x + v.y * forward.y + v.z * forward.z) * 50.0;
    }
    inline bool hasDriver(const uint8_t *m, uint32_t vehicle) { return inRam(rd<uint32_t>(m, vehicle + 0x468u)); }
    inline int signedByte(const uint8_t *m, uint32_t address) { return static_cast<int8_t>(m[address]); }
    inline float away(const Vec &a, const Vec &b) { return std::hypot(a.x - b.x, a.y - b.y); }
    inline bool reverses(int action) { return action == 3 || action == 13 || action == 14; }
    inline int slotOf(const uint8_t *m, uint32_t entity)
    {
        const uint32_t pool = rd<uint32_t>(m, kPool), first = inRam(pool) ? rd<uint32_t>(m, pool) : 0u;
        const uint32_t slot = first != 0u && entity >= first ? (entity - first) / kSize : kCount;
        return slot < kCount && first + slot * kSize == entity ? static_cast<int>(slot) : -1;
    }

    // 0x24FD00(this, other): one of two that touch each other.
    inline GuestFn s_touch = nullptr;
    inline void touchWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t a = getRegU32(ctx, 4), b = getRegU32(ctx, 5), cj = rd<uint32_t>(rdram, kPlayer);
        const int one = inRam(a) ? slotOf(rdram, a) : -1, two = inRam(b) ? slotOf(rdram, b) : -1;
        if (one >= 0 && two >= 0 && one != two && inRam(cj))
        {
            const uint32_t now = rd<uint32_t>(rdram, kMs);
            const auto [found, first] = s_pairs.try_emplace(static_cast<uint64_t>(std::min(one, two)) << 32 | static_cast<uint32_t>(std::max(one, two)), now);
            const bool fresh = first || now - found->second > 1000u;
            found->second = now;
            const Pose pa = poseOf(rdram, a), pb = poseOf(rdram, b);
            if (fresh && away(pa.at, poseOf(rdram, cj).at) < kNear)
            {
                const Vec va = rd<Vec>(rdram, a + kMove), vb = rd<Vec>(rdram, b + kMove);
                const double between = static_cast<double>(std::hypot(va.x - vb.x, va.y - vb.y, va.z - vb.z)) * 50.0;
                const bool da = hasDriver(rdram, a), db = hasDriver(rdram, b);
                s_crashes += da && db ? 1u : 0u;
                std::fprintf(stderr, "[traffic] crash t=%.2f slots %d,%d models %d,%d drivers %d,%d actions %d,%d speeds %.2f,%.2f between them %.2f at %.1f,%.1f\n",
                             now / 1000.0, one, two, rd<int16_t>(rdram, a + 0x22u), rd<int16_t>(rdram, b + 0x22u), da, db, signedByte(rdram, a + 0x3C3u),
                             signedByte(rdram, b + 0x3C3u), ahead(rdram, a, pa.forward), ahead(rdram, b, pb.forward), between, static_cast<double>(pa.at.x),
                             static_cast<double>(pa.at.y));
            }
        }
        s_touch(rdram, ctx, rt);
    }

    inline GuestFn s_try = nullptr;
    inline void tryWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        ++(getRegU32(ctx, 31) == kFillingReturns ? s_fillings : s_tries);
        s_try(rdram, ctx, rt);
    }

    inline void watch(const uint8_t *m, uint32_t vehicle, uint32_t slot, Car &car, const Pose &pose, uint32_t now, double seconds)
    {
        const bool driver = hasDriver(m, vehicle);
        const int model = rd<int16_t>(m, vehicle + 0x22u), action = signedByte(m, vehicle + 0x3C3u);
        const double speed = ahead(m, vehicle, pose.forward), t = now / 1000.0;
        if (reverses(car.action) && action != car.action)
        {
            const double time = (now - car.turnedAt) / 1000.0;
            ++s_turns;
            s_turnTime += time;
            s_turnWay += static_cast<double>(car.turned);
            std::fprintf(stderr, "[traffic] turned t=%.2f slot %u model %d action %d for %.2f s, way %.2f m\n", t, slot, model, car.action, time, static_cast<double>(car.turned));
        }
        if (reverses(action) && action != car.action)
        {
            car.turnedAt = now;
            car.turned = 0.0f;
        }
        car.action = action;
        if (reverses(action))
            car.turned += static_cast<float>(speed * seconds);
        if (!car.rolls && driver && speed < -0.25)
        {
            car.rolls = true;
            car.rolledAt = now;
            car.rolled = car.top = 0.0f;
            car.actions = 0u;
        }
        if (car.rolls)
        {
            car.rolled += static_cast<float>(speed * seconds);
            car.top = std::min(car.top, static_cast<float>(speed));
            car.actions |= 1u << (action & 31);
            if (speed > -0.1)
            {
                car.rolls = false;
                if (car.rolled < -0.2f)
                {
                    ++s_rolls;
                    s_rollWay += static_cast<double>(car.rolled);
                    std::fprintf(stderr, "[traffic] rolled t=%.2f slot %u model %d for %.2f s, way %.2f m, top %.2f m/s, actions %x\n", t, slot, model,
                                 (now - car.rolledAt) / 1000.0, static_cast<double>(car.rolled), static_cast<double>(car.top), car.actions);
                }
            }
        }
        const int32_t horn = rd<int32_t>(m, vehicle + 0x51Cu);
        if (car.hornAt == 0u && horn > 2)
            car.hornAt = now;
        else if (car.hornAt != 0u && horn <= 0)
        {
            const double time = (now - car.hornAt) / 1000.0;
            car.hornAt = 0u;
            ++s_horns;
            s_hornTime += time;
            std::fprintf(stderr, "[traffic] horn t=%.2f slot %u model %d for %.2f s\n", t, slot, model, time);
        }
        if (now < car.nextLine && car.nextLine - now <= 500u)
            return;
        car.nextLine = now - now % 500u + 500u;
        const int32_t left = action != 0 ? static_cast<int32_t>(rd<uint32_t>(m, vehicle + 0x3C4u) - now) : 0;
        std::fprintf(stderr, "[traffic] car t=%.2f slot %u model %d at %.1f,%.1f way %.0f v=%.2f action %d left %d driver %d mission %d style %d status %d wants %d touched %.1f s ago stuck %.1f s gas %.2f brake %.2f\n",
                     t, slot, model, static_cast<double>(pose.at.x), static_cast<double>(pose.at.y), std::atan2(-static_cast<double>(pose.forward.x), static_cast<double>(pose.forward.y)) * 57.29578,
                     speed, action, left, driver, signedByte(m, vehicle + 0x3C2u), signedByte(m, vehicle + 0x3C1u), m[vehicle + kTypeStatus] >> 3, m[vehicle + 0x3D8u],
                     (now - rd<uint32_t>(m, vehicle + 0x3Cu)) / 1000.0, (now - rd<uint32_t>(m, vehicle + 0x3B4u)) / 1000.0, static_cast<double>(rd<float>(m, vehicle + 0x4A4u)),
                     static_cast<double>(rd<float>(m, vehicle + 0x4A8u)));
    }
} // namespace detail

// Once per frame.
inline void tick(const uint8_t *m)
{
    using namespace detail;
    if (!wanted())
        return;
    const uint32_t now = rd<uint32_t>(m, kMs), cj = rd<uint32_t>(m, kPlayer), pool = rd<uint32_t>(m, kPool);
    const uint32_t passed = now - s_now;
    s_now = now;
    if (!inRam(cj) || !inRam(pool) || passed == 0u) // no game yet, or paused
        return;
    const uint32_t first = rd<uint32_t>(m, pool), flags = rd<uint32_t>(m, pool + 4u), count = std::min(rd<uint32_t>(m, pool + 8u), kCount);
    if (!inRam(first, count * kSize) || !inRam(flags, count))
        return;
    const bool loaded = passed > 500u; // the time has jumped
    const uint32_t own = (m[cj + 0x4A5u] & 1u) != 0u ? rd<uint32_t>(m, cj + 0x5CCu) : 0u;
    const Vec here = poseOf(m, cj).at;
    const double seconds = loaded ? 0.0 : passed / 1000.0;
    uint32_t all = 0u, driven = 0u, empty = 0u;
    for (uint32_t slot = 0u; slot < count; ++slot)
    {
        Car &car = s_cars[slot];
        const uint32_t vehicle = first + slot * kSize, name = (m[flags + slot] & 0x80u) != 0u ? 0u : 0x10000u | slot << 8 | m[flags + slot];
        if (name != car.name)
        {
            s_gone += car.name != 0u && car.random ? 1u : 0u;
            car = Car{};
            car.name = name;
            car.random = name != 0u && m[vehicle + 0x4ACu] == 1u;
            s_made += car.random && s_known ? 1u : 0u;
        }
        if (name == 0u)
            continue;
        ++all;
        const Pose pose = poseOf(m, vehicle);
        if (vehicle == own || loaded || !(away(pose.at, here) < kNear))
        {
            const bool random = car.random;
            car = Car{};
            car.name = name;
            car.random = random;
            continue;
        }
        ++(hasDriver(m, vehicle) ? driven : empty);
        s_watched += hasDriver(m, vehicle) ? seconds : 0.0;
        watch(m, vehicle, slot, car, pose, now, seconds);
    }
    s_known = true;
    if (now >= s_nextCount || s_nextCount - now > 500u)
    {
        s_nextCount = now - now % 500u + 500u;
        std::fprintf(stderr, "[traffic] count t=%.2f random %d police %d mission %d parked %d in the pool %u near %u driven %u empty, tries %u filling %u made %u gone %u density %.2f step %.3f\n",
                     now / 1000.0, rd<int32_t>(m, kCars), rd<int32_t>(m, kCars + 4u), rd<int32_t>(m, kCars + 8u), rd<int32_t>(m, kCars + 12u), all, driven, empty, s_tries, s_fillings,
                     s_made, s_gone, static_cast<double>(rd<float>(m, kDensity)), static_cast<double>(rd<float>(m, kStep)));
        s_tries = s_fillings = s_made = s_gone = 0u;
    }
    if (now >= s_nextSum || s_nextSum - now > 10000u)
    {
        s_nextSum = now - now % 10000u + 10000u;
        std::fprintf(stderr, "[traffic] sum t=%.2f watched %.1f vehicle s, turned %u (%.2f s, %.2f m), rolled %u (%.2f m), crashes %u, horns %u (%.2f s)\n", now / 1000.0, s_watched,
                     s_turns, s_turnTime, s_turnWay, s_rolls, s_rollWay, s_crashes, s_horns, s_hornTime);
    }
}

// Before the repairs hook their functions: a try they leave out is not counted.
inline void apply(PS2Runtime &runtime)
{
    using namespace detail;
    if (!wanted())
        return;
    const struct
    {
        uint32_t pc;
        GuestFn *original;
        GuestFn wrap;
    } hooks[] = {{kTouch, &s_touch, &touchWrap}, {kTry, &s_try, &tryWrap}};
    bool ok = true;
    for (const auto &h : hooks)
    {
        if (!runtime.hasFunction(h.pc))
        {
            ok = false;
            continue;
        }
        *h.original = runtime.lookupFunction(h.pc);
        ok = runtime.replaceFunction(h.pc, h.wrap) && ok;
    }
    std::fprintf(stderr, "[traffic] trace %s\n", ok ? "on" : "on, without crashes or tries");
}
} // namespace gta_sa_diag_traffic
