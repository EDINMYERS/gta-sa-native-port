// Included by gta_sa_framerate.inc: what the game counts per frame instead of per time.
//
// The PS2 game makes 30 frames a second at best, a time step of 5/3 (kPs2Step; 1 = 20 ms). Most of its code multiplies by the
// step, but some places take a fixed share or amount per frame. With shorter frames these ran too fast (or the like), and
// each gets here what belongs to step / kPs2Step of a PS2 frame. With a step of 5/3 or more nothing changes.
//
// Which places these are is known from the SA fork of PS2Recomp (batinium/gta-sa-ps2-recompiled, docs/SA_PATCHES.md, GPL-3.0),
// from its descriptions only; no code was copied. Each place was looked up by its instructions in our ELF (v3.00).
//
// PS2X_GTA_STEP_FIXES=0: none of it. PS2X_GTA_STEP_FIXES=<names with commas>: only these (names in kFixes; "stillold" is "still" as it was
// until 28 December 2026, for comparing only).

namespace gta_sa_framerate
{
namespace detail
{
    constexpr float kPs2Step = 5.0f / 3.0f;
    constexpr float kGravity = 0.008f; // speed per step
    float s_ps2Step = kPs2Step;        // a PS2 frame's step now: less in slow motion
    bool s_short = false;              // this frame is shorter than the PS2's
    bool s_ps2Frame = true;            // one frame out of each s_ps2Step of game time
    float s_step = kPs2Step, s_share = 1.0f; // of this frame, and it as a share of a PS2 frame
    double s_time = 0.0;                     // game time in steps
    double s_ps2Frames = 0.0;                // and in PS2 frames
    uint32_t s_frame = 0u;
    float s_spinKeep = 1.0f;

    // CPhysical / CVehicle / CPed fields.
    constexpr uint32_t kMove = 0x44u, kTurn = 0x50u, kMass = 0x8Cu, kAirResistance = 0x98u, kQuietFrames = 0xB8u, kTypeStatus = 0x36u;

    bool inRam(uint32_t address, uint32_t bytes = 0x1000u) { return address != 0u && address < PS2_RAM_SIZE - bytes; }
    // For what a caller hands over by address: the game thread's stack lies in the last 4 KB, which inRam() turns down.
    bool valueInRam(uint32_t address) { return inRam(address, 0x20u); }

    struct Vec
    {
        float x, y, z;
        bool zero() const { return x == 0.0f && y == 0.0f && z == 0.0f; }
        float largest() const { return std::max({std::fabs(x), std::fabs(y), std::fabs(z)}); }
    };

    // Runs a guest function whole; false when it left early (it then goes on later, without its wrapper).
    bool runWhole(GuestFn fn, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const gta_sa_frontend::CallFrame frame(ctx);
        const ps2x_checkpoint::Hold hold;
        fn(rdram, ctx, rt);
        return frame.returned(ctx);
    }

    // Guest floats with another value for one call.
    template <size_t N>
    struct Scaled
    {
        uint8_t *rdram;
        std::array<uint32_t, N> address;
        std::array<float, N> before;
        Scaled(uint8_t *ram, const std::array<uint32_t, N> &addresses, float factor) : rdram(ram), address(addresses)
        {
            for (size_t i = 0; i < N; ++i)
            {
                before[i] = rd<float>(rdram, address[i]);
                wr<float>(rdram, address[i], before[i] * factor);
            }
        }
        ~Scaled()
        {
            for (size_t i = 0; i < N; ++i)
                wr<float>(rdram, address[i], before[i]);
        }
    };

    enum Fix : uint32_t
    {
        kWalk = 1u << 0, kSwim = 1u << 1, kEngine = 1u << 2, kJump = 1u << 3, kBoat = 1u << 4, kSpin = 1u << 5, kDamper = 1u << 6,
        kStill = 1u << 7, kRoll = 1u << 8, kBurnout = 1u << 9, kReverse = 1u << 10, kAimWalk = 1u << 11, kSky = 1u << 12, kIdleCam = 1u << 13,
        kFly = 1u << 14, kLanding = 1u << 15, kHud = 1u << 16, kEngineSound = 1u << 17, kDoors = 1u << 18, kScripts = 1u << 19, kRotor = 1u << 20,
        kStillOld = 1u << 21, kHorn = 1u << 22, kTraffic = 1u << 23,
    };
    constexpr struct
    {
        const char *name;
        uint32_t fix;
    } kFixes[] = {{"walk", kWalk}, {"swim", kSwim}, {"engine", kEngine}, {"jump", kJump}, {"boat", kBoat}, {"spin", kSpin}, {"damper", kDamper},
                  {"still", kStill}, {"roll", kRoll}, {"burnout", kBurnout}, {"reverse", kReverse}, {"aimwalk", kAimWalk}, {"sky", kSky}, {"idlecam", kIdleCam},
                  {"fly", kFly}, {"landing", kLanding}, {"hud", kHud}, {"enginesound", kEngineSound}, {"doors", kDoors}, {"scripts", kScripts}, {"rotor", kRotor},
                  {"horn", kHorn}, {"traffic", kTraffic},
                  {"stillold", kStill | kStillOld}};
    uint32_t s_fixes = ~static_cast<uint32_t>(kStillOld);
    bool fixOn(Fix fix) { return s_short && (s_fixes & fix) != 0u; }

    // ---- Standing still: the end of CAutomobile::ProcessControl and CBike::ProcessControl stops a vehicle without gas once its speed
    // is below 0.005 on each axis. One frame's gravity is less than that above 80 fps, so a hopping bike hung in the air at the top.
    // The limit has to be 0.005 of a PS2 frame's. The speed that was stopped is taken from the last ApplyMoveForce or ApplyTurnForce; on the
    // wheels that is the tyres', after gravity and springs. A bike without a wheel on the ground gets none after gravity: it got back the
    // speed from before it, each frame, and a fallen motorcycle rose for ever. For such a bike (free) every force is noted. The game does
    // not stop a car without a wheel on the ground.
    struct
    {
        uint32_t vehicle = 0u; // the one whose control runs, or 0
        Vec move{};
        float turnZ = 0.0f;
        bool givenBack = false, bike = false, free = false;
    } s_last;
    void noteSpeed(const uint8_t *rdram, uint32_t physical)
    {
        if (physical == 0u || physical != s_last.vehicle)
            return;
        s_last.move = rd<Vec>(rdram, physical + kMove);
        s_last.turnZ = rd<float>(rdram, physical + kTurn + 8u);
    }
    // Undoes that stop, and no other: it leaves the turn speed on two axes, and takes no speed of 0.005 or more.
    void giveBack(uint8_t *rdram, uint32_t physical)
    {
        if (physical == 0u || physical != s_last.vehicle)
            return;
        const Vec turn = rd<Vec>(rdram, physical + kTurn);
        const float size = s_last.move.largest();
        if (!rd<Vec>(rdram, physical + kMove).zero() || turn.z != 0.0f || (turn.x == 0.0f && turn.y == 0.0f) || !(size >= 0.005f * s_share) ||
            (size >= 0.005f && s_last.free) || rdram[physical + kQuietFrames] >= 10u)
            return;
        wr<Vec>(rdram, physical + kMove, s_last.move);
        wr<float>(rdram, physical + kTurn + 8u, s_last.turnZ);
        s_last.givenBack = true;
    }
    // Before a force: the ones that balance a bike come after the stop.
    void beforeForce(uint8_t *rdram, uint32_t physical)
    {
        if (s_last.free)
            giveBack(rdram, physical);
    }

