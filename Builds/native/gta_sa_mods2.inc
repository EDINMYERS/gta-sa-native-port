// gta_sa_mods2.inc - more extras asked for by the owner of this port, second file (first: gta_sa_mods.inc, whose helpers it
// uses and which calls it: frame() on every tick, idle() when no other piece of ours runs, draw() after the picture).
// Own code; nothing of any PC mod is in here. Every part has a switch, PS2X_GTA_MODS_<PART>=0 turns it off:
//
//   FUEL      a tank for every car and motorcycle, a gauge beside the radar. Empty = the engine stops. Stand still at a gas station to
//             fill up; the nearest two are on the radar below 20 %. A fuel can: phone (F9), or the F7 list in the vehicle.
//   SIGNALS   , and . = turn signals left and right, both = hazard lights, B = high beams. Controller: hold the PS button, L1 / R1 / Square.
//   HELMET    CJ puts a helmet on when he rides a motorcycle and has his own hat back afterwards.
//   BOOM      explosions near CJ shake the camera and leave more fire and smoke.
//   BETS      phone: two people nearby fight, a bet on one of them pays double.
//   HOUSES    four houses in Grove Street can be entered: Triangle (Enter) at the door, the same inside to leave. Not during a mission.
//   HANDLING  F7 in a car: softer springs, more roll, longer braking, as in GTA 4. Off at the start and during missions.
//   DESTROY   a rocket or a tank shell brings down the part of the map it hits, with fire, dust and a strong shake. Never during a mission,
//             never what CJ stands on; everything is back after loading, or when he is far away.
//   Number plate: last row of the list of vehicles for sale (F7). After an arrest an officer opens the cell.
//
// Game memory (SLUS_209.46 v3.00), each address read in the code of the script command that is named:
//   vehicles   pool *0x66C09C, 0xA80 bytes each (0441: model +0x22; 02E3: speed +0x44, x 50 = m/s; matrix *+0x14)
//              0918 engine: +0x430 bit 4 = it runs, +0x435 bit 1 = broken, it cannot run
//   models     *(0x7A9310 + 4 * model), +0x14 its collision model: lowest corner +0, highest +0xC (07E4)
//   mission    *(int *)(0x6B2770 + *0x66BC90) != 0 while one runs (0180)
//   clothes    *0x70A168: ten models from +0, eighteen textures from +0x28, as hashes; the hat is model 8 and texture 16 (087B)
//   explosions 0x686B60, sixteen of 0x7C bytes: +0 kind, +4 place, +0x28 still going (020C -> 0x12E1E0)
//   handling   *(vehicle + 0x38C), one set for every kind of vehicle (HANDLING.CFG): +0x28 grip, +0x7C engine, +0x94 brakes, +0xA0 steering lock,
//              +0xAC springs, +0xB0 dampers, +0xC4 anti-dive, +0xCC kind of vehicle
//   buildings  pool *0x66C0A0, 0x38 bytes each: +4 place and +0x10 heading or *+0x14 matrix, +0x1C bit 0 = solid, bit 7 = seen (0750), +0x30 the far version

namespace gta_sa_mods2
{
#if defined(GTA_TOUR_SHOTS)
namespace detail
{
    using namespace gta_sa_mods::detail;

    constexpr uint32_t kVehiclePool = 0x0066C09Cu, kVehicleSize = 0xA80u, kModels = 0x007A9310u, kHasMission = 0x0066BC90u, kGlobals = 0x006B2770u,
                       kClothes = 0x0070A168u, kHatModel = 0x20u, kHatTexture = 0x68u, kExplosions = 0x00686B60u;

    // The marks on the radar: +8 x, y, z; +0x14 counter, the upper half of the number a script gets; +0x25 bit 1 = in use;
    // +0x26 bits 2-5 = kind, 4 = on a place (0187, 018A -> 0x26B570; 0164 -> 0x26BA00). Save page open: set 0x23B290, cleared 0x23B154.
    constexpr uint32_t kMarks = 0x00702A80u, kMarkSize = 0x28u, kMarkCount = 175u, kSavePage = 0x007005B0u;
    inline bool useMark(uint8_t *m, int32_t number, bool use) // false: it is gone, or nothing had to be changed
    {
        const uint32_t i = static_cast<uint32_t>(number) & 0xFFFFu, mark = kMarks + i * kMarkSize;
        if (i >= kMarkCount || rd<uint16_t>(m, mark + 0x14u) != static_cast<uint32_t>(number) >> 16)
            return false;
        const uint8_t flags = rd<uint8_t>(m, mark + 0x25u);
        if (((flags & 2u) != 0) == use)
            return false;
        wr<uint8_t>(m, mark + 0x25u, static_cast<uint8_t>(use ? flags | 2u : flags & 0xFDu));
        return true;
    }

    struct Tank { uint32_t vehicle = 0; int model = 0; float fuel = 1.0f; double seen = 0; bool stopped = false; };
    struct Boom { float x, y, z, way; int kind; };
    struct Effect { int32_t handle; double until; };
    struct More
    {
        std::vector<Tank> tanks;
        uint32_t vehicle = 0; // handle of the one CJ sits in, or sat in last
        double satSince = 0, outSince = 0, stoodSince = 0;
        // gas station
        int32_t blips[2] = {};
        int marked[2] = {-1, -1};
        int32_t hidden[3] = {}; // marks that look unused while the save page is open
        bool filling = false, asked = false;
        float budget = 0, spent = 0;
        double nextBlips = 0;
        // lights
        int signal = 0; // 1 left, 2 right, 3 both
        bool beams = false, beamsSet = false;
        float turned = 0, lastHeading = 0;
        uint32_t lampScript[3] = {};
        // helmet
        bool helmet = false;
        uint32_t hat[2] = {}, helmetHash[2] = {};
        double nextHelmet = 0;
        // explosions
        std::vector<Boom> booms;
        std::vector<Effect> effects;
        uint32_t burning = 0;
        double nextBoom = 0;
        // a bet
        int32_t fighter[2] = {}, mark[2] = {};
        int stake = 0, backed = 0;
        double betUntil = 0, nextLook = 0, nextPush = 0;
        // handling
        bool heavy = false;
        uint32_t changed = 0; // the set that is changed now
        float normal[7] = {};
        // destruction
        struct Fallen { uint32_t building; uint16_t model; uint8_t flags; float x, y; };
        std::vector<Fallen> fallen;
        // houses
        int inside = -1;
        bool triangle = false;
        double nextHint = 0;
        double nextSwim = 0;
    };
    inline More &more()
    {
        static More x;
        return x;
    }
    struct Switches { bool fuel, signals, helmet, boom, bets, houses, handling, destroy; };
    inline Switches switches()
    {
        static const bool handling = setting("PS2X_GTA_MODS_HANDLING", 1) != 0, destroy = setting("PS2X_GTA_MODS_DESTROY", 0) != 0;
        return {on(kModFuel), on(kModSignals), on(kModHelmet), on(kModBoom), on(kModBets), on(kModHouses), handling && s_mod[kModAll].load(std::memory_order_relaxed), destroy};
    }

