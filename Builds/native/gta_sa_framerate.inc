// GTA San Andreas (SLUS_209.46) at frame rates that are not a divisor of 59.94 or lie above it.
//
//   PS2X_GTA_FPS_CAP=<n>     with a Frame Rate above 30 (gta_sa_pcmenu.inc) the game makes up to n frames a second (0 = as many as the PC can),
//                            whatever the menu says until the player changes it there; unset = the menu's, off = nothing here is on: 60 with the VBlanks, and what the game counts per frame
//                            (walking, engines, jumps ...) runs up to twice as fast as at its own 30.
//   PS2X_GTA_STEP_MS=<ms>    test only, with the above: every frame is that much game time, however long it takes.
//   PS2X_GTA_WHOLE_MS=0      the time step is not made a whole number of ms (see wholeMs).
//
// The PS2 game waits for a VBlank with every picture: 59.94, 29.97, 19.98 ... a second. Here a finished picture is shown at the
// next checkpoint, or when its time has come under a cap. VBlanks go on at 59.94 (sound, IOP, pads, movies). Menus, cutscenes
// and movies run as without this file.
//
// The game measures its frames (CTimer), so its speed does not depend on the frame rate, but for three things mended here:
//   - its clocks count whole ms and drop the rest every frame (16.67 -> 16: 4 % slow at 60, 14 % at 144). The rest is carried
//     over to the next frame.
//   - the time step has a floor of 0.5 (10 ms), so above 100 fps everything ran too fast. The step now comes from the host time
//     of the frame, floor 0.1 (2 ms). A step from whole ms would also shake by 6 to 16 %.
//   - two of its clocks are added up as floats, which lose ms after 4.7 hours of play (2^24 ms).
// The idea to run the game itself at the higher rate with a lower floor and an even step is that of the SA fork of PS2Recomp
// (batinium/gta-sa-ps2-recompiled, docs/SA_PATCHES.md, GPL-3.0); this is written from its description, no code was copied.
//
// Addresses found in our own ELF (v3.00). gp = 0x66B870. The Display menu's Frame Rate 30 keeps the game's own way.

#include "runtime/ee_checkpoint_hold.h"
#include "runtime/ee_frame_pace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>

extern uint32_t g_ps2xCondPatchMask; // ps2_runtime.cpp, [patches].conditional

namespace gta_sa_framerate
{
namespace detail
{
    using GuestFn = PS2Runtime::RecompiledFunction;

    constexpr uint32_t kGp = 0x0066B870u;
    // Flip queue of RenderWare: SkyDma list 0x34D1B8 sets kFlipPending when it reaches the end of a frame, the VSync handler
    // 0x34D728 (INTC 2, a0 = cause) shows the frame once kVBlanksSinceFlip has come to kVBlanksPerFlip.
    constexpr uint32_t kRunQueue = 0x0034D1B8u, kVSync = 0x0034D728u;
    constexpr uint32_t kFlipPending = 0x0066C8FFu, kVBlanksSinceFlip = 0x0066C971u, kVBlanksPerFlip = 0x0066804Cu;
    // CTimer: Update, the clock behind the pointer 0x66C1E8, cycles since the frame began.
    constexpr uint32_t kTimerUpdate = 0x0027B500u, kClock = 0x0027B460u, kSinceFrame = 0x0027B900u;
    constexpr uint32_t kMs = 0x0066C194u, kMsReal = 0x0066C198u, kMsPause = 0x0066C19Cu, kMsPrevious = 0x0066C1A0u;
    constexpr uint32_t kTimeScale = 0x0066C1A8u, kStep = 0x0066C1B0u, kStepReal = 0x0066C1B4u, kFrames = 0x0066C1B8u;
    constexpr uint32_t kUserPause = 0x0066C1BCu, kCodePause = 0x0066C1C0u, kLastClock = 0x0066C1D8u, kCyclesPerMs = 0x0066C1ECu;
    constexpr uint32_t kCutscene = 0x0066C7F8u, kSlowMotion = 0x0066C794u;
    constexpr uint32_t kTimerCause = 0x102u; // a0 of our own calls of the VSync handler