    // Abandoned or a wreck: only these come to rest for good.
    bool isLeft(const uint8_t *rdram, uint32_t vehicle)
    {
        const uint32_t status = rdram[vehicle + kTypeStatus] >> 3;
        return status == 4u || status == 5u;
    }
    // PS2X_GTA_STEP_LIFT=<speed>, for tests: a vehicle the player has left gets this speed upwards, once, after 3 s.
    void liftLeft(uint8_t *rdram, uint32_t vehicle)
    {
        static const float s_lift = []() { const char *e = std::getenv("PS2X_GTA_STEP_LIFT"); return e != nullptr ? static_cast<float>(std::atof(e)) : 0.0f; }();
        static uint32_t s_vehicle = 0u;
        static double s_since = 0.0;
        if (s_lift == 0.0f)
            return;
        if (!isLeft(rdram, vehicle))
        {
            if (vehicle == s_vehicle || (rdram[vehicle + kTypeStatus] >> 3) == 0u) // 0: the player's
            {
                s_vehicle = vehicle;
                s_since = s_time;
            }
        }
        else if (vehicle == s_vehicle && s_time - s_since >= 150.0)
        {
            s_vehicle = 0u;
            wr<float>(rdram, vehicle + kMove + 8u, s_lift);
            wr<float>(rdram, vehicle + kTurn, rd<float>(rdram, vehicle + kTurn) + 0.001f); // one that has rested does not turn at all
            rdram[vehicle + kQuietFrames] = 0u;
            std::fprintf(stderr, "[steps] left vehicle %x lifted with %.5f\n", vehicle, static_cast<double>(s_lift));
        }
    }
    // PS2X_GTA_STEP_TRACE=3: the left vehicles that move, twice a second each, and once more when they rest.
    void traceLeft(const uint8_t *rdram, uint32_t vehicle, bool givenBack)
    {
        static const bool s_trace = []() { const char *e = std::getenv("PS2X_GTA_STEP_TRACE"); return e != nullptr && *e == '3'; }();
        if (!s_trace || !isLeft(rdram, vehicle))
            return;
        struct Left
        {
            uint32_t givenBack = 0u; // frames in a row
            double next = 0.0;
            bool moves = false;
        };
        static std::unordered_map<uint32_t, Left> s_left; // by vehicle
        Left &left = s_left[vehicle];
        left.givenBack = givenBack ? left.givenBack + 1u : 0u;
        const Vec speed = rd<Vec>(rdram, vehicle + kMove);
        const bool moves = rdram[vehicle + kQuietFrames] < 10u && !speed.zero();
        if (s_time < left.next || (!moves && !left.moves))
            return;
        left.next = s_time + 25.0;
        left.moves = moves;
        const uint32_t matrix = rd<uint32_t>(rdram, vehicle + 0x14u);
        std::fprintf(stderr, "[steps] left vehicle %x z %.3f speed z %.5f given back %u%s\n", vehicle,
                     static_cast<double>(rd<float>(rdram, inRam(matrix) ? matrix + 0x38u : vehicle + 0xCu)), static_cast<double>(speed.z), left.givenBack,
                     moves ? "" : " at rest");
    }

    // The horn of a driver who has to wait sounds for 45 frames (+0x51C; the control of a vehicle takes one off, or two), then pauses for 150 to 277
    // calls of 0x157050 (+0x521), which is called each frame while he waits. All of it once per PS2 frame. The player's own horn is written anew
    // each frame as 1 or 0: not touched.
    void keepHorn(uint8_t *rdram, uint32_t vehicle, int32_t before)
    {
        const int32_t after = rd<int32_t>(rdram, vehicle + 0x51Cu);
        if (fixOn(kHorn) && !s_ps2Frame && before > 2 && after < before && before - after <= 2)
            wr<int32_t>(rdram, vehicle + 0x51Cu, before);
    }
    GuestFn s_waitingHorn = nullptr;
    void waitingHornWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (fixOn(kHorn) && !s_ps2Frame)
            finishCall(ctx, getRegU32(ctx, 31), 0u); // no caller uses a result
        else
            s_waitingHorn(rdram, ctx, rt);
    }