    // ---- between the threads ----
    enum Key2 { kLeft = 1, kRight = 2, kBeams = 4 };
    inline std::atomic<int> s_keys2{0};
    inline std::atomic<float> s_fuel{-1.0f}; // of the vehicle CJ sits in, below 0 = no gauge
    inline std::atomic<int> s_signalOn{0};

    // ---- the vehicle ----
    inline uint32_t vehicleOf(const uint8_t *m)
    {
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed);
        if (!validPtr(ped) || (rd<uint8_t>(m, ped + 0x4A5u) & 1u) == 0)
            return 0;
        const uint32_t v = rd<uint32_t>(m, ped + 0x5CCu);
        return validPtr(v) ? v : 0;
    }
    inline uint32_t handleOf(const uint8_t *m, uint32_t vehicle)
    {
        const uint32_t pool = rd<uint32_t>(m, kVehiclePool);
        if (!validPtr(pool))
            return 0;
        const uint32_t first = rd<uint32_t>(m, pool), flags = rd<uint32_t>(m, pool + 4u), size = rd<uint32_t>(m, pool + 8u);
        const uint32_t index = (vehicle - first) / kVehicleSize;
        return vehicle < first || (vehicle - first) % kVehicleSize != 0 || index >= size || !validPtr(flags) ? 0u : index << 8 | rd<uint8_t>(m, flags + index);
    }
    inline uint32_t fromHandle(const uint8_t *m, uint32_t handle) // 0 when it is gone
    {
        const uint32_t pool = rd<uint32_t>(m, kVehiclePool);
        if (handle == 0 || !validPtr(pool))
            return 0;
        const uint32_t index = handle >> 8, flags = rd<uint32_t>(m, pool + 4u);
        return index < rd<uint32_t>(m, pool + 8u) && validPtr(flags) && rd<uint8_t>(m, flags + index) == (handle & 0xFFu)
                   ? rd<uint32_t>(m, pool) + index * kVehicleSize
                   : 0u;
    }
    inline bool isMotorcycle(int model)
    {
        for (const int b : {448, 461, 462, 463, 468, 471, 521, 522, 523, 581, 586})
            if (b == model)
                return true;
        return false;
    }
    inline bool hasTank(int model) // cars, trucks and motorcycles; nobody should fall from the sky or drift at sea
    {
        for (const int b : {417, 425, 430, 435, 441, 446, 447, 449, 450, 452, 453, 454, 460, 464, 465, 469, 472, 473, 476, 481, 484, 487, 488, 493, 497,
                            501, 509, 510, 511, 512, 513, 519, 520, 537, 538, 539, 548, 553, 563, 564, 569, 570, 577, 584, 590, 591, 592, 593, 594, 595,
                            606, 607, 608, 610, 611})
            if (b == model)
                return false;
        return model >= 400 && model <= 611;
    }
    inline bool onMission(const uint8_t *m)
    {
        const uint32_t at = rd<uint32_t>(m, kHasMission);
        return at != 0 && at < 0x20000u && rd<int32_t>(m, kGlobals + at) != 0;
    }
    struct Frame3 { float right[3], ahead[3], up[3], at[3], low[3], high[3]; }; // where a vehicle stands and how large it is
    inline bool frameOf(const uint8_t *m, uint32_t vehicle, Frame3 &f)
    {
        const uint32_t matrix = rd<uint32_t>(m, vehicle + 0x14u), model = rd<uint16_t>(m, vehicle + 0x22u);
        const uint32_t info = model < 20000u ? rd<uint32_t>(m, kModels + 4u * model) : 0u, box = validPtr(info) ? rd<uint32_t>(m, info + 0x14u) : 0u;
        if (!validPtr(matrix) || !validPtr(box))
            return false;
        for (uint32_t i = 0; i < 3u; ++i)
        {
            f.right[i] = rd<float>(m, matrix + 4u * i), f.ahead[i] = rd<float>(m, matrix + 0x10u + 4u * i);
            f.up[i] = rd<float>(m, matrix + 0x20u + 4u * i), f.at[i] = rd<float>(m, matrix + 0x30u + 4u * i);
            f.low[i] = rd<float>(m, box + 4u * i), f.high[i] = rd<float>(m, box + 0xCu + 4u * i);
        }
        return std::isfinite(f.at[0]) && f.high[1] > 0.3f && f.high[1] < 20.0f && f.low[1] < -0.3f;
    }
    inline float speedOf(const uint8_t *m, uint32_t vehicle)
    {
        return 50.0f * std::hypot(rd<float>(m, vehicle + 0x44u), rd<float>(m, vehicle + 0x48u), rd<float>(m, vehicle + 0x4Cu));
    }