    constexpr double kCyclesPerNs = 0.147456; // the clock counts bus cycles: 0x24000 a ms (set at 0x27B49C)
    constexpr float kLowestStep = 0.1f;
    // The game's own floor. A scene (CUTSCENE overlay) moves its figures by speed * step with speed = way / step, but below 0.5 it takes
    // speed = 2 * way (0x890FB0), so a shorter first frame loses a part of the way: the officer of the opening scenes, who comes from 10 m
    // away in its first 0.1 s, stood 0.16 to 0.37 m too high until its end. SetupCutsceneToStart calls Update twice before it sets kCutscene.
    constexpr float kSceneStep = 0.5f;
    constexpr uint32_t kSceneStart = 0x008905D0u, kSceneStart2 = 0x008905D8u; // where these two calls return to

    GuestFn s_runQueue = nullptr, s_vsync = nullptr, s_update = nullptr, s_clock = nullptr;
    bool s_installed = false;
    bool s_on = false; // this frame runs free (set once per frame)
    int s_cap = 0;
    int64_t s_period = 0, s_nextFlip = 0;
    int64_t s_clockShift = 0; // CTimer's clock minus the EE's (off) or the host's (on)
    bool s_hostClock = false;
    double s_fixedStep = 0.0; // PS2X_GTA_STEP_MS in cycles
    int64_t s_fixedClock = 0;
    int64_t s_carried = 0; // cycles of the last frame that the ms clocks have not counted yet
    uint64_t s_flips = 0u;

    template <typename T>
    T rd(const uint8_t *rdram, uint32_t address)
    {
        T v;
        std::memcpy(&v, rdram + address, sizeof(T));
        return v;
    }
    template <typename T>
    void wr(uint8_t *rdram, uint32_t address, T v)
    {
        std::memcpy(rdram + address, &v, sizeof(T));
    }

    uint64_t reg64(const R5900Context *ctx, int reg) { return static_cast<uint64_t>(_mm_cvtsi128_si64(ctx->r[reg])); }
    void setReg64(R5900Context *ctx, int reg, uint64_t value) { ctx->r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(value)); }

    void finishCall(R5900Context *ctx, uint32_t ra, uint64_t value)
    {
        setReg64(ctx, 2, value);
        ctx->pc = ra;
    }

    bool installPhysics(PS2Runtime &runtime);           // gta_sa_framerate_physics.inc
    void setFrameStep(uint8_t *rdram, float step, float ps2Step);

    // The end of a frame has been reached: show it as soon as its time has come.
    void armFlip()
    {
        if (!ps2x_framepace::timerArmed())
            ps2x_framepace::armTimer(kVSync, kTimerCause, kGp, s_nextFlip);
    }