    // ---- New cars on the road: while there are fewer than 30, the generator (0x1C0510) tries to add one twice a frame (0x1C0630, 0x1C0638).
    // Two tries per PS2 frame; the filling of the streets after a black screen (0x1C0600) stays as it is.
    GuestFn s_newCar = nullptr;
    void newCarWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t back = getRegU32(ctx, 31);
        static float s_tries = 0.0f;
        if (fixOn(kTraffic) && (back == 0x001C0638u || back == 0x001C0640u))
        {
            if (back == 0x001C0638u)
                s_tries = std::min(s_tries + 2.0f * s_share, 2.0f);
            if (s_tries < 0.999f)
            {
                finishCall(ctx, back, 0u); // the generator uses no result
                return;
            }
            s_tries -= 1.0f;
        }
        s_newCar(rdram, ctx, rt);
    }

    void vehicleControl(GuestFn original, bool bike, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t vehicle = getRegU32(ctx, 4);
        if (!inRam(vehicle))
        {
            original(rdram, ctx, rt);
            return;
        }
        liftLeft(rdram, vehicle);
        const int32_t horn = rd<int32_t>(rdram, vehicle + 0x51Cu);
        if (!fixOn(kStill))
        {
            original(rdram, ctx, rt);
            keepHorn(rdram, vehicle, horn);
            traceLeft(rdram, vehicle, false);
            return;
        }
        const auto outer = s_last;
        s_last.vehicle = vehicle;
        s_last.givenBack = s_last.free = false;
        s_last.bike = bike;
        noteSpeed(rdram, vehicle);
        const uint8_t quietBefore = rdram[vehicle + kQuietFrames];
        if (runWhole(original, rdram, ctx, rt))
        {
            giveBack(rdram, vehicle);
            keepHorn(rdram, vehicle, horn);
            // After 11 quiet frames in a row an empty car is held as it is: 11 PS2 frames.
            uint8_t &quiet = rdram[vehicle + kQuietFrames];
            if (!s_ps2Frame && quiet == quietBefore + 1u)
                quiet = quietBefore;
        }
        traceLeft(rdram, vehicle, s_last.givenBack);
        s_last = outer;
    }

    GuestFn s_carControl = nullptr, s_bikeControl = nullptr;
    void carControlWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) { vehicleControl(s_carControl, false, rdram, ctx, rt); }
    void bikeControlWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) { vehicleControl(s_bikeControl, true, rdram, ctx, rt); }

    // ---- CPhysical::ApplyForce(this, force, point, turn): springs, dampers and others. Only noted.
    GuestFn s_force = nullptr;
    void forceWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t physical = getRegU32(ctx, 4);
        beforeForce(rdram, physical);
        s_force(rdram, ctx, rt);
        if (s_last.free)
            noteSpeed(rdram, physical);
    }

    // ---- CPhysical::ApplyMoveForce(this, force): force / mass goes to the speed at once. By the caller:
    GuestFn s_moveForce = nullptr;
    void moveForceWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t physical = getRegU32(ctx, 4), force = getRegU32(ctx, 5);
        beforeForce(rdram, physical);
        if (s_short && inRam(physical) && valueInRam(force))
        {
            Vec f = rd<Vec>(rdram, force);
            const float mass = rd<float>(rdram, physical + kMass);
            bool changed = false;
            switch (getRegU32(ctx, 31) - 8u)
            {
            case 0x4C70D4u: // the jump of a ped
            case 0x3DD364u: // the hop of a bicycle
                // Speed first, then position: a frame of step s takes off s * g / 2 more than time does, so short frames jump higher.
                if (fixOn(kJump) && f.z > 0.0f)
                {
                    f.z -= mass * kGravity * (s_ps2Step - s_step) * 0.5f;
                    changed = true;
                }
                break;
            case 0x171F14u: // the lift of a planing boat: the force has the step in it twice; the game's own limit stays
                if (fixOn(kBoat) && valueInRam(getRegU32(ctx, 19)))
                {
                    const float size = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
                    const float limit = 0.008f * rd<float>(rdram, getRegU32(ctx, 19) + 0x14u) * mass * s_step;
                    if (size > 0.0f && limit > size)
                    {
                        const float factor = std::min(1.0f / s_share, limit / size);
                        f = {f.x * factor, f.y * factor, f.z * factor};
                        changed = true;
                    }
                }
                break;
            case 0x15CC88u: // a car on its side pushes itself back over
                if (fixOn(kStill))
                {
                    f = {f.x * s_share, f.y * s_share, f.z * s_share};
                    changed = true;
                }
                break;
            default:
                break;
            }
            if (changed)
                wr<Vec>(rdram, force, f);
        }
        s_moveForce(rdram, ctx, rt);
        noteSpeed(rdram, physical);
    }

    // ---- CPhysical::ApplyTurnForce(this, force, point)
    GuestFn s_turnForce = nullptr;
    void turnForceWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t physical = getRegU32(ctx, 4), caller = getRegU32(ctx, 31) - 8u;
        beforeForce(rdram, physical);
        // 0x15CEB4: a car that turns on the spot in a burnout; 0x15CC10: the other half of the push back over.
        const bool perFrame = inRam(physical) && ((caller == 0x15CEB4u && fixOn(kBurnout)) || (caller == 0x15CC10u && fixOn(kStill)));
        if (!perFrame)
            s_turnForce(rdram, ctx, rt);
        else
        {
            const Vec before = rd<Vec>(rdram, physical + kTurn);
            if (runWhole(s_turnForce, rdram, ctx, rt))
            {
                const Vec after = rd<Vec>(rdram, physical + kTurn);
                wr<Vec>(rdram, physical + kTurn, Vec{before.x + (after.x - before.x) * s_share, before.y + (after.y - before.y) * s_share,
                                                     before.z + (after.z - before.z) * s_share});
            }
        }
        noteSpeed(rdram, physical);
    }

    // ---- CPhysical::ApplyAirResistance: the turn speed loses 1 % a frame (vehicles, and all with little air resistance).
    GuestFn s_airResistance = nullptr;
    void airResistanceWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t physical = getRegU32(ctx, 4);
        const bool perFrame = fixOn(kSpin) && inRam(physical) &&
                              (rd<float>(rdram, physical + kAirResistance) <= 0.1f || (rdram[physical + kTypeStatus] & 7u) == 2u);
        if (!perFrame)
            s_airResistance(rdram, ctx, rt);
        else if (runWhole(s_airResistance, rdram, ctx, rt))
        {
            const Vec turn = rd<Vec>(rdram, physical + kTurn);
            wr<Vec>(rdram, physical + kTurn, Vec{turn.x * s_spinKeep, turn.y * s_spinKeep, turn.z * s_spinKeep});
        }
        if (physical != 0u && physical == s_last.vehicle && s_last.bike && !fixOn(kStillOld))
        {
            s_last.free = true;
            for (uint32_t i = 0u; i < 4u; ++i)
                if (rd<float>(rdram, physical + 0x760u + 4u * i) < 1.0f) // this wheel touches the ground (0x326CFC)
                    s_last.free = false;
            if (s_last.free)
                noteSpeed(rdram, physical); // gravity came right before this
        }
    }

    // ---- CPhysical::ApplySpringDampening(this, f12 = damping, f13 = spring length, ...): takes damping * step of the wheel's speed, at
    // most 0.25 a frame, and not more than 0.999 * spring length of impulse a frame.
    GuestFn s_damper = nullptr;
    void damperWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t physical = getRegU32(ctx, 4);
        if (fixOn(kDamper) && inRam(physical))
        {
            const float perDamping = (rdram[physical + 0x40u] & 1u) != 0u ? 2.0f : 1.0f; // the function doubles it for these
            const float ps2Share = std::min(std::fabs(ctx->f[12]) * s_ps2Step * perDamping, 0.25f);
            const float share = 1.0f - std::pow(1.0f - ps2Share, s_share);
            ctx->f[12] = std::copysign(share / (s_step * perDamping), ctx->f[12]);
            ctx->f[13] *= s_share;
        }
        s_damper(rdram, ctx, rt);
    }

    // ---- cTransmission::CalculateDriveAcceleration(this, gas, gear, ?, speed, revs, inertia, ...): the force is lowered by the rise of the
    // revs since the last frame, through a filter that keeps 0.85 a frame.
    struct Revs
    {
        std::array<std::pair<double, float>, 32> last{}; // game time, revs; as a ring
        uint32_t next = 0u;
        double used = 0.0;
    };
    GuestFn s_drive = nullptr;
    void driveCorrected(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt);
    // PS2X_GTA_STEP_TRACE=2: the drive force of the player's vehicle, per step.
    void driveWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        static const bool s_trace = []() { const char *e = std::getenv("PS2X_GTA_STEP_TRACE"); return e && e[0] == '2'; }();
        const uint32_t gear = getRegU32(ctx, 6), speed = getRegU32(ctx, 8), revs = getRegU32(ctx, 9), inertia = getRegU32(ctx, 10), gas = getRegU32(ctx, 5), wheels = getRegU32(ctx, 11) & 0xFFu, caller = getRegU32(ctx, 31) - 8u;
        const float revsBefore = s_trace && valueInRam(revs) ? rd<float>(rdram, revs) : 0.0f;
        driveCorrected(rdram, ctx, rt);
        if (!s_trace || !valueInRam(revs) || !valueInRam(speed) || !valueInRam(inertia) || !valueInRam(gear) || !valueInRam(gas))
            return;
        const uint32_t ped = rd<uint32_t>(rdram, 0x0070A160u), vehicle = inRam(ped) ? rd<uint32_t>(rdram, ped + 0x5CCu) : 0u;
        if (vehicle != 0u && revs - vehicle < 0xC00u)
            std::fprintf(stderr, "[drive] t=%.2f c=%x gear=%u gas=%.2f v=%.4f revs=%.4f>%.4f keep=%.4f wheels=%u step=%.3f force/step=%.6f\n", s_time, caller, rdram[gear],
                         static_cast<double>(rd<float>(rdram, gas)), static_cast<double>(rd<float>(rdram, speed)), static_cast<double>(revsBefore),
                         static_cast<double>(rd<float>(rdram, revs)), static_cast<double>(rd<float>(rdram, inertia)), wheels, static_cast<double>(s_step),
                         static_cast<double>(ctx->f[0] / s_step));
    }
    void driveCorrected(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t transmission = getRegU32(ctx, 4), gas = getRegU32(ctx, 5), gear = getRegU32(ctx, 6), speed = getRegU32(ctx, 8);
        const uint32_t revs = getRegU32(ctx, 9), inertia = getRegU32(ctx, 10), caller = getRegU32(ctx, 31) - 8u;
        const uint32_t kind = getRegU32(ctx, 29); // the ninth argument, on the stack
        const bool freeWheels = (getRegU32(ctx, 11) & 0xFFu) == 0u; // no wheel on the ground: the revs just rise with the gas
        if (!s_short || !inRam(transmission) || !valueInRam(gas) || !valueInRam(speed))
        {
            s_drive(rdram, ctx, rt);
            return;
        }
        const bool engine = fixOn(kEngine) && valueInRam(revs) && valueInRam(inertia) && valueInRam(gear) && valueInRam(kind) && !freeWheels;
        const float filterBefore = engine ? rd<float>(rdram, inertia) : 0.0f;
        const float gasNow = rd<float>(rdram, gas), speedNow = rd<float>(rdram, speed);
        const uint8_t gearBefore = engine ? rdram[gear] : 0u, weightKind = engine ? rdram[kind] : 0u;
        if (!runWhole(s_drive, rdram, ctx, rt))
            return;
        if (engine && rdram[gear] == gearBefore) // with another gear the function has called itself, without the revs
        {
            static std::unordered_map<uint32_t, Revs> s_revs; // by vehicle
            if (s_revs.size() > 256u)
                std::erase_if(s_revs, [](const auto &r) { return s_time - r.second.used > 500.0; });
            Revs &r = s_revs[revs];
            const float now = rd<float>(rdram, revs), filterAfter = rd<float>(rdram, inertia);
            if (s_time - r.used > 3.0 * s_ps2Step || s_time < r.used)
                r = Revs{};
            // The rise over the last PS2 frame; until there is one, this frame's at its rate.
            float rise = 0.0f;
            bool known = false;
            for (uint32_t back = 1u; back <= r.last.size() && back <= r.next; ++back)
            {
                const auto &then = r.last[(r.next - back) % r.last.size()];
                const double age = s_time - then.first;
                if (age <= 0.0)
                    continue;
                rise = static_cast<float>((now - then.second) * (s_ps2Step / age));
                known = true;
                if (age >= s_ps2Step * 0.999)
                    break;
            }
            r.last[r.next++ % r.last.size()] = {s_time, now};
            r.used = s_time;
            if (known && filterAfter > 0.0f)
            {
                const float weight = rd<float>(rdram, transmission + 0x54u) * (weightKind == 1u ? rd<float>(rdram, 0x665550u) : weightKind == 2u ? rd<float>(rdram, 0x665554u) : 1.0f);
                const float target = std::clamp(1.0f - rise * weight, 0.1f, 1.0f);
                const float keep = std::pow(rd<float>(rdram, 0x665544u), s_share); // 0.85
                const float filter = filterBefore * keep + target * (1.0f - keep);
                wr<float>(rdram, inertia, filter);
                ctx->f[0] *= filter / filterAfter;
            }
        }
        // A bike (called from CBike::ProcessControl) that starts to go back: the friction of a free wheel, a fixed amount, took nearly all
        // of a short frame's push, and the first gear never got to the speed at which it changes down.
        if (caller == 0x326E8Cu && gasNow < 0.0f && speedNow < 0.01f && fixOn(kReverse))
            ctx->f[0] /= s_share;
    }

    // ---- CVehicle::ProcessWheel and ProcessBikeWheel(this, forward, right, wheel's speed, ...).
    // Rolling: a free wheel loses a fixed speed a frame (0x68B374 has it, times a constant of the kind of vehicle).
    // Burnout (gas and brake at a standstill): the pull of the tyre goes with the step, the speed it has to take off does not; so the speed
    // of the wheel and the limits it is compared with are taken for the length of the frame.
    constexpr uint32_t kRollingLoss = 0x0068B374u;
    void wheel(GuestFn original, uint32_t burnoutFlag, uint32_t slipSpeed, uint32_t burstSpeed, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t vehicle = getRegU32(ctx, 4), wheelSpeed = getRegU32(ctx, 7);
        if (!s_short || !inRam(vehicle) || !valueInRam(wheelSpeed))
        {
            original(rdram, ctx, rt);
            return;
        }
        const Scaled<1> rolling(rdram, {kRollingLoss}, fixOn(kRoll) ? s_share : 1.0f);
        const float burnout = fixOn(kBurnout) && rd<uint16_t>(rdram, vehicle + burnoutFlag) != 0u ? s_share : 1.0f;
        const Scaled<6> speeds(rdram, {wheelSpeed, wheelSpeed + 4u, wheelSpeed + 8u, 0x00663FCCu, slipSpeed, burstSpeed}, burnout);
        runWhole(original, rdram, ctx, rt);
    }
    GuestFn s_carWheel = nullptr, s_bikeWheel = nullptr;
    void carWheelWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) { wheel(s_carWheel, 0x8C6u, 0x0066401Cu, 0x0066557Cu, rdram, ctx, rt); }
    void bikeWheelWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) { wheel(s_bikeWheel, 0x7F8u, 0x00664008u, 0x0066558Cu, rdram, ctx, rt); }

    // ---- CTaskSimpleSwim::ProcessSwimmingResistance(task, ped): the way the animation moves in a frame is taken for a speed, without
    // a division by the step.
    GuestFn s_swim = nullptr;
    void swimWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t ped = getRegU32(ctx, 5);
        if (!fixOn(kSwim) || !inRam(ped))
        {
            s_swim(rdram, ctx, rt);
            return;
        }
        const Scaled<2> way(rdram, {ped + 0x510u, ped + 0x514u}, 1.0f / s_share);
        runWhole(s_swim, rdram, ctx, rt);
    }

    // ---- Walking while aiming: the task's move command (task +0x14, +0x18) follows the stick by 0.07 * step a frame, and the function that picks
    // the animation takes less than 0.1 for standing and sets it back to 0. A short frame never got to 0.1.
    GuestFn s_gunMove = nullptr, s_gunAnim = nullptr;
    uint32_t s_risingTask = 0u;
    float commandSize(const uint8_t *rdram, uint32_t v) { return std::fabs(rd<float>(rdram, v)) + std::fabs(rd<float>(rdram, v + 4u)); }
    void gunMoveWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t task = getRegU32(ctx, 4), stick = getRegU32(ctx, 5);
        const bool on = fixOn(kAimWalk) && inRam(task) && valueInRam(stick);
        const float before = on ? commandSize(rdram, task + 0x14u) : 0.0f;
        const float limit = rd<float>(rdram, 0x00663CCCu);
        const bool pushed = on && commandSize(rdram, stick) >= limit;
        s_gunMove(rdram, ctx, rt);
        s_risingTask = pushed && commandSize(rdram, task + 0x14u) > before && commandSize(rdram, task + 0x14u) < limit ? task : 0u;
    }
    void gunAnimWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t task = getRegU32(ctx, 4), ped = getRegU32(ctx, 5);
        if (!fixOn(kAimWalk) || !inRam(task) || !inRam(ped) || std::exchange(s_risingTask, 0u) != task || (rdram[ped + 0x4A7u] & 4u) != 0u)
        {
            s_gunAnim(rdram, ctx, rt);
            return;
        }
        const uint64_t command = rd<uint64_t>(rdram, task + 0x14u);
        if (runWhole(s_gunAnim, rdram, ctx, rt) && rd<uint64_t>(rdram, task + 0x14u) == 0u)
            wr<uint64_t>(rdram, task + 0x14u, command);
    }

    // ---- The sky: CClouds::Update turns the low clouds by an angle a frame and the others by 18 units a frame besides what the wind does;
    // CClouds::Render gives each star a new brightness (rand()) a frame.
    constexpr uint32_t kCloudAngle = 0x0066C74Cu, kCloudTurn = 0x0066C750u, kWind = 0x0066C4E4u;
    GuestFn s_clouds = nullptr, s_rand = nullptr;
    uint32_t s_starsDrawn = 0u;
    void cloudsWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        s_starsDrawn = 0u;
        const float angle = rd<float>(rdram, kCloudAngle);
        const uint32_t turn = rd<uint32_t>(rdram, kCloudTurn);
        if (!runWhole(s_clouds, rdram, ctx, rt) || !fixOn(kSky))
            return;
        static double s_rest = 0.0;
        const double units = 18.0 * s_share + 30.0 * rd<float>(rdram, kWind) * s_step + s_rest;
        const double whole = std::floor(units);
        s_rest = units - whole;
        wr<float>(rdram, kCloudAngle, angle + (rd<float>(rdram, kCloudAngle) - angle) * s_share);
        wr<uint32_t>(rdram, kCloudTurn, turn + static_cast<uint32_t>(static_cast<int64_t>(whole)));
    }
    void randWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        s_rand(rdram, ctx, rt);
        // A driver with bit 7 of +0x435 sounds his horn when a random number and his seed (+0x20) differ by 173: one chance in 256 per PS2 frame.
        if (ra == 0x1BC194u && ctx->pc == ra && fixOn(kHorn) && !s_ps2Frame)
        {
            const uint32_t vehicle = getRegU32(ctx, 16);
            if (inRam(vehicle))
                gta_sa_frontend::setReg32(ctx, 2, rd<uint16_t>(rdram, vehicle + 0x20u));
            return;
        }
        if ((ra != 0x2ECE24u && ra != 0x2ECF68u) || ctx->pc != ra)
            return;
        static std::array<uint32_t, 16> s_stars{};
        uint32_t &kept = s_stars[s_starsDrawn++ % s_stars.size()];
        if (fixOn(kSky) && !s_ps2Frame && kept != 0u)
            gta_sa_frontend::setReg32(ctx, 2, kept);
        else
            kept = getRegU32(ctx, 2);
    }

    // ---- The idle camera waits 90 s * 30 frames without a button (object +0x94) and shakes by a random push per frame.
    GuestFn s_idleWait = nullptr, s_handShake = nullptr;
    void idleWaitWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t camera = getRegU32(ctx, 4);
        const bool on = fixOn(kIdleCam) && !s_ps2Frame && inRam(camera);
        const uint32_t before = on ? rd<uint32_t>(rdram, camera + 0x94u) : 0u;
        if (runWhole(s_idleWait, rdram, ctx, rt) && on && rd<uint32_t>(rdram, camera + 0x94u) == before + 1u)
            wr<uint32_t>(rdram, camera + 0x94u, before);
    }
    void handShakeWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        if (ra == 0x207250u && fixOn(kIdleCam) && !s_ps2Frame) // the idle camera's call; the others count time themselves
        {
            finishCall(ctx, ra, 0u);
            return;
        }
        s_handShake(rdram, ctx, rt);
    }

    // Once per frame, when the step is known (updateWrap); step 0: frames run as on the PS2. ps2Step: what a PS2 frame's step would be now.
    void setFrameStep(uint8_t *rdram, float step, float ps2Step)
    {
        static float s_since = 0.0f; // in PS2 frames
        s_short = step > 0.0f && step < ps2Step * 0.995f;
        s_ps2Step = s_short ? ps2Step : kPs2Step;
        s_step = s_short ? step : s_ps2Step;
        s_share = s_step / s_ps2Step;
        s_spinKeep = std::pow(0.99f, s_share - 1.0f);
        s_time += step > 0.0f ? step : kPs2Step;
        s_ps2Frames += s_share;
        ++s_frame;
        s_since += s_share;
        s_ps2Frame = s_since >= 0.999f;
        if (s_ps2Frame)
            s_since = std::fmod(s_since, 0.999f);
        // CPed::UpdatePedAnimMovement (0x193210) halves the speed when the step is below 0.5 instead of dividing by the step. The game has a
        // switch for that at 0x66C1C4, which nothing else reads.
        rdram[0x66C1C4u] = fixOn(kWalk) ? 1u : 0u;
    }

    // ---- Planes and helicopters (CVehicle::FlyingControl). The lift works against the fall speed, and that holds one frame's gravity more
    // than the forces have taken back: here as much as a PS2 frame's. The damping of the turn speed with drag is
    // (H ^ step / (1 + D * w * w)) ^ step: H counts the step twice, so one of them has to stay the PS2 frame's.
    GuestFn s_flying = nullptr, s_pow = nullptr;
    void flyingWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t fallSpeed = getRegU32(ctx, 4) + kMove + 8u;
        if (!fixOn(kFly) || !valueInRam(fallSpeed))
        {
            s_flying(rdram, ctx, rt);
            return;
        }
        const float gravity = kGravity * (s_ps2Step - s_step);
        wr<float>(rdram, fallSpeed, rd<float>(rdram, fallSpeed) - gravity);
        runWhole(s_flying, rdram, ctx, rt);
        wr<float>(rdram, fallSpeed, rd<float>(rdram, fallSpeed) + gravity);
    }

    void powWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t caller = getRegU32(ctx, 31) - 8u;
        if ((caller == 0x16FBA4u || caller == 0x16FC24u || caller == 0x16FCA4u) && fixOn(kFly))
        {
            const uint32_t vehicle = getRegU32(ctx, 19), handling = inRam(vehicle) ? rd<uint32_t>(rdram, vehicle + 0x390u) : 0u;
            const float keep = inRam(handling) ? rd<float>(rdram, handling + 0x40u + (caller - 0x16FBA4u) / 0x20u) : 0.0f;
            if (keep > 0.0f)
                ctx->f[12] *= std::pow(keep, s_ps2Step - s_step);
        }
        s_pow(rdram, ctx, rt);
    }

    // ---- The flight part of a helicopter's control: its rotor (vehicle +0x8A8) comes up to 0.22 by 0.001 a frame, the two toy ones (models 465,
    // 501) by 0.003, and lifts from 0.15 on. The function gets the speed lowered by what it adds too much. Slowing down goes with the step.
    GuestFn s_heliFlight = nullptr;
    void heliFlightWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t vehicle = getRegU32(ctx, 4);
        if (fixOn(kRotor) && inRam(vehicle))
        {
            const float speed = rd<float>(rdram, vehicle + 0x8A8u);
            const uint32_t status = rdram[vehicle + kTypeStatus] >> 3;
            const int16_t model = rd<int16_t>(rdram, vehicle + 0x22u);
            if (speed < 0.22f && (rdram[vehicle + 0x41u] & 1u) == 0u && (status == 0u || status == 3u || status == 8u)) // its own conditions
                wr<float>(rdram, vehicle + 0x8A8u, speed - (model == 465 || model == 501 ? 0.003f : 0.001f) * (1.0f - s_share));
        }
        s_heliFlight(rdram, ctx, rt);
    }

    // ---- Hard landings: a wheel pushed in by more than 0.1 m in one frame (CAutomobile's collisions) makes a contact, and that takes 0.4 of
    // the speed a frame (the soft contact of CPhysical, wheel contacts only).
    GuestFn s_carCollision = nullptr, s_softContact = nullptr;
    void carCollisionWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (!fixOn(kLanding))
        {
            s_carCollision(rdram, ctx, rt);
            return;
        }
        const Scaled<1> rise(rdram, {0x006654D8u}, s_share);
        runWhole(s_carCollision, rdram, ctx, rt);
    }
    void softContactWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const float taken = rd<float>(rdram, 0x00666970u);
        if (!fixOn(kLanding) || !(taken > 0.0f && taken < 1.0f))
        {
            s_softContact(rdram, ctx, rt);
            return;
        }
        const Scaled<1> share(rdram, {0x00666970u}, (1.0f - std::pow(1.0f - taken, s_share)) / taken);
        runWhole(s_softContact, rdram, ctx, rt);
    }

    // ---- HUD parts that flash with the frame counter (& 4, & 8): they see the count of PS2 frames.
    constexpr std::array<uint32_t, 6> kFlashing{0x002A98F0u, 0x002A9A50u, 0x002A9B70u, 0x002AA3E0u, 0x002AC870u, 0x002ADA70u};
    std::array<GuestFn, kFlashing.size()> s_flashing{};
    template <size_t N>
    void flashingWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (!fixOn(kHud))
        {
            s_flashing[N](rdram, ctx, rt);
            return;
        }
        const uint32_t frames = rd<uint32_t>(rdram, kFrames);
        wr<uint32_t>(rdram, kFrames, static_cast<uint32_t>(static_cast<uint64_t>(s_ps2Frames)));
        runWhole(s_flashing[N], rdram, ctx, rt);
        wr<uint32_t>(rdram, kFrames, frames);
    }

    // ---- The engine sound of cars and bikes (0 = others', 1 = the player's) is chosen per frame: it counts frames after a gear change and
    // compares with the speed of the last frame (vehicle + 0x90C). It runs once per PS2 frame, with the speed of its last run.
    std::array<GuestFn, 2> s_engineSound{};
    template <size_t N>
    void engineSoundWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t params = getRegU32(ctx, 5), vehicle = valueInRam(params) ? rd<uint32_t>(rdram, params + 0x10u) : 0u;
        if (!inRam(vehicle))
        {
            s_engineSound[N](rdram, ctx, rt);
            return;
        }
        struct Run
        {
            uint32_t vehicle = 0u;
            float speed = 0.0f;
            double frame = 0.0;
        };
        static std::array<Run, 32> s_runs{};
        static size_t s_next = 0u;
        Run *run = nullptr;
        for (Run &r : s_runs)
            if (r.vehicle == vehicle && s_ps2Frames - r.frame < 3.0)
                run = &r;
        if (fixOn(kEngineSound))
        {
            if (run != nullptr && !s_ps2Frame)
            {
                finishCall(ctx, getRegU32(ctx, 31), 0u); // the caller uses no result
                return;
            }
            if (run != nullptr)
                wr<float>(rdram, vehicle + 0x90Cu, run->speed); // the caller stores this frame's speed afterwards
        }
        if (run == nullptr)
            run = &s_runs[s_next++ % s_runs.size()];
        *run = Run{vehicle, rd<float>(rdram, params + 0x1Cu), s_ps2Frames};
        s_engineSound[N](rdram, ctx, rt);
    }

    // ---- Scripts. Doors, gates and lifts: the commands ROTATE_OBJECT (034D) and SLIDE_OBJECT (034E) move by their speed per call.
    // What a script counts per pass of a loop with WAIT 0: fuel, noise, fades, things it moves itself. The commands that add to, subtract
    // from, multiply or divide a variable (0008-0017, 0058-0077) all fetch the variable's address first and then the amount: as a
    // parameter (CollectParameters 0x1F7830 puts it at 0x6FEB10) or as the address of a second variable (0x1F8360). There the amount is
    // changed, if this place counts frames: the same script ran it in the frame before, once, and since then only such commands have changed
    // the variable.
    // So steps of a mission, events, loops and values worked out anew each time stay as they are.
    // Fractions get the share of the frame, whole numbers all of it in one frame per PS2 frame.
    constexpr uint32_t kScriptParams = 0x006FEB10u;
    struct ScriptPlace
    {
        uint32_t frame = 0u, runs = 0u;
        uint64_t when = 0u;
    };
    struct ScriptVariable
    {
        double after = 0.0;     // as the last of these commands left it
        uint64_t otherwise = 0u; // when it was last found to have another value than that
    };
    enum class Sum { Add, Subtract, Multiply, Divide };

    // The amount to use instead, for one run of the place.
    double scriptAmount(uint32_t script, uint32_t at, uint32_t variableAt, Sum sum, bool whole, double variable, double amount)
    {
        static std::unordered_map<uint64_t, ScriptPlace> s_places;
        static std::unordered_map<uint32_t, ScriptVariable> s_variables;
        static uint64_t s_now = 0u;
        if (s_places.size() > 4096u)
            std::erase_if(s_places, [](const auto &p) { return s_frame - p.second.frame > 1u; });
        if (s_variables.size() > 4096u)
            s_variables.clear(); // the next run of each place is taken whole
        ++s_now;
        ScriptPlace &p = s_places[static_cast<uint64_t>(script) << 32 | at];
        const auto [found, unknown] = s_variables.try_emplace(variableAt);
        ScriptVariable &v = found->second;
        if (unknown || std::fabs(variable - v.after) > (whole ? 0.0 : 1e-5 * std::max(1.0, std::fabs(variable))))
            v.otherwise = s_now;
        const bool again = p.runs != 0u && p.frame == s_frame;
        if (!again && s_frame - p.frame == 1u && p.runs == 1u && v.otherwise < p.when)
        {
            const bool scale = sum == Sum::Multiply || sum == Sum::Divide;
            if (whole)
                amount = s_ps2Frame ? amount : scale ? 1.0 : 0.0;
            else if (!scale)
                amount *= s_share;
            else if (amount > 0.0)
                amount = std::pow(amount, static_cast<double>(s_share));
        }
        p.runs = again ? p.runs + 1u : 1u;
        p.frame = s_frame;
        p.when = ++s_now;
        v.after = sum == Sum::Add ? variable + amount : sum == Sum::Subtract ? variable - amount : sum == Sum::Multiply ? variable * amount : amount != 0.0 ? variable / amount : 0.0;
        if (whole)
            v.after = std::trunc(v.after);
        return amount;
    }

    // Is this call the one that fetches the amount for a command above? Even numbers: whole.
    bool scriptSum(uint32_t caller, bool parameter, Sum &sum, bool &whole)
    {
        // 0008-0017: four of each kind
        constexpr std::array<uint32_t, 16> kParameter{0x1FB120u, 0x1FB158u, 0x1FB190u, 0x1FB1C8u, 0x1FB200u, 0x1FB238u, 0x1FB270u, 0x1FB2A8u,
                                                      0x1FB2E0u, 0x1FB318u, 0x1FB350u, 0x1FB388u, 0x1FB3C0u, 0x1FB400u, 0x1FB440u, 0x1FB480u};
        // 0058-0077: eight of each kind
        constexpr std::array<uint32_t, 32> kVariable{0x1FC270u, 0x1FC2A0u, 0x1FC2D0u, 0x1FC300u, 0x1FC330u, 0x1FC360u, 0x1FC390u, 0x1FC3C0u,
                                                     0x1FC3F0u, 0x1FC420u, 0x1FC450u, 0x1FC480u, 0x1FC530u, 0x1FC560u, 0x1FC590u, 0x1FC5C0u,
                                                     0x1FC5F0u, 0x1FC620u, 0x1FC650u, 0x1FC680u, 0x1FC6B0u, 0x1FC6E0u, 0x1FC710u, 0x1FC740u,
                                                     0x1FC770u, 0x1FC7B0u, 0x1FC7E8u, 0x1FC828u, 0x1FC860u, 0x1FC8A0u, 0x1FC8D8u, 0x1FC918u};
        const uint32_t *from = parameter ? kParameter.data() : kVariable.data(), *to = from + (parameter ? kParameter.size() : kVariable.size());
        const uint32_t *found = std::lower_bound(from, to, caller);
        if (found == to || *found != caller)
            return false;
        const uint32_t i = static_cast<uint32_t>(found - from);
        sum = static_cast<Sum>(i / (parameter ? 4u : 8u));
        whole = (i & 1u) == 0u;
        return true;
    }

    // Writes the amount to use to 0x6FEB10, where these commands leave nothing that is needed.
    bool scriptSumAmount(uint8_t *rdram, uint32_t script, uint32_t at, uint32_t variableAt, uint32_t amountAt, Sum sum, bool whole)
    {
        if (!inRam(variableAt, 4u) || !inRam(amountAt, 4u) || (variableAt & 3u) != 0u || (amountAt & 3u) != 0u)
            return false;
        if (whole)
        {
            const double now = scriptAmount(script, at, variableAt, sum, true, rd<int32_t>(rdram, variableAt), rd<int32_t>(rdram, amountAt));
            wr<int32_t>(rdram, kScriptParams, static_cast<int32_t>(now));
        }
        else
        {
            const float amount = rd<float>(rdram, amountAt);
            const double now = scriptAmount(script, at, variableAt, sum, false, rd<float>(rdram, variableAt), amount);
            wr<float>(rdram, kScriptParams, now == static_cast<double>(amount) ? amount : static_cast<float>(now));
        }
        return true;
    }

    GuestFn s_collect = nullptr, s_variable = nullptr;
    void collectWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t caller = getRegU32(ctx, 31) - 8u;
        const bool door = caller == 0x3113C0u || caller == 0x311C38u;
        Sum sum{};
        bool whole = false;
        if (!s_short || (door ? !fixOn(kDoors) : !fixOn(kScripts) || caller > 0x1FB480u || !scriptSum(caller, true, sum, whole)))
        {
            s_collect(rdram, ctx, rt);
            return;
        }
        const uint32_t script = getRegU32(ctx, 4), variable = getRegU32(ctx, 16), at = inRam(script) ? rd<uint32_t>(rdram, script + 0x14u) : 0u;
        if (!runWhole(s_collect, rdram, ctx, rt))
            return;
        if (!door)
        {
            scriptSumAmount(rdram, script, at, variable, kScriptParams, sum, whole);
            return;
        }
        const uint32_t first = caller == 0x3113C0u ? kScriptParams + 8u : kScriptParams + 16u, count = caller == 0x3113C0u ? 1u : 3u;
        for (uint32_t i = 0u; i < count; ++i)
            wr<float>(rdram, first + 4u * i, rd<float>(rdram, first + 4u * i) * s_share);
    }

    void variableWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t caller = getRegU32(ctx, 31) - 8u;
        Sum sum{};
        bool whole = false;
        if (!fixOn(kScripts) || caller < 0x1FC270u || caller > 0x1FC918u || !scriptSum(caller, false, sum, whole))
        {
            s_variable(rdram, ctx, rt);
            return;
        }
        // The first address is in s0 (0058-0063) or s1 (0064-0077).
        const uint32_t script = getRegU32(ctx, 4), variable = getRegU32(ctx, caller < 0x1FC520u ? 16 : 17), at = inRam(script) ? rd<uint32_t>(rdram, script + 0x14u) : 0u;
        if (runWhole(s_variable, rdram, ctx, rt) && scriptSumAmount(rdram, script, at, variable, getRegU32(ctx, 2), sum, whole))
            gta_sa_frontend::setReg32(ctx, 2, kScriptParams);
    }

    bool installPhysics(PS2Runtime &runtime)
    {
        if (const char *names = std::getenv("PS2X_GTA_STEP_FIXES"))
        {
            s_fixes = 0u;
            for (const auto &f : kFixes)
                if (("," + std::string(names) + ",").find(std::string(",") + f.name + ",") != std::string::npos)
                    s_fixes |= f.fix;
        }
        const struct
        {
            uint32_t pc;
            GuestFn *original;
            GuestFn wrap;
        } hooks[] = {
            {0x0014A960u, &s_carControl, &carControlWrap}, {0x00325390u, &s_bikeControl, &bikeControlWrap}, {0x0024C5E0u, &s_moveForce, &moveForceWrap},
            {0x0024C6B0u, &s_turnForce, &turnForceWrap}, {0x0024C820u, &s_force, &forceWrap}, {0x0024DD90u, &s_airResistance, &airResistanceWrap},
            {0x00257680u, &s_damper, &damperWrap},
            {0x00166730u, &s_drive, &driveWrap}, {0x00169010u, &s_carWheel, &carWheelWrap}, {0x00169940u, &s_bikeWheel, &bikeWheelWrap},
            {0x00469DD0u, &s_swim, &swimWrap}, {0x00405B80u, &s_gunMove, &gunMoveWrap}, {0x00406770u, &s_gunAnim, &gunAnimWrap},
            {0x002EC260u, &s_clouds, &cloudsWrap}, {0x00550948u, &s_rand, &randWrap}, {0x00207BF0u, &s_idleWait, &idleWaitWrap},
            {0x00228230u, &s_handShake, &handShakeWrap},
            {0x0016C9F0u, &s_flying, &flyingWrap}, {0x0053BA68u, &s_pow, &powWrap}, {0x002FC790u, &s_heliFlight, &heliFlightWrap}, {0x00154790u, &s_carCollision, &carCollisionWrap},
            {0x002544B0u, &s_softContact, &softContactWrap}, {kFlashing[0], &s_flashing[0], &flashingWrap<0>}, {kFlashing[1], &s_flashing[1], &flashingWrap<1>},
            {kFlashing[2], &s_flashing[2], &flashingWrap<2>}, {kFlashing[3], &s_flashing[3], &flashingWrap<3>}, {kFlashing[4], &s_flashing[4], &flashingWrap<4>},
            {kFlashing[5], &s_flashing[5], &flashingWrap<5>}, {0x00570B20u, &s_engineSound[0], &engineSoundWrap<0>},
            {0x00570E80u, &s_engineSound[1], &engineSoundWrap<1>}, {0x001F7830u, &s_collect, &collectWrap}, {0x001F8360u, &s_variable, &variableWrap},
            {0x00157050u, &s_waitingHorn, &waitingHornWrap}, {0x001C0690u, &s_newCar, &newCarWrap}};
        bool ok = true;
        for (const auto &h : hooks)
        {
            if (!runtime.hasFunction(h.pc))
            {
                std::fprintf(stderr, "[gta_sa:framerate] no function at 0x%x\n", h.pc);
                ok = false;
                continue;
            }
            *h.original = runtime.lookupFunction(h.pc);
            ok = runtime.replaceFunction(h.pc, h.wrap) && ok;
        }
        return ok;
    }
} // namespace detail
} // namespace gta_sa_framerate