    // ---- lights that are drawn again every frame ----
    // A lamp of the game lives one frame: command 024F has to run in each. So this piece of script is not taken out after one frame like
    // the others, it is written anew every time. It leaves the game's list as soon as nothing shines or the game does not run.
    // 024F: a lamp (kind 0 = star, 1 = headlight). 016F: light on the ground, 5 = the picture of two headlights.
    inline Code lamp(float px, float py, float pz, float size, int kind, int red, int green, int blue)
    {
        Code c;
        c.op(0x024F).f(px).f(py).f(pz).f(size).i8(kind).i8(0).shortest(red).shortest(green).shortest(blue);
        return c;
    }
    inline void hideLamps(uint8_t *m, uint32_t &slot)
    {
        if (slot != 0 && alive(m, slot))
            remove(m, slot);
        slot = 0;
    }
    inline void showLamps(uint8_t *m, More &x, const std::vector<Code> &lamps)
    {
        size_t next = 0;
        for (uint32_t &slot : x.lampScript)
        {
            Code c;
            for (; next < lamps.size() && c.size + lamps[next].size + 7u <= sizeof(c.bytes); ++next) // 7 = the wait at the end
                c.raw(lamps[next].bytes, lamps[next].size);
            if (c.size == 0)
            {
                hideLamps(m, slot);
                continue;
            }
            c.finish();
            if (slot != 0 && !alive(m, slot))
                slot = 0;
            if (slot == 0 && c.fits)
                slot = gta_sa_tour::detail::startScript(m);
            if (slot == 0)
                continue;
            std::memcpy(m + slot + kName, "mods", 5);
            std::memcpy(m + slot + kCode, c.bytes, c.size);
            wr<uint32_t>(m, slot + kBaseIp, slot + kCode);
            wr<uint32_t>(m, slot + kIp, slot + kCode);
            wr<uint32_t>(m, slot + kWake, 0u);
        }
    }
    inline void lights(uint8_t *m, State &s, More &x, int keys, bool run, double now)
    {
        const uint32_t v = run ? vehicleOf(m) : 0u;
        Frame3 f;
        if (v == 0 || !frameOf(m, v, f))
        {
            showLamps(m, x, {});
            if (!run)
                return;
            s_signalOn.store(0, std::memory_order_relaxed);
            return;
        }
        if (keys & kLeft)
            x.signal ^= 1, x.turned = 0;
        if (keys & kRight)
            x.signal ^= 2, x.turned = 0;
        if (keys & kBeams)
        {
            x.beams = !x.beams;
            note(x.beams ? "High beams on" : "High beams off", 1.5);
        }
        // A single signal goes out by itself after the turn.
        const float heading = std::atan2(-f.ahead[0], f.ahead[1]);
        float by = heading - x.lastHeading;
        by -= 6.2831853f * std::round(by / 6.2831853f);
        x.lastHeading = heading;
        if (x.signal == 1 || x.signal == 2)
        {
            const float right = x.signal == 1 ? by : -by; // the way it points to
            x.turned = std::max(0.0f, x.turned + right);
            if (x.turned > 0.9f && std::fabs(by) < 0.0025f)
                x.signal = 0;
        }
        // A lamp is seen from the side it shines to: from behind the car its headlights must not glare through it.
        const uint32_t view = rd<uint32_t>(m, 0x006FF090u + 0x14u); // the camera's matrix
        float eye[3] = {f.at[0], f.at[1], f.at[2]};
        for (uint32_t i = 0; i < 3u && validPtr(view); ++i)
            eye[i] = rd<float>(m, view + 0x30u + 4u * i);
        std::vector<Code> lamps;
        const auto place = [&](float side, float along, float up, float size, int kind, float r, float g, float b, float from) {
            float p[3], d = 0, length = 0;
            for (int i = 0; i < 3; ++i)
            {
                p[i] = f.at[i] + f.right[i] * side + f.ahead[i] * along + f.up[i] * up;
                d += (eye[i] - p[i]) * f.ahead[i], length += (eye[i] - p[i]) * (eye[i] - p[i]);
            }
            d = (along > 0.0f ? d : -d) / std::max(std::sqrt(length), 0.1f); // 1 = straight in front of the lamp
            const float seen = std::clamp((d - from) / 0.35f, 0.0f, 1.0f);
            if (seen > 0.05f)
                lamps.push_back(lamp(p[0], p[1], p[2], size, kind, static_cast<int>(r * seen), static_cast<int>(g * seen), static_cast<int>(b * seen)));
        };
        const bool bright = std::fmod(now, 0.8) < 0.45;
        s_signalOn.store(bright ? x.signal : 0, std::memory_order_relaxed);
        const float wide = std::max(0.15f, std::min(f.high[0], 1.35f) - 0.14f), middle = f.low[2] + 0.42f * (std::min(f.high[2], f.low[2] + 1.9f) - f.low[2]);
        if (bright)
            for (int i = 0; i < 4; ++i)
            {
                const bool left = (i & 1) == 0;
                if ((x.signal & (left ? 1 : 2)) != 0)
                    place(left ? -wide : wide, i < 2 ? f.high[1] - 0.06f : f.low[1] + 0.04f, middle, 0.44f, 0, 255, 120, 0, -0.35f);
            }
        if (x.beams)
        {
            place(-0.8f * wide, f.high[1] + 0.05f, middle, 0.90f, 1, 190, 200, 220, 0.0f);
            place(0.8f * wide, f.high[1] + 0.05f, middle, 0.90f, 1, 190, 200, 220, 0.0f);
            const float reach = 13.0f, start = f.high[1] + 1.0f; // from there to twice as far
            Code c;
            c.op(0x016F).i8(5).f(f.at[0] + f.ahead[0] * (start + reach)).f(f.at[1] + f.ahead[1] * (start + reach)).f(f.at[2] + f.ahead[2] * (start + reach) + 0.5f);
            c.f(heading * 57.29578f).f(reach).shortest(200).shortest(150).shortest(155).shortest(165);
            lamps.push_back(c);
        }
        showLamps(m, x, lamps);
        (void)s;
    }