    void runQueueWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const gta_sa_frontend::CallFrame frame(ctx);
        {
            const ps2x_checkpoint::Hold hold;
            s_runQueue(rdram, ctx, rt);
        }
        if (s_on && frame.returned(ctx) && rdram[kFlipPending] != 0u)
            armFlip();
    }

    void vsyncWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const bool ours = getRegU32(ctx, 4) == kTimerCause;
        if (!ours && !s_on)
        {
            s_vsync(rdram, ctx, rt);
            return;
        }
        const gta_sa_frontend::CallFrame frame(ctx);
        if (!ours || !s_on || rdram[kFlipPending] == 0u)
        {
            if (s_on && rdram[kFlipPending] != 0u)
                armFlip(); // a VBlank, and a frame that was finished before s_on
            finishCall(ctx, frame.ra, 0u);
            return;
        }
        // The time of the next flip first: the handler starts the next frame of the queue, which may be finished already.
        const int64_t now = ps2x_framepace::hostNowNs();
        if (s_period != 0)
            s_nextFlip = now - s_nextFlip > s_period ? now + s_period : s_nextFlip + s_period;
        rdram[kVBlanksSinceFlip] = rdram[kVBlanksPerFlip];
        gta_sa_frontend::setReg32(ctx, 4, 2u);
        {
            const ps2x_checkpoint::Hold hold;
            s_vsync(rdram, ctx, rt);
        }
        ps2x_framepace::present(*rt);
        ++s_flips;
    }

    int64_t hostCycles()
    {
        return static_cast<int64_t>(static_cast<double>(ps2x_framepace::hostNowNs()) * kCyclesPerNs);
    }

    // CTimer's clock: the host's while frames run free, else the EE's. It never jumps when that changes.
    void clockWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const gta_sa_frontend::CallFrame frame(ctx);
        s_clock(rdram, ctx, rt);
        if (!frame.returned(ctx))
            return;
        const int64_t ee = static_cast<int64_t>(reg64(ctx, 2));
        const int64_t host = s_fixedStep != 0.0 ? s_fixedClock : hostCycles();
        if (s_on != s_hostClock)
        {
            s_clockShift += s_hostClock ? host - ee : ee - host;
            s_hostClock = s_on;
        }
        setReg64(ctx, 2, static_cast<uint64_t>((s_hostClock ? host : ee) + s_clockShift));
    }

    void sinceFrameWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const gta_sa_frontend::CallFrame frame(ctx);
        clockWrap(rdram, ctx, rt);
        if (frame.returned(ctx))
            gta_sa_frontend::setReg32(ctx, 2, static_cast<uint32_t>(reg64(ctx, 2) - rd<uint64_t>(rdram, kLastClock)));
    }

    float s_ps2StepNow = 0.0f; // a PS2 frame's step at the time scale of this frame

    // Script timers, the delays of weapons and about 100 other places count int(step / 50 * 1000) ms a frame and drop the rest: 16 of the
    // 16.68 at 60 fps, 4 % slow. So the step is always a whole number of ms, and the rest goes to the next frame.
    float wholeMs(float step)
    {
        static const bool s_off = [] { const char *v = std::getenv("PS2X_GTA_WHOLE_MS"); return v != nullptr && *v == '0'; }();
        static double s_rest = 0.0;
        const double ms = static_cast<double>(step) * 20.0 + s_rest;
        const int whole = static_cast<int>(ms);
        if (s_off || whole < 2)
        {
            s_rest = 0.0;
            return step;
        }
        s_rest = ms - whole;
        float even = static_cast<float>(whole) / 20.0f;
        while (static_cast<int>(even / 50.0f * 1000.0f) < whole || static_cast<int>(even * 20.0f) < whole) // rounded down
            even = std::nextafter(even, 1000.0f);
        return even;
    }

    // CTimer::Update; the time step if it was made here, else 0.
    float updateTimer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const gta_sa_frontend::CallFrame frame(ctx);
        if (s_on)
            s_fixedClock += static_cast<int64_t>(s_fixedStep);
        const int64_t before = rd<int64_t>(rdram, kLastClock);
        const uint32_t msReal = rd<uint32_t>(rdram, kMsReal), msPause = rd<uint32_t>(rdram, kMsPause);
        {
            const ps2x_checkpoint::Hold hold;
            s_update(rdram, ctx, rt);
        }
        const int64_t carried = std::exchange(s_carried, 0);
        const uint32_t cyclesPerMs = rd<uint32_t>(rdram, kCyclesPerMs);
        if (!s_on || !frame.returned(ctx) || cyclesPerMs == 0u)
            return 0.0f;
        const int64_t now = rd<int64_t>(rdram, kLastClock);
        const bool paused = rdram[kUserPause] != 0u || rdram[kCodePause] != 0u;
        const double scale = paused ? 1.0 : static_cast<double>(rd<float>(rdram, kTimeScale));
        const double ms = static_cast<double>(now - before) * scale / cyclesPerMs; // with what the last frame left over
        if (!(ms >= 0.0 && ms < 250.0))
            return 0.0f; // a load: the game cuts it to 300 ms itself
        const uint32_t whole = static_cast<uint32_t>(ms);
        float step = 0.0f;
        wr<uint32_t>(rdram, kMsPause, msPause + whole);
        if (!paused)
        {
            wr<uint32_t>(rdram, kMsReal, msReal + whole);
            wr<uint32_t>(rdram, kMs, rd<uint32_t>(rdram, kMsPrevious) + whole);
            const double own = std::max(0.0, static_cast<double>(now - before - carried)) * scale / cyclesPerMs;
            // The game's own floor of 0.5 is 0.3 of a PS2 frame: a time scale below that does not count, except in its slow motion (0x66C794).
            const float least = rdram[kSlowMotion] != 0u ? 0.0f : 0.3f, timeScale = static_cast<float>(scale), used = std::max(timeScale, least);
            step = static_cast<float>(own / 20.0) * (timeScale > 0.0f ? used / timeScale : 0.0f);
            if (rdram[kSlowMotion] == 0u)
                step = std::max(step, rdram[kCutscene] != 0u || frame.ra == kSceneStart || frame.ra == kSceneStart2 ? kSceneStep : kLowestStep);
            step = wholeMs(step);
            s_ps2StepNow = std::min(used * 5.0f / 3.0f, 3.0f);
            wr<float>(rdram, kStepReal, step);
            wr<float>(rdram, kStep, std::min(step, 3.0f));
        }
        if (scale > 0.01)
            s_carried = static_cast<int64_t>((ms - whole) * cyclesPerMs / scale);
        wr<int64_t>(rdram, kLastClock, now - s_carried);
        return std::min(step, 3.0f);
    }

    void updateWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) 
    {
        const float step = updateTimer(rdram, ctx, rt);
        setFrameStep(rdram, step, s_ps2StepNow);
    }
} // namespace detail
} // namespace gta_sa_framerate

#include "gta_sa_framerate_physics.inc"
#include "gta_sa_diag_traffic.inc" // PS2X_GTA_DIAG_TRAFFIC=1: what the cars of others do near CJ (only reads)

namespace gta_sa_framerate
{
// Whether this frame runs free of the VBlanks (the VSync limit has to be 1 then).
inline bool active() { return detail::s_on; }
// The most frames a second the settings allow; without a cap the display's usual 60 is good enough for a goal.
inline float highestRate() { return gta_sa_pcmenu::g_frameLimiter.load(std::memory_order_relaxed) != 0 ? 30.0f : detail::s_cap > 0 ? static_cast<float>(detail::s_cap) : 60.0f; }

// PS2X_GTA_STEP_TRACE=1: where the player (or the vehicle) is, ten times a game second. For comparing speeds at different caps.
inline void trace(const uint8_t *rdram)
{
    using namespace detail;
    static const bool s_wanted = std::getenv("PS2X_GTA_STEP_TRACE") != nullptr;
    static uint32_t s_nextMs = 0u;
    const uint32_t ms = rd<uint32_t>(rdram, kMs), ped = rd<uint32_t>(rdram, 0x0070A160u);
    if (!s_wanted || !inRam(ped) || (ms < s_nextMs && s_nextMs - ms < 1000u))
        return;
    s_nextMs = ms - ms % 100u + 100u;
    // The first timer of the tour's script, which counts the ms of the time step, against the game's clock above.
    uint32_t script = rd<uint32_t>(rdram, 0x0066BC88u);
    for (int n = 0; n < 96 && inRam(script) && std::memcmp(rdram + script + 8u, "tour", 5) != 0; ++n)
        script = rd<uint32_t>(rdram, script);
    const uint32_t vehicle = (rdram[ped + 0x4A5u] & 1u) != 0u ? rd<uint32_t>(rdram, ped + 0x5CCu) : 0u, entity = inRam(vehicle) ? vehicle : ped;
    const uint32_t matrix = rd<uint32_t>(rdram, entity + 0x14u);
    const Vec at = rd<Vec>(rdram, inRam(matrix) ? matrix + 0x30u : entity + 4u), speed = rd<Vec>(rdram, entity + kMove);
    std::fprintf(stderr, "[gta_sa:trace] ms=%u host=%.4f vehicle=%d at=%.3f,%.3f,%.3f speed=%.5f,%.5f,%.5f step=%.4f rotor=%.5f up=%.3f timer=%d\n", ms,
                 static_cast<double>(ps2x_framepace::hostNowNs()) / 1e9, inRam(vehicle) ? rd<int16_t>(rdram, vehicle + 0x22u) : 0, at.x, at.y, at.z,
                 speed.x, speed.y, speed.z, static_cast<double>(rd<float>(rdram, kStep)),
                 inRam(vehicle) ? static_cast<double>(rd<float>(rdram, vehicle + 0x8A8u)) : 0.0, inRam(vehicle) ? static_cast<double>(rd<float>(rdram, vehicle + 0xA00u)) : 0.0, inRam(script) ? rd<int32_t>(rdram, script + 0xBCu) : -1);
}

// Once per frame (updatePadsWrap).
inline void tick(uint8_t *rdram)
{
    using namespace detail;
    trace(rdram);
    gta_sa_diag_traffic::tick(rdram);
    if (!s_installed)
        return;
    bool newCap = false;
    if (const int cap = gta_sa_pcmenu::g_fpsCap.load(std::memory_order_relaxed); cap >= 0 && cap != s_cap)
    {
        s_cap = cap;
        s_period = cap > 0 ? 1'000'000'000 / cap : 0;
        newCap = true;
    }
    const bool on = gta_sa_pcmenu::g_frameLimiter.load(std::memory_order_relaxed) == 0 && rdram[kCutscene] == 0u && rdram[kUserPause] == 0u && rdram[kCodePause] == 0u && rd<uint32_t>(rdram, kFrames) > 30u;
    if (on != s_on || newCap)
    {
        s_on = on;
        s_nextFlip = 0;
        // The recompiler's patch for five places that take no step below 0.5 (they divide by it): 0.1 instead.
        g_ps2xCondPatchMask = on ? g_ps2xCondPatchMask | 2u : g_ps2xCondPatchMask & ~2u;
        // A frame must not wait for the VBlank whose guest cycles it has used up: guest work counts a quarter.
        ps2x_framepace::setCycleRate(on ? 400u : 0u);
        ps2x_framepace::setWindowRate(!on ? 0 : s_cap > 0 ? s_cap : -1);
    }
    static const bool s_log = std::getenv("PS2X_PERF_LOG") != nullptr;
    static int64_t s_from = 0;
    static uint64_t s_flipsFrom = 0u;
    static uint32_t s_msFrom = 0u;
    const int64_t now = ps2x_framepace::hostNowNs();
    if (s_log && now - s_from >= 5'000'000'000)
    {
        const double seconds = static_cast<double>(now - s_from) / 1e9;
        const uint32_t ms = rd<uint32_t>(rdram, kMsReal);
        if (s_from != 0 && s_on)
            std::fprintf(stderr, "[gta_sa:framerate] frames=%.1f/s game_time=%.4f step=%.4f\n", static_cast<double>(s_flips - s_flipsFrom) / seconds,
                         static_cast<double>(ms - s_msFrom) / 1000.0 / seconds, static_cast<double>(rd<float>(rdram, kStepReal)));
        s_from = now;
        s_flipsFrom = s_flips;
        s_msFrom = ms;
    }
}

inline void apply(PS2Runtime &runtime)
{
    using namespace detail;
    const char *cap = std::getenv("PS2X_GTA_FPS_CAP");
    if (cap == nullptr || *cap == '\0')
        cap = "60";
    if (*cap < '0' || *cap > '9')
        return;
    s_cap = std::clamp(std::atoi(cap), 0, 500);
    s_period = s_cap > 0 ? 1'000'000'000 / s_cap : 0;
    if (const char *ms = std::getenv("PS2X_GTA_STEP_MS"))
        s_fixedStep = std::clamp(std::atof(ms), 0.0, 100.0) * 1e6 * kCyclesPerNs;
    const struct
    {
        uint32_t pc;
        GuestFn *original;
        GuestFn wrap;
    } hooks[] = {{kRunQueue, &s_runQueue, &runQueueWrap}, {kVSync, &s_vsync, &vsyncWrap}, {kTimerUpdate, &s_update, &updateWrap}, {kClock, &s_clock, &clockWrap}};
    for (const auto &h : hooks)
        if (!runtime.hasFunction(h.pc))
        {
            std::fprintf(stderr, "[gta_sa:framerate] no function at 0x%x: PS2X_GTA_FPS_CAP is off\n", h.pc);
            return;
        }
    bool ok = true;
    for (const auto &h : hooks)
    {
        *h.original = runtime.lookupFunction(h.pc);
        ok = runtime.replaceFunction(h.pc, h.wrap) && ok;
    }
    ok = runtime.replaceFunction(kSinceFrame, &sinceFrameWrap) && ok;
    gta_sa_diag_traffic::apply(runtime);
    ok = installPhysics(runtime) && ok;
    s_installed = ok;
    std::fprintf(stderr, "[gta_sa:framerate] %s, cap %d fps (0 = none)\n", ok ? "on" : "FAILED to hook", s_cap);
}
} // namespace gta_sa_framerate