    // ---- fuel ----
    // The gas stations of San Andreas: where the pumps stand.
    inline constexpr float kStations[][3] = {{1937.4f, -1773.2f, 13.1f},   {1004.0f, -939.3f, 42.2f},    {660.5f, -565.0f, 16.1f},   {1382.6f, 460.9f, 20.0f},
                                             {-91.4f, -1169.9f, 2.1f},     {-1606.0f, -2714.3f, 48.3f},  {-2244.1f, -2560.6f, 31.6f}, {-1679.5f, 412.5f, 7.0f},
                                             {-2407.1f, 976.2f, 45.0f},    {-1327.6f, 2677.4f, 49.8f},   {-1470.0f, 1864.2f, 32.4f}, {612.0f, 1692.0f, 7.0f},
                                             {1595.5f, 2198.1f, 10.4f},    {2202.2f, 2472.7f, 10.6f},    {2115.2f, 920.0f, 10.5f},   {2640.7f, 1106.0f, 10.5f},
                                             {2146.3f, 2748.3f, 10.5f}};
    inline constexpr int kStationCount = static_cast<int>(sizeof(kStations) / sizeof(kStations[0]));
    inline int nearestStation(const float (&at)[3], int notThis, float &way)
    {
        int best = -1;
        way = 1e9f;
        for (int i = 0; i < kStationCount; ++i)
        {
            const float d = std::hypot(kStations[i][0] - at[0], kStations[i][1] - at[1]);
            if (i != notThis && d < way)
                way = d, best = i;
        }
        return best;
    }
    inline Tank &tankOf(State &s, More &x, uint32_t handle, int model, double now)
    {
        Tank *oldest = nullptr;
        for (Tank &t : x.tanks)
        {
            if (t.vehicle == handle && t.model == model)
            {
                t.seen = now;
                return t;
            }
            if (oldest == nullptr || t.seen < oldest->seen)
                oldest = &t;
        }
        if (x.tanks.size() < 64u)
        {
            x.tanks.emplace_back();
            oldest = &x.tanks.back();
        }
        *oldest = Tank{handle, model, static_cast<int32_t>(handle) == s.bought ? 1.0f : 0.40f + 0.01f * static_cast<float>(dice(s, 61)), now, false};
        static const int test = setting("PS2X_GTA_MODS_FUEL_TEST", 0); // tests only: every tank starts with so many percent
        if (test > 0)
            oldest->fuel = 0.01f * static_cast<float>(test);
        if (logging())
            std::fprintf(stderr, "[mods] vehicle %u, model %d: tank %.0f %%\n", handle, model, oldest->fuel * 100.0f);
        return *oldest;
    }
    inline void burn(uint8_t *m, State &s, More &x, uint32_t v, uint32_t handle, double passed, double now)
    {
        const int model = rd<uint16_t>(m, v + 0x22u);
        if (!hasTank(model))
        {
            s_fuel.store(-1.0f, std::memory_order_relaxed);
            return;
        }
        Tank &t = tankOf(s, x, handle, model, now);
        static const float minutes = static_cast<float>(std::max(1, setting("PS2X_GTA_MODS_FUEL_MINUTES", 15))); // a full tank, driving normally
        const float before = t.fuel;
        if (!onMission(m)) // nobody fails a mission because of this
            t.fuel = std::max(0.0f, t.fuel - static_cast<float>(passed) * (0.25f + 0.75f * std::min(speedOf(m, v) / 20.0f, 1.6f)) / (60.0f * minutes));
        s_fuel.store(t.fuel, std::memory_order_relaxed);
        if (before >= 0.2f && t.fuel < 0.2f)
            note("Fuel is running low: the next gas stations are on the radar", 4.0);
        if (t.fuel <= 0.0f)
        {
            if (!t.stopped)
                note("Out of fuel. A fuel can: F7 here, or by phone (F9)", 6.0);
            t.stopped = true;
            m[(v + 0x435u) & 0x01FFFFFFu] |= 2u;
            m[(v + 0x430u) & 0x01FFFFFFu] &= static_cast<uint8_t>(~0x10u);
        }
        else if (t.stopped)
        {
            t.stopped = false;
            m[(v + 0x435u) & 0x01FFFFFFu] &= static_cast<uint8_t>(~2u);
            m[(v + 0x430u) & 0x01FFFFFFu] |= 0x10u;
        }
    }
    inline bool useCan(const uint8_t *m, State &s, int price) // a third of a tank for the vehicle CJ sits in or stands beside
    {
        More &x = more();
        const uint32_t v = fromHandle(m, x.vehicle);
        float at[3];
        Frame3 f;
        if (v == 0 || !hasTank(rd<uint16_t>(m, v + 0x22u)) || !position(m, at) || !frameOf(m, v, f) || std::hypot(f.at[0] - at[0], f.at[1] - at[1]) > 12.0f)
        {
            note("Stand next to your vehicle");
            return false;
        }
        Tank &t = tankOf(s, x, x.vehicle, rd<uint16_t>(m, v + 0x22u), seconds());
        if (t.fuel > 0.9f)
        {
            note("The tank is full");
            return false;
        }
        t.fuel = std::min(1.0f, t.fuel + 0.35f);
        pay(s, price);
        note("The fuel can is in the tank");
        return true;
    }
    // At the pump. True = a piece of script was queued.
    inline bool station(const uint8_t *m, State &s, More &x, uint32_t v, double passed, double now)
    {
        const bool tank = v != 0 && hasTank(rd<uint16_t>(m, v + 0x22u));
        float at[3] = {}, way = 1e9f;
        const int near = tank && position(m, at) ? nearestStation(at, -1, way) : -1;
        const bool stands = near >= 0 && way < 13.0f && std::fabs(kStations[near][2] - at[2]) < 6.0f && speedOf(m, v) < 0.5f;
        Tank *t = tank ? &tankOf(s, x, x.vehicle, rd<uint16_t>(m, v + 0x22u), now) : nullptr;
        if (!stands)
            x.stoodSince = 0;
        else if (x.stoodSince == 0)
            x.stoodSince = now;
        if (!x.filling)
        {
            if (!stands || t->fuel > 0.95f || now - x.stoodSince < 1.0 || x.asked)
            {
                x.asked = x.asked && stands;
                return false;
            }
            x.asked = true; // once per stop
            add(s, [](Code &c) { c.op(0x010B).i8(0).local(0); }, [&x](const Results &r) {
                if (r.i[0] < 5)
                    note("No money for fuel");
                else
                    x.filling = true, x.budget = static_cast<float>(r.i[0]), x.spent = 0;
            });
            return true;
        }
        const float more = std::min({static_cast<float>(passed) * 0.14f, t != nullptr ? 1.0f - t->fuel : 0.0f, (x.budget - x.spent) / 60.0f});
        if (stands && t != nullptr && more > 0.0f)
        {
            t->fuel += more;
            x.spent += more * 60.0f; // a full tank costs $60
            char text[64];
            static char s_text[2][64];
            static int s_which = 0;
            std::snprintf(text, sizeof(text), "Filling up: %d %%   $%d", static_cast<int>(t->fuel * 100.0f + 0.5f), static_cast<int>(x.spent + 0.99f));
            s_which ^= 1;
            std::memcpy(s_text[s_which], text, sizeof(text));
            note(s_text[s_which], 1.0);
            return false;
        }
        x.filling = false;
        const int price = static_cast<int>(x.spent + 0.99f);
        if (logging())
            std::fprintf(stderr, "[mods] filled up for $%d\n", price);
        if (price <= 0)
            return false;
        pay(s, price);
        note("Thank you, have a good trip", 2.0);
        return true;
    }
    inline bool markStations(const uint8_t *m, State &s, More &x, bool wanted, double now)
    {
        float at[3], way = 0;
        if (now < x.nextBlips || !position(m, at))
            return false;
        x.nextBlips = now + 1.0;
        for (int i = 0; i < 2; ++i)
        {
            const int next = !wanted ? -1 : i == 0 ? nearestStation(at, -1, way) : nearestStation(at, nearestStation(at, -1, way), way);
            if (next == x.marked[i] || (next >= 0 && next == x.marked[1 - i]))
                continue;
            const int32_t old = x.blips[i];
            x.marked[i] = next, x.blips[i] = 0;
            add(s, [old, next](Code &c) {
                if (old != 0)
                    c.op(0x0164).i32(static_cast<uint32_t>(old));
                if (next >= 0)
                    c.op(0x018A).f(kStations[next][0]).f(kStations[next][1]).f(kStations[next][2]).local(0);
            }, [&x, i, next](const Results &r) { x.blips[i] = next >= 0 ? r.i[0] : 0; });
            return true;
        }
        return false;
    }

    // ---- helmet ----
    inline bool helmet(uint8_t *m, State &s, More &x, uint32_t v, bool onFoot, double now)
    {
        const uint32_t clothes = rd<uint32_t>(m, kClothes);
        if (!validPtr(clothes) || now < x.nextHelmet)
            return false;
        const bool rides = v != 0 && isMotorcycle(rd<uint16_t>(m, v + 0x22u)) && speedOf(m, v) > 0.5f; // not while he is getting on
        if (rides && !x.helmet && now - x.satSince > 1.0)
        {
            x.hat[0] = rd<uint32_t>(m, clothes + kHatModel), x.hat[1] = rd<uint32_t>(m, clothes + kHatTexture);
            x.helmet = true;
            x.nextHelmet = now + 2.0;
            add(s, [](Code &c) { c.op(0x087B).i8(0).type(14).raw("\x04MOTO", 5).type(14).raw("\x04MOTO", 5).i8(16); c.op(0x070D).i8(0); }, [&x, m, clothes](const Results &) {
                x.helmetHash[0] = rd<uint32_t>(m, clothes + kHatModel), x.helmetHash[1] = rd<uint32_t>(m, clothes + kHatTexture);
                if (logging())
                    std::fprintf(stderr, "[mods] helmet on, hat was %08x %08x\n", x.hat[0], x.hat[1]);
            });
            return true;
        }
        if (x.helmet && onFoot && now - x.outSince > 0.6)
        {
            x.helmet = false;
            x.nextHelmet = now + 2.0;
            // Something else on his head by now (a mission, a shop)? Then that stays.
            if (rd<uint32_t>(m, clothes + kHatModel) != x.helmetHash[0] || rd<uint32_t>(m, clothes + kHatTexture) != x.helmetHash[1])
                return false;
            wr<uint32_t>(m, clothes + kHatModel, x.hat[0]);
            wr<uint32_t>(m, clothes + kHatTexture, x.hat[1]);
            add(s, [](Code &c) { c.op(0x070D).i8(0); }, [](const Results &) {
                if (logging())
                    std::fprintf(stderr, "[mods] helmet off\n");
            });
            return true;
        }
        return false;
    }

    // ---- explosions ----
    inline void watchExplosions(const uint8_t *m, More &x)
    {
        float at[3];
        const bool known = position(m, at);
        for (uint32_t i = 0; i < 16u; ++i)
        {
            const uint32_t e = kExplosions + i * 0x7Cu, bit = 1u << i;
            const bool burns = rd<uint8_t>(m, e + 0x28u) != 0;
            if (burns && (x.burning & bit) == 0 && known && x.booms.size() < 6u)
            {
                Boom b{rd<float>(m, e + 4u), rd<float>(m, e + 8u), rd<float>(m, e + 12u), 0, rd<int32_t>(m, e)};
                b.way = std::hypot(b.x - at[0], b.y - at[1], b.z - at[2]);
                if (b.way < 110.0f && b.kind != 1 && b.kind != 11) // a molotov and the small ones have nothing to add
                    x.booms.push_back(b);
            }
            x.burning = burns ? x.burning | bit : x.burning & ~bit;
        }
    }
    inline bool collapse(uint8_t *m, More &x, const Boom &b);
    inline bool boom(uint8_t *m, State &s, More &x, double now)
    {
        if (!x.booms.empty() && now >= x.nextBoom && x.effects.size() < 10u)
        {
            const Boom b = x.booms.front();
            x.booms.erase(x.booms.begin());
            x.nextBoom = now + 0.15;
            const bool falls = switches().destroy && (b.kind == 2 || b.kind == 3 || b.kind == 10) && collapse(m, x, b);
            const int shake = static_cast<int>((falls ? 900.0f : b.kind == 0 ? 260.0f : 460.0f) * std::pow(std::max(0.0f, 1.0f - b.way / 110.0f), 1.5f));
            add(s, [b, shake](Code &c) {
                if (shake > 20)
                    c.op(0x0003).shortest(shake);
                c.op(0x064B).type(14).raw("\x0F" "EXPLOSION_LARGE", 16).f(b.x).f(b.y).f(b.z + 0.8f).i8(1).local(0);
                c.op(0x064C).local(0);
            }, [&x, b, shake, now](const Results &r) {
                for (const int k : {0, 1})
                    if (r.i[k] != 0)
                        x.effects.push_back({r.i[k], now + (k == 0 ? 5.0 : 7.0)});
                if (logging())
                    std::fprintf(stderr, "[mods] explosion of kind %d, %.0f m away: shake %d, effects %d %d\n", b.kind, b.way, shake, r.i[0], r.i[1]);
            });
            return true;
        }
        for (size_t i = 0; i < x.effects.size(); ++i)
            if (now >= x.effects[i].until)
            {
                const uint32_t handle = static_cast<uint32_t>(x.effects[i].handle);
                x.effects.erase(x.effects.begin() + static_cast<std::ptrdiff_t>(i));
                add(s, [handle](Code &c) { c.op(0x0650).i32(handle); });
                return true;
            }
        return false;
    }
    // ---- a bet on a street fight ----
    inline void endBet(State &s, More &x, const char *say)
    {
        const uint32_t a = static_cast<uint32_t>(x.fighter[0]), b = static_cast<uint32_t>(x.fighter[1]), c1 = static_cast<uint32_t>(x.mark[0]), c2 = static_cast<uint32_t>(x.mark[1]);
        add(s, [a, b, c1, c2](Code &c) {
            if (c1 != 0)
                c.op(0x0164).i32(c1);
            if (c2 != 0)
                c.op(0x0164).i32(c2);
            c.op(0x01C2).i32(a);
            c.op(0x01C2).i32(b);
        });
        x.fighter[0] = x.fighter[1] = x.mark[0] = x.mark[1] = x.stake = 0;
        if (say != nullptr)
            note(say, 4.0);
    }
    inline void findFighters(const uint8_t *m, State &s, More &x)
    {
        float at[3];
        if (x.fighter[0] != 0 || !position(m, at))
            return;
        const float px = at[0], py = at[1], z = at[2];
        add(s, [px, py, z](Code &c) {
            c.op(0x073F).f(px).f(py).f(z).f(35.0f).i8(1).i8(0).i8(0).local(0);
            c.op(0x073F).f(px).f(py).f(z).f(35.0f).i8(1).i8(0).i8(0).local(1);
        }, [&s, &x](const Results &r) {
            const int32_t a = r.i[0], b = r.i[1];
            if (a <= 0 || b <= 0 || a == b)
            {
                if (a > 0)
                    add(s, [a](Code &c) { c.op(0x01C2).i32(static_cast<uint32_t>(a)); });
                note("Nobody around here wants to fight");
                return;
            }
            x.fighter[0] = a, x.fighter[1] = b;
            add(s, [a, b](Code &c) {
                c.op(0x0187).i32(static_cast<uint32_t>(a)).local(0);
                c.op(0x0165).local(0).i8(0);
                c.op(0x0187).i32(static_cast<uint32_t>(b)).local(1);
                c.op(0x0165).local(1).i8(1);
            }, [&x](const Results &marks) {
                x.mark[0] = marks.i[0], x.mark[1] = marks.i[1];
                s_menuRow.store(0, std::memory_order_relaxed);
                s_menuKind.store(3, std::memory_order_release);
            });
        });
    }
    inline void push(State &s, const More &x, bool first)
    {
        const uint32_t a = static_cast<uint32_t>(x.fighter[0]), b = static_cast<uint32_t>(x.fighter[1]);
        add(s, [a, b, first](Code &c) {
            if (first)
                c.op(0x0223).i32(a).i8(50), c.op(0x0223).i32(b).i8(50); // a fair fight, and a short one
            c.op(0x05E2).i32(a).i32(b);
            c.op(0x05E2).i32(b).i32(a);
        });
    }
    inline bool watchBet(State &s, More &x, double now)
    {
        if (x.stake == 0 || now < x.nextLook)
            return false;
        x.nextLook = now + 0.7;
        if (now > x.betUntil)
        {
            money(s, x.stake);
            endBet(s, x, "They made up. Your money is back");
            return true;
        }
        if (now >= x.nextPush) // somebody walked away
        {
            x.nextPush = now + 6.0;
            push(s, x, false);
            return true;
        }
        const uint32_t a = static_cast<uint32_t>(x.fighter[0]), b = static_cast<uint32_t>(x.fighter[1]);
        add(s, [a, b](Code &c) { c.op(0x0226).i32(a).local(0); c.op(0x0226).i32(b).local(1); }, [&s, &x](const Results &r) {
            if (x.stake == 0 || (r.i[0] > 0 && r.i[1] > 0))
                return;
            const int winner = r.i[0] > 0 ? 0 : 1;
            const bool won = winner == x.backed && (r.i[0] > 0 || r.i[1] > 0);
            if (logging())
                std::fprintf(stderr, "[mods] bet: health %d and %d, on %d, stake $%d: %s\n", r.i[0], r.i[1], x.backed, x.stake, won ? "won" : "lost");
            if (won)
                money(s, 2 * x.stake);
            endBet(s, x, won ? "You won the bet: double your money" : "You lost the bet");
        });
        return true;
    }

    // ---- houses ----
    struct House { float door[3]; int area; float in[3]; };
    inline constexpr House kHouses[] = { // all of them seen in pictures; heights are those of the floor
        {{2459.5f, -1690.0f, 12.5f}, 2, {225.7f, 1240.0f, 1081.1f}},   // Ryder's: a dark living room (his own rooms have no light)
        {{2523.3f, -1679.3f, 14.5f}, 1, {2527.0f, -1679.2f, 1014.5f}}, // Sweet's own hall
        {{2498.6f, -1642.8f, 12.8f}, 1, {223.0f, 1289.3f, 1081.2f}},   // a living room with a blue light
        {{2469.5f, -1646.8f, 12.8f}, 10, {2259.4f, -1135.8f, 1049.6f}}}; // a run-down flat
    inline bool houses(const uint8_t *m, State &s, More &x, int32_t handle, bool onFoot, double now)
    {
        const bool down = rd<int16_t>(m, 0x7016C0u + 0x1Eu) != 0, pressed = down && !x.triangle;
        x.triangle = down;
        const uint32_t ped = rd<uint32_t>(m, kPlayerPed);
        float at[3];
        if (!onFoot || !validPtr(ped) || !position(m, at))
            return false;
        const int area = rd<uint8_t>(m, ped + kArea);
        if (area == 0)
            x.inside = -1;
        if (x.inside >= 0)
        {
            const House &h = kHouses[x.inside];
            if (std::hypot(h.in[0] - at[0], h.in[1] - at[1]) > 1.8f)
                return false;
            if (now >= x.nextHint)
                x.nextHint = now + 0.5, note("Triangle (Enter): go out", 0.7);
            if (!pressed)
                return false;
            x.inside = -1;
            s.busy = true;
            goTo(s, handle, 0, h.door[0], h.door[1], h.door[2], [&s] { s.busy = false; });
            return true;
        }
        if (area != 0 || onMission(m))
            return false;
        for (int i = 0; i < static_cast<int>(sizeof(kHouses) / sizeof(kHouses[0])); ++i)
        {
            const House &h = kHouses[i];
            if (std::hypot(h.door[0] - at[0], h.door[1] - at[1]) > 1.8f || std::fabs(h.door[2] - at[2]) > 2.5f)
                continue;
            if (now >= x.nextHint)
                x.nextHint = now + 0.5, note("Triangle (Enter): go in", 0.7);
            if (!pressed)
                return false;
            s.busy = true;
            if (logging())
                std::fprintf(stderr, "[mods] into house %d\n", i);
            goTo(s, handle, h.area, h.in[0], h.in[1], h.in[2], [&s, &x, i] { s.busy = false; x.inside = i; });
            return true;
        }
        return false;
    }
    // ---- handling ----
    inline constexpr uint32_t kSetOffsets[7] = {0x28u, 0x7Cu, 0x94u, 0xA0u, 0xACu, 0xB0u, 0xC4u};
    inline constexpr float kHeavier[7] = {0.94f, 0.90f, 0.62f, 0.88f, 0.60f, 0.55f, 0.30f};
    inline void normalHandling(uint8_t *m, More &x)
    {
        for (int i = 0; i < 7 && x.changed != 0; ++i)
            wr<float>(m, x.changed + kSetOffsets[i], x.normal[i]);
        x.changed = 0;
    }
    inline void handling(uint8_t *m, More &x, uint32_t v)
    {
        const int model = v != 0 ? rd<uint16_t>(m, v + 0x22u) : 0;
        const uint32_t set = v != 0 && x.heavy && switches().handling && hasTank(model) && !isMotorcycle(model) && !onMission(m) ? rd<uint32_t>(m, v + 0x38Cu) : 0u;
        if (set == x.changed)
            return;
        normalHandling(m, x);
        if (!validPtr(set))
            return;
        for (int i = 0; i < 7; ++i)
            x.normal[i] = rd<float>(m, set + kSetOffsets[i]);
        // Is it what we think it is? Mass, brakes and springs of a car lie in these ranges.
        const float mass = rd<float>(m, set + 4u);
        if (!(mass > 300.0f && mass < 60000.0f) || !(x.normal[2] > 0.0f && x.normal[2] < 100.0f) || !(x.normal[4] > 0.1f && x.normal[4] < 8.0f))
            return;
        x.changed = set;
        for (int i = 0; i < 7; ++i)
            wr<float>(m, set + kSetOffsets[i], x.normal[i] * kHeavier[i]);
        if (logging())
            std::fprintf(stderr, "[mods] heavy handling, model %d: mass %.0f, grip %.2f, engine %.4f, brakes %.5f, lock %.1f, springs %.2f, dampers %.2f, dive %.2f\n", model,
                         mass, x.normal[0], x.normal[1], x.normal[2], x.normal[3], x.normal[4], x.normal[5], x.normal[6]);
    }

    // ---- destruction ----
    inline void rebuild(uint8_t *m, More &x, const float *from) // everything, or only what is far from here
    {
        for (size_t i = x.fallen.size(); i-- > 0;)
        {
            const More::Fallen &f = x.fallen[i];
            if (from != nullptr && std::hypot(f.x - from[0], f.y - from[1]) < 500.0f)
                continue;
            if (rd<uint16_t>(m, f.building + 0x22u) == f.model) // the far parts of the map are taken out of memory; then there is nothing to do
                m[(f.building + 0x1Cu) & 0x01FFFFFFu] |= f.flags & 0x81u;
            x.fallen.erase(x.fallen.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    inline bool collapse(uint8_t *m, More &x, const Boom &b)
    {
        const uint32_t pool = rd<uint32_t>(m, 0x0066C0A0u);
        float cj[3];
        if (!validPtr(pool) || !position(m, cj) || onMission(m) || x.fallen.size() > 60u)
            return false;
        const uint32_t first = rd<uint32_t>(m, pool), used = rd<uint32_t>(m, pool + 4u), count = std::min<uint32_t>(rd<uint32_t>(m, pool + 8u), 20000u);
        if (!validPtr(first) || !validPtr(used))
            return false;
        uint32_t best = 0;
        float smallest = 1e9f;
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint32_t e = first + i * 0x38u, model = rd<uint16_t>(m, e + 0x22u);
            if ((m[(used + i) & 0x01FFFFFFu] & 0x80u) != 0 || (m[(e + 0x1Cu) & 0x01FFFFFFu] & 0x81u) != 0x81u || model >= 20000u)
                continue;
            const uint32_t info = rd<uint32_t>(m, kModels + 4u * model), box = validPtr(info) ? rd<uint32_t>(m, info + 0x14u) : 0u;
            if (!validPtr(box))
                continue;
            const uint32_t matrix = rd<uint32_t>(m, e + 0x14u);
            float at[3], ax, ay; // the place, and where its own y points
            for (uint32_t k = 0; k < 3u; ++k)
                at[k] = rd<float>(m, (validPtr(matrix) ? matrix + 0x30u : e + 4u) + 4u * k);
            if (validPtr(matrix))
                ax = rd<float>(m, matrix + 0x10u), ay = rd<float>(m, matrix + 0x14u);
            else
                ax = -std::sin(rd<float>(m, e + 0x10u)), ay = std::cos(rd<float>(m, e + 0x10u));
            float low[3], high[3];
            for (uint32_t k = 0; k < 3u; ++k)
                low[k] = rd<float>(m, box + 4u * k), high[k] = rd<float>(m, box + 0xCu + 4u * k);
            const float sx = high[0] - low[0], sy = high[1] - low[1], sz = high[2] - low[2];
            if (!(sz > 3.5f) || !(std::max(sx, sy) < 70.0f)) // no ground, no road, no whole block
                continue;
            const auto within = [&](const float *p, float more, bool height) {
                const float dx = p[0] - at[0], dy = p[1] - at[1], ly = dx * ax + dy * ay, lx = dx * ay - dy * ax;
                return lx > low[0] - more && lx < high[0] + more && ly > low[1] - more && ly < high[1] + more &&
                       (!height || (p[2] > at[2] + low[2] - more && p[2] < at[2] + high[2] + more));
            };
            const float hit[3] = {b.x, b.y, b.z};
            if (!within(hit, 1.5f, true) || within(cj, 1.0f, false))
                continue;
            if (const float size = sx * sy * sz; size < smallest)
                smallest = size, best = e;
        }
        if (best == 0)
            return false;
        const auto hide = [&](uint32_t e, float px, float py) {
            uint8_t &flags = m[(e + 0x1Cu) & 0x01FFFFFFu];
            x.fallen.push_back({e, rd<uint16_t>(m, e + 0x22u), flags, px, py});
            flags &= static_cast<uint8_t>(~0x81u);
        };
        const uint32_t far = rd<uint32_t>(m, best + 0x30u);
        if (logging())
            std::fprintf(stderr, "[mods] down comes model %u, %.0f cubic metres (far version %08x)\n", rd<uint16_t>(m, best + 0x22u), smallest, far);
        hide(best, b.x, b.y);
        if (validPtr(far) && far >= first && (far - first) % 0x38u == 0 && (far - first) / 0x38u < count)
            hide(far, b.x, b.y);
        return true;
    }
}

// The rows this file adds to the lists of gta_sa_mods.inc. True = it was one of ours.
inline bool choose(const uint8_t *m, gta_sa_mods::detail::State &s, int what, int price)
{
    using namespace detail;
    switch (what)
    {
    case 10:
        useCan(m, s, price);
        return true;
    case 11:
        s_drinks.fetch_add(3, std::memory_order_relaxed);
        pay(s, price);
        note("Three drinks are in your pockets");
        return true;
    case 14:
    {
        More &x = more();
        x.heavy = switches().handling && !x.heavy;
        note(x.heavy ? "This session: heavy handling, as in GTA 4" : "The game's own handling again", 3.0);
        return true;
    }
    case 13:
        if (!switches().bets)
            note("No bets");
        else
            findFighters(m, s, more());
        return true;
    case 20: case 21: case 22: case 23: case 24: case 25: // the list of bets
    {
        More &x = more();
        x.backed = what & 1, x.stake = price;
        x.betUntil = seconds() + 75.0, x.nextPush = seconds() + 6.0, x.nextLook = seconds() + 1.0;
        pay(s, price);
        push(s, x, true);
        closeShop(s);
        note("The bet stands. Keep out of it!");
        return true;
    }
    default:
        return false;
    }
}
// A list was closed without a choice.
inline void closed(gta_sa_mods::detail::State &s)
{
    detail::More &x = detail::more();
    if (x.fighter[0] != 0 && x.stake == 0)
        detail::endBet(s, x, nullptr);
}
inline bool inHouse() { return detail::more().inside >= 0; }
// Before the save page opens: marks on the radar go into the file, and nobody would ever take them away again.
inline void tidy(gta_sa_mods::detail::State &s)
{
    using namespace detail;
    if (!cleanSaves())
        return;
    More &x = more();
    if (x.fighter[0] != 0)
    {
        if (x.stake > 0)
            money(s, x.stake);
        endBet(s, x, nullptr);
    }
    for (int i = 0; i < 2; ++i)
    {
        if (x.blips[i] != 0)
            add(s, [blip = static_cast<uint32_t>(x.blips[i])](Code &c) { c.op(0x0164).i32(blip); });
        x.blips[i] = 0, x.marked[i] = -1;
    }
    if (s.thief != 0)
        gta_sa_mods::detail::letGo(s, "The thief is gone");
    if (s.stop >= 0)
        gta_sa_mods::detail::endJob(s, "Too late, the pizza is cold");
}
// Every frame. A saved game keeps all marks on a place (018A), and nobody would ever take ours off the radar again. So while the
// save page is open ours look unused, the way the save itself (0x898270) treats marks on people, and afterwards they are back.
inline void hideMarks(uint8_t *m, const gta_sa_mods::detail::State &s)
{
    using namespace detail;
    More &x = more();
    const bool open = rd<uint8_t>(m, kSavePage) != 0 && cleanSaves();
    const int32_t ours[3] = {x.blips[0], x.blips[1], s.blip};
    for (int i = 0; i < 3; ++i)
    {
        const bool hide = open && ours[i] != 0 && useMark(m, ours[i], false);
        if (hide)
            x.hidden[i] = ours[i];
        const bool back = !open && x.hidden[i] != 0 && useMark(m, x.hidden[i], true);
        if (!open)
            x.hidden[i] = 0;
        if ((hide || back) && logging())
            std::fprintf(stderr, "[mods] radar mark %x %s\n", static_cast<uint32_t>(ours[i]), hide ? "not for the saved game" : "back");
    }
}
// Marks that an older version left in a saved game. They are on places where no script of the game puts one: its numbers were searched.
inline std::vector<uint32_t> oldMarks(const uint8_t *m)
{
    using namespace detail;
    std::vector<uint32_t> found;
    for (uint32_t i = 0; cleanSaves() && i < kMarkCount; ++i)
    {
        const uint32_t mark = kMarks + i * kMarkSize;
        if ((rd<uint8_t>(m, mark + 0x25u) & 2u) == 0 || (rd<uint8_t>(m, mark + 0x26u) >> 2 & 15u) != 4u)
            continue;
        const float x = rd<float>(m, mark + 8u), y = rd<float>(m, mark + 12u);
        const auto here = [x, y](const float (&place)[3]) { return place[0] == x && place[1] == y; };
        if (std::any_of(std::begin(kStations), std::end(kStations), here) || std::any_of(std::begin(kStops), std::end(kStops), here) ||
            (x == 1970.0f && y == -1200.0f)) // a pizza place of the first version
            found.push_back(static_cast<uint32_t>(rd<uint16_t>(m, mark + 0x14u)) << 16 | i);
    }
    return found;
}
inline void reset(uint8_t *m) // another game was loaded: its scripts, blips and effects are not ours. Handling and map are not loaded anew.
{
    detail::More &x = detail::more();
    detail::normalHandling(m, x);
    detail::rebuild(m, x, nullptr);
    const bool heavy = x.heavy;
    x = detail::More{};
    x.heavy = heavy;
}

// Every frame, also in the pause menu (run = false: then nothing of ours may stay in the game's lists).
inline void frame(uint8_t *m, gta_sa_mods::detail::State &s, bool run, double passed, double now)
{
    using namespace detail;
    More &x = more();
    const int keys = s_keys2.exchange(0, std::memory_order_acquire);
    if (switches().signals)
        lights(m, s, x, keys, run, now);
    else
        x.signal = 0, x.beams = false;
    if (!run)
        return;
    const uint32_t v = vehicleOf(m), handle = v != 0 ? handleOf(m, v) : 0u;
    if (v != 0 && handle != 0)
    {
        if (x.satSince == 0 || handle != x.vehicle)
            x.satSince = now, x.signal = 0, x.beams = false;
        x.vehicle = handle;
        const int model = rd<uint16_t>(m, v + 0x22u);
        gta_sa_mouselook::s_onTwoWheels = isMotorcycle(model) || model == 481 || model == 509 || model == 510;
        x.outSince = 0;
        if (switches().fuel)
            burn(m, s, x, v, handle, passed, now);
    }
    else
    {
        if (x.outSince == 0)
            x.outSince = now;
        x.satSince = 0;
        s_fuel.store(-1.0f, std::memory_order_relaxed);
    }
    handling(m, x, v);
    if (!x.fallen.empty())
    {
        float at[3];
        if (onMission(m))
            rebuild(m, x, nullptr);
        else if (position(m, at))
            rebuild(m, x, at);
    }
    if (switches().boom)
        watchExplosions(m, x);
}
// When nothing else of ours runs and the player has the controls. True = something was queued.
inline bool idle(uint8_t *m, gta_sa_mods::detail::State &s, bool onFoot, double passed, double now)
{
    using namespace detail;
    More &x = more();
    const uint32_t v = vehicleOf(m);
    if (switches().boom && boom(m, s, x, now))
        return true;
    if (switches().houses && houses(m, s, x, static_cast<int32_t>(playerHandle(m)), onFoot, now))
        return true;
    if (watchBet(s, x, now))
        return true;
    if (s.firstPerson && onFoot && now >= x.nextSwim)
    {
        x.nextSwim = now + 0.4;
        const uint32_t ped = playerHandle(m);
        add(s, [ped](Code &c) { c.op(0x0965).i32(ped); }, [](const Results &r) { gta_sa_mouselook::s_swimming = r.yes; });
        return true;
    }
    if (switches().fuel)
    {
        if (station(m, s, x, v, passed, now))
            return true;
        const float fuel = s_fuel.load(std::memory_order_relaxed);
        if (markStations(m, s, x, v != 0 && fuel >= 0.0f && fuel < (x.marked[0] >= 0 ? 0.35f : 0.2f), now))
            return true;
    }
    else if ((x.marked[0] >= 0 || x.marked[1] >= 0) && markStations(m, s, x, false, now)) // switched off: our marks leave the radar
        return true;
    return helmet(m, s, x, switches().helmet ? v : 0u, onFoot, now); // switched off: he only takes it off
}

// Window thread: keys, then what is drawn over the picture.
inline void keys()
{
    using namespace detail;
    int k = 0;
    k |= IsKeyPressed(KEY_COMMA) ? kLeft : 0;
    k |= IsKeyPressed(KEY_PERIOD) ? kRight : 0;
    k |= IsKeyPressed(KEY_B) ? kBeams : 0;
    for (int pad = 0; pad < 4; ++pad)
        if (IsGamepadAvailable(pad) && IsGamepadButtonDown(pad, GAMEPAD_BUTTON_MIDDLE))
        {
            k |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_TRIGGER_1) ? kLeft : 0;
            k |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_TRIGGER_1) ? kRight : 0;
            k |= IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_LEFT) ? kBeams : 0;
        }
    if (k != 0)
        s_keys2.fetch_or(k, std::memory_order_release);
}
inline void draw(float x, float y, float w, float h)
{
    using namespace detail;
    const float fuel = s_fuel.load(std::memory_order_relaxed);
    const bool gauge = fuel >= 0.0f && switches().fuel;
    const int on = s_signalOn.load(std::memory_order_relaxed);
    if (!s_playing.load(std::memory_order_relaxed) || (!gauge && on == 0))
        return;
    // Right beside the radar: a small upright bar, F at the top and E at the bottom; the arrows of the turn signals above it.
    const float unit = h / 448.0f, left = x + (w / h > 1.55f ? 0.168f : 0.222f) * w, bottom = y + 0.945f * h, high = 52.0f * unit, wide = 6.0f * unit;
    const Color colour = fuel > 0.35f ? Color{225, 225, 225, 235} : fuel > 0.2f ? Color{240, 190, 60, 235} : Color{215, 45, 35, 235};
    const bool shown = fuel > 0.1f || std::fmod(GetTime(), 0.7) < 0.45;
    if (gauge)
    {
        DrawRectangleRec(Rectangle{left - 1.5f * unit, bottom - high - 1.5f * unit, wide + 3.0f * unit, high + 3.0f * unit}, Color{0, 0, 0, 215});
        if (shown)
            DrawRectangleRec(Rectangle{left, bottom - high * fuel, wide, high * fuel}, colour);
        for (int i = 1; i < 4; ++i)
            DrawRectangleRec(Rectangle{left, bottom - high * 0.25f * static_cast<float>(i), wide * 0.45f, std::max(1.0f, unit)}, Color{0, 0, 0, 255});
        const int size = static_cast<int>(10.0f * unit);
        const auto letter = [&](const char *t, float ty) {
            DrawText(t, static_cast<int>(left + wide + 4.0f * unit) + 1, static_cast<int>(ty) + 1, size, Color{0, 0, 0, 220});
            DrawText(t, static_cast<int>(left + wide + 4.0f * unit), static_cast<int>(ty), size, Color{225, 225, 225, 235});
        };
        letter("F", bottom - high);
        letter("E", bottom - 8.0f * unit);
    }
    const float ay = bottom - high - 11.0f * unit, ax = left + wide * 0.5f;
    if (on & 1)
        DrawTriangle(Vector2{ax - 11.0f * unit, ay}, Vector2{ax - 3.0f * unit, ay + 5.0f * unit}, Vector2{ax - 3.0f * unit, ay - 5.0f * unit}, Color{60, 210, 70, 240});
    if (on & 2)
        DrawTriangle(Vector2{ax + 11.0f * unit, ay}, Vector2{ax + 3.0f * unit, ay - 5.0f * unit}, Vector2{ax + 3.0f * unit, ay + 5.0f * unit}, Color{60, 210, 70, 240});
}
#endif
} // namespace gta_sa_mods2
