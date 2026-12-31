#include "runtime/ee_scheduler.h"
#include "runtime/ee_catchup_gate.h"
#include "runtime/ee_frame_pace.h"
#include "runtime/ee_checkpoint_hold.h"
#include "../ee_time_batch.h"

#include "ps2_log.h"
#include "ps2_runtime_macros.h"
#include "../ps2_vif1_async.h"
#include "ps2x/iop/counted_log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#endif
#ifdef _WIN32
// Declared here instead of including <windows.h> (its macros collide with kernel names).
extern "C" __declspec(dllimport) int __stdcall QueryThreadCycleTime(void *threadHandle, unsigned long long *cycleTime);
extern "C" __declspec(dllimport) void *__stdcall GetCurrentThread(void);
#endif

// Defined in ps2_runtime.cpp: guest-unwind flag used by PS2Runtime::dispatchGuestBranch().
namespace ps2x_unwind
{
    void clear() noexcept;
    void request() noexcept;
    bool active() noexcept;
}

// EE-thread profiler (PS2X_EE_PROFILE=1). Every 5 s of host time the EE executor prints where its
// wall time went ([perf:ee]), how often each interrupt cause was raised ([perf:intc] raised), and
// the calls/s and host time of each guest handler entry ([perf:intc] h=...). ps2_runtime.cpp adds
// the memory-mapped I/O, scratchpad, VU and GIF buckets through the same functions; the block below
// is repeated there verbatim (no header may change). Disabled, every hook is one predictable branch.
namespace ps2x_eeprof
{
    constexpr uint32_t kGuest = 0u;    // scheduler-level guest calls (includes everything nested below)
    constexpr uint32_t kIoWrite = 1u;  // stores to I/O, GS privileged and VU memory (DMA kicks run here)
    constexpr uint32_t kIoRead = 2u;   // loads from the same ranges (register polling)
    constexpr uint32_t kSpr = 3u;      // scratchpad loads and stores (sampled 1 in 16, scaled)
    constexpr uint32_t kVu1 = 4u;      // VU1 MSCAL/MSCNT, inside kIoWrite (includes XGKICK into GS)
    constexpr uint32_t kVu0 = 5u;      // VU0 micro mode (VCALLMS)
    constexpr uint32_t kGif = 6u;      // GIF arbiter packets into the GS frontend, inside kIoWrite
    constexpr uint32_t kIop = 7u;      // IOP catch-up run on the EE thread
    constexpr uint32_t kIdle = 8u;     // no runnable thread, waiting for the next deadline or event
    constexpr uint32_t kPace = 9u;     // cycle deadline reached, waiting for its host deadline
    constexpr uint32_t kDmaKick = 10u; // stores to a DMAC channel CHCR (the synchronous transfer), inside kIoWrite
    constexpr uint32_t kBucketCount = 11u;
    bool enabled() noexcept;
    uint64_t nowNs() noexcept;
    void addNs(uint32_t bucket, uint64_t ns, uint64_t count) noexcept;
    uint64_t threadCycles() noexcept;
    uint64_t tsc() noexcept;
    void addIoCpu(uint64_t tscTicks, uint64_t threadCycleTicks) noexcept;
    void countLookup() noexcept;
}

namespace ps2x_eeprof
{
    namespace
    {
        bool readFlag(const char *name)
        {
            const char *value = std::getenv(name);
            return value != nullptr && value[0] != '\0' && value[0] != '0';
        }

        const bool g_enabled = readFlag("PS2X_EE_PROFILE");
        // PS2X_VSYNC_CATCHUP=1: a VBlank whose host deadline is more than one period overdue fires
        // even though the guest has not executed the matching EE cycles; the EE clock (timers,
        // IOP, CTimer) jumps forward to it. Off by default: it trades cycle determinism for a
        // guest clock that never runs slower than real time.
        // EeScheduler::setVsyncCatchup flips it at run time (GTA SA turns it on for its movies).
        std::atomic<bool> g_vsyncCatchup{readFlag("PS2X_VSYNC_CATCHUP")};
        // ps2x_catchup::setGate. Set and read on the EE thread; atomic like the switch above, in case a setter is not.
        std::atomic<ps2x_catchup::Gate> g_catchupGate{nullptr};
        const bool g_noTimeSlice = readFlag("PS2X_EE_NO_TIMESLICE");
        std::atomic<int64_t> g_catchupHostDeadlineNs{std::numeric_limits<int64_t>::max()};

        std::atomic<uint64_t> g_ns[kBucketCount];
        std::atomic<uint64_t> g_count[kBucketCount];
        std::atomic<uint64_t> g_ioTsc{0u};
        std::atomic<uint64_t> g_ioThreadCycles{0u};
        std::atomic<uint64_t> g_lookups{0u};

        // Executor-only state (no atomics needed).
        uint64_t g_schedDispatches = 0u;
        uint64_t g_checkpointsTaken = 0u;
        uint64_t g_contextSwitches = 0u;
        uint64_t g_preemptions = 0u;
        uint64_t g_sliceExpiries = 0u;
        uint64_t g_vblanks = 0u;
        uint64_t g_vblankLagNs = 0u;
        uint64_t g_vblankMaxLagNs = 0u;
        uint64_t g_vblankLate = 0u;
        uint64_t g_catchups = 0u;
        uint64_t g_catchupCycles = 0u;
        std::array<uint64_t, 32> g_intcRaised{};
        std::array<uint64_t, 32> g_dmacRaised{};
        uint64_t g_irqMasked = 0u;

        struct HandlerStats
        {
            uint64_t calls = 0u;
            uint64_t ns = 0u;
            uint64_t maxNs = 0u;
        };
        struct OpenInvocation
        {
            uint64_t key = 0u;
            uint64_t startNs = 0u;
        };
        std::unordered_map<uint64_t, HandlerStats> g_handlers;
        std::unordered_map<uint64_t, OpenInvocation> g_open;

        uint64_t g_windowStartNs = 0u;
        uint64_t g_windowStartTsc = 0u;
        uint64_t g_windowStartThreadCycles = 0u;
        uint64_t g_windowStartVsync = 0u;
        uint64_t g_windowStartCycle = 0u;
        uint32_t g_windowStartFrameCounter = 0u;
        uint32_t g_reportCountdown = 0u;
        const uint32_t g_frameCounterAddress = []() -> uint32_t
        {
            const char *value = std::getenv("PS2X_EE_PROFILE_FRAMECOUNTER");
            return value ? static_cast<uint32_t>(std::strtoul(value, nullptr, 0)) : 0u;
        }();

        uint32_t readGuestWord(const uint8_t *rdram, uint32_t address)
        {
            const uint32_t physical = address & 0x1FFFFFFFu;
            if (!rdram || address == 0u || physical > PS2_RAM_SIZE - sizeof(uint32_t))
                return 0u;
            uint32_t value = 0u;
            std::memcpy(&value, rdram + physical, sizeof(value));
            return value;
        }

        const char *kindName(uint32_t kind)
        {
            switch (static_cast<GuestInvocationKind>(kind))
            {
            case GuestInvocationKind::Interrupt: return "irq";
            case GuestInvocationKind::Alarm: return "alarm";
            case GuestInvocationKind::GsCallback: return "gscb";
            case GuestInvocationKind::RpcCallback: return "rpccb";
            case GuestInvocationKind::SyscallOverride: return "syscall";
            case GuestInvocationKind::ExitHandler: return "exit";
            case GuestInvocationKind::HleCall: return "hle";
            case GuestInvocationKind::SifCommand: return "sifcmd";
            }
            return "?";
        }
    }

    bool enabled() noexcept { return g_enabled; }

    bool vsyncCatchup() noexcept { return g_vsyncCatchup.load(std::memory_order_relaxed); }

    void setVsyncCatchup(bool on) noexcept
    {
        g_vsyncCatchup.store(on, std::memory_order_relaxed);
        // Re-armed by the next VBlankStart scheduleEvent; until then nothing is overdue.
        g_catchupHostDeadlineNs.store(std::numeric_limits<int64_t>::max(), std::memory_order_relaxed);
    }

    // May the EE clock jump to an overdue VBlank now?
    bool catchupAllowed(const uint8_t *rdram) noexcept
    {
        const ps2x_catchup::Gate gate = g_catchupGate.load(std::memory_order_acquire);
        return gate == nullptr || gate(rdram);
    }

    uint64_t nowNs() noexcept
    {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    }

    void addNs(uint32_t bucket, uint64_t ns, uint64_t count) noexcept
    {
        if (bucket >= kBucketCount)
            return;
        g_ns[bucket].fetch_add(ns, std::memory_order_relaxed);
        g_count[bucket].fetch_add(count, std::memory_order_relaxed);
    }

    uint64_t tsc() noexcept
    {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
        return __rdtsc();
#else
        return nowNs();
#endif
    }

    uint64_t threadCycles() noexcept
    {
#ifdef _WIN32
        unsigned long long cycles = 0u;
        QueryThreadCycleTime(GetCurrentThread(), &cycles);
        return cycles;
#else
        return 0u;
#endif
    }

    void addIoCpu(uint64_t tscTicks, uint64_t threadCycleTicks) noexcept
    {
        g_ioTsc.fetch_add(tscTicks, std::memory_order_relaxed);
        g_ioThreadCycles.fetch_add(threadCycleTicks, std::memory_order_relaxed);
    }

    void countLookup() noexcept { g_lookups.fetch_add(1u, std::memory_order_relaxed); }

    void invocationStarted(const GuestInvocation &invocation)
    {
        const uint64_t key = (static_cast<uint64_t>(invocation.kind) << 56u) |
                             (static_cast<uint64_t>(getRegU32(&invocation.context, 4) & 0xFFFFFFu) << 32u) |
                             invocation.context.pc;
        g_open[invocation.sequence] = OpenInvocation{key, nowNs()};
    }

    void invocationFinished(const GuestInvocation &invocation)
    {
        const auto it = g_open.find(invocation.sequence);
        if (it == g_open.end())
            return;
        const uint64_t elapsed = nowNs() - it->second.startNs;
        HandlerStats &stats = g_handlers[it->second.key];
        ++stats.calls;
        stats.ns += elapsed;
        stats.maxNs = std::max(stats.maxNs, elapsed);
        g_open.erase(it);
    }

    void report(uint64_t vsyncTick, uint64_t eeCycle, const uint8_t *rdram, bool force = false)
    {
        if (!force && (++g_reportCountdown & 0xFFu) != 0u)
            return;
        const uint64_t now = nowNs();
        if (g_windowStartNs == 0u)
        {
            g_windowStartNs = now;
            g_windowStartTsc = tsc();
            g_windowStartThreadCycles = threadCycles();
            g_windowStartVsync = vsyncTick;
            g_windowStartCycle = eeCycle;
            g_windowStartFrameCounter = readGuestWord(rdram, g_frameCounterAddress);
            std::fprintf(stderr, "[perf:ee] profiler on: vsync_catchup=%d no_timeslice=%d framecounter=0x%x\n",
                         g_vsyncCatchup ? 1 : 0, g_noTimeSlice ? 1 : 0, g_frameCounterAddress);
            return;
        }
        if (now - g_windowStartNs < 5000000000ull)
            return;

        const double wallNs = static_cast<double>(now - g_windowStartNs);
        const double seconds = wallNs / 1e9;
        const uint64_t tscNow = tsc();
        const uint64_t cyclesNow = threadCycles();
        uint64_t ns[kBucketCount];
        uint64_t counts[kBucketCount];
        for (uint32_t i = 0; i < kBucketCount; ++i)
        {
            ns[i] = g_ns[i].exchange(0u, std::memory_order_relaxed);
            counts[i] = g_count[i].exchange(0u, std::memory_order_relaxed);
        }
        const uint64_t ioTsc = g_ioTsc.exchange(0u, std::memory_order_relaxed);
        const uint64_t ioThreadCycles = g_ioThreadCycles.exchange(0u, std::memory_order_relaxed);
        const uint64_t lookups = g_lookups.exchange(0u, std::memory_order_relaxed);
        auto pct = [wallNs](uint64_t value) { return 100.0 * static_cast<double>(value) / wallNs; };
        auto perSec = [seconds](uint64_t value) { return static_cast<double>(value) / seconds; };
        const uint64_t accounted = ns[kGuest] + ns[kIdle] + ns[kPace];
        const double eeCpu = (tscNow > g_windowStartTsc)
                                 ? 100.0 * static_cast<double>(cyclesNow - g_windowStartThreadCycles) /
                                       static_cast<double>(tscNow - g_windowStartTsc)
                                 : 0.0;
        const double ioCpu = ioTsc ? 100.0 * static_cast<double>(ioThreadCycles) / static_cast<double>(ioTsc) : 0.0;
        const uint32_t frameCounter = readGuestWord(rdram, g_frameCounterAddress);

        std::fprintf(stderr,
                     "[perf:ee] win=%.1fs ee_cpu=%.0f%% guest=%.1f%% io_w=%.1f%%(n/s=%.0f avg_us=%.2f) "
                     "kick=%.1f%%(n/s=%.0f avg_us=%.1f cpu=%.0f%%) "
                     "vu1=%.1f%%(n/s=%.0f avg_us=%.1f) gif=%.1f%%(n/s=%.0f avg_us=%.1f) vu0=%.1f%%(n/s=%.0f) "
                     "io_r=%.1f%%(n/s=%.0f) spr=%.1f%%(n/s=%.0f) iop=%.1f%% idle=%.1f%% pace=%.1f%% sched=%.1f%%\n",
                     seconds, eeCpu, pct(ns[kGuest]),
                     pct(ns[kIoWrite]), perSec(counts[kIoWrite]),
                     counts[kIoWrite] ? static_cast<double>(ns[kIoWrite]) / 1000.0 / static_cast<double>(counts[kIoWrite]) : 0.0,
                     pct(ns[kDmaKick]), perSec(counts[kDmaKick]),
                     counts[kDmaKick] ? static_cast<double>(ns[kDmaKick]) / 1000.0 / static_cast<double>(counts[kDmaKick]) : 0.0,
                     ioCpu,
                     pct(ns[kVu1]), perSec(counts[kVu1]),
                     counts[kVu1] ? static_cast<double>(ns[kVu1]) / 1000.0 / static_cast<double>(counts[kVu1]) : 0.0,
                     pct(ns[kGif]), perSec(counts[kGif]),
                     counts[kGif] ? static_cast<double>(ns[kGif]) / 1000.0 / static_cast<double>(counts[kGif]) : 0.0,
                     pct(ns[kVu0]), perSec(counts[kVu0]),
                     pct(ns[kIoRead]), perSec(counts[kIoRead]),
                     pct(ns[kSpr]), perSec(counts[kSpr]),
                     pct(ns[kIop]), pct(ns[kIdle]), pct(ns[kPace]),
                     wallNs > static_cast<double>(accounted) ? 100.0 - pct(accounted) : 0.0);
        std::fprintf(stderr,
                     "[perf:ee] vsync=+%llu (%.1f/s) ee_mhz=%.1f vblank_lag_ms(avg=%.1f max=%.1f late=%llu) catchup=%llu(+%.1fM cyc) "
                     "game_frames/s=%s%.1f sched_disp/s=%.0f lookups/s=%.0f ckpt/s=%.0f ctxsw/s=%.0f preempt/s=%.0f slice/s=%.0f\n",
                     static_cast<unsigned long long>(vsyncTick - g_windowStartVsync),
                     perSec(vsyncTick - g_windowStartVsync),
                     perSec(eeCycle - g_windowStartCycle) / 1e6,
                     g_vblanks ? static_cast<double>(g_vblankLagNs) / 1e6 / static_cast<double>(g_vblanks) : 0.0,
                     static_cast<double>(g_vblankMaxLagNs) / 1e6,
                     static_cast<unsigned long long>(g_vblankLate),
                     static_cast<unsigned long long>(g_catchups),
                     static_cast<double>(g_catchupCycles) / 1e6,
                     g_frameCounterAddress ? "" : "n/a ",
                     g_frameCounterAddress ? perSec(static_cast<uint32_t>(frameCounter - g_windowStartFrameCounter)) : 0.0,
                     perSec(g_schedDispatches), perSec(lookups), perSec(g_checkpointsTaken),
                     perSec(g_contextSwitches), perSec(g_preemptions), perSec(g_sliceExpiries));

        std::string raised = "[perf:intc] raised/s intc:";
        char buffer[160];
        for (uint32_t cause = 0; cause < 32u; ++cause)
        {
            if (g_intcRaised[cause] != 0u)
            {
                std::snprintf(buffer, sizeof(buffer), " c%u=%.1f", cause, perSec(g_intcRaised[cause]));
                raised += buffer;
            }
        }
        raised += " dmac:";
        for (uint32_t cause = 0; cause < 32u; ++cause)
        {
            if (g_dmacRaised[cause] != 0u)
            {
                std::snprintf(buffer, sizeof(buffer), " c%u=%.1f", cause, perSec(g_dmacRaised[cause]));
                raised += buffer;
            }
        }
        std::snprintf(buffer, sizeof(buffer), " masked=%.1f open_invocations=%zu\n", perSec(g_irqMasked), g_open.size());
        raised += buffer;
        std::fputs(raised.c_str(), stderr);

        std::vector<std::pair<uint64_t, HandlerStats>> handlers(g_handlers.begin(), g_handlers.end());
        std::sort(handlers.begin(), handlers.end(), [](const auto &a, const auto &b) { return a.second.ns > b.second.ns; });
        for (size_t i = 0; i < handlers.size() && i < 8u; ++i)
        {
            const uint64_t key = handlers[i].first;
            const HandlerStats &stats = handlers[i].second;
            std::fprintf(stderr,
                         "[perf:intc] h=0x%x kind=%s a0=%u calls/s=%.1f avg_us=%.1f max_ms=%.2f wall=%.1f%%\n",
                         static_cast<uint32_t>(key & 0xFFFFFFFFu),
                         kindName(static_cast<uint32_t>(key >> 56u)),
                         static_cast<uint32_t>((key >> 32u) & 0xFFFFFFu),
                         perSec(stats.calls),
                         stats.calls ? static_cast<double>(stats.ns) / 1000.0 / static_cast<double>(stats.calls) : 0.0,
                         static_cast<double>(stats.maxNs) / 1e6,
                         pct(stats.ns));
        }

        g_handlers.clear();
        g_intcRaised.fill(0u);
        g_dmacRaised.fill(0u);
        g_irqMasked = 0u;
        g_schedDispatches = g_checkpointsTaken = g_contextSwitches = g_preemptions = g_sliceExpiries = 0u;
        g_vblanks = g_vblankLagNs = g_vblankMaxLagNs = g_vblankLate = g_catchups = g_catchupCycles = 0u;
        g_windowStartNs = now;
        g_windowStartTsc = tscNow;
        g_windowStartThreadCycles = cyclesNow;
        g_windowStartVsync = vsyncTick;
        g_windowStartCycle = eeCycle;
        g_windowStartFrameCounter = frameCounter;
    }

    // RAII timer for one bucket; a no-op unless the profiler is enabled.
    struct Scope
    {
        explicit Scope(uint32_t bucket) noexcept
            : m_bucket(bucket), m_start(g_enabled ? nowNs() : 0u)
        {
        }
        ~Scope()
        {
            if (g_enabled)
                addNs(m_bucket, nowNs() - m_start, 1u);
        }
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

    private:
        uint32_t m_bucket;
        uint64_t m_start;
    };
}

void ps2x_catchup::setGate(Gate gate) noexcept
{
    ps2x_eeprof::g_catchupGate.store(gate, std::memory_order_release);
}

namespace
{
    // ps2x_checkpoint::Hold: how many more checks of the long way (checkpointDueSlow) answer "not due". EE thread only.
    constexpr uint32_t kMaxHeldChecks = 512u;
    uint32_t g_heldChecks = 0u;
}

ps2x_checkpoint::Hold::Hold() noexcept : m_before(g_heldChecks)
{
    EeScheduler::settle(); // held checks are counted, so each takes the long way
    g_heldChecks = kMaxHeldChecks;
}

ps2x_checkpoint::Hold::~Hold()
{
    g_heldChecks = m_before;
}

namespace
{
    // checkpointDue runs at every guest loop back-edge. A function-local static pays MSVC's thread-safe-init check
    // (a TLS read) on each call, so the switches it reads are file-level constants set once at startup.
    // PS2X_CHECKPOINT_STATS=1: every 2^22 checks, print why checkpoints were due.
    const bool g_checkpointStats = std::getenv("PS2X_CHECKPOINT_STATS") != nullptr;
    // PS2X_EE_QUICK_EVENTS=0: processPendingEvents always looks at every queue, with its locks and clock reads.
    const bool g_quickEvents = []()
    {
        const char *e = std::getenv("PS2X_EE_QUICK_EVENTS");
        return !e || e[0] != '0';
    }();
    uint32_t g_quickEventCalls = 0u; // EE thread only
    // PS2X_EE_CYCLE_RATE=<percent> (100..1000, default 100): the PCSX2 "EE Cycle Rate" overclock. Guest work
    // (loop back-edges, dispatches) counts 100/rate of its cycles, so a busy frame reaches the next VBlank's cycle
    // later and is not held to the host clock while it still has work to do. VBlanks stay on real time (catch-up
    // advances the clock in full cycles), so timers, the IOP and audio keep real-time rates.
    const uint32_t g_eeCycleRateSetting = []() -> uint32_t
    {
        const char *e = std::getenv("PS2X_EE_CYCLE_RATE");
        const unsigned long v = e ? std::strtoul(e, nullptr, 10) : 100ul;
        return static_cast<uint32_t>(std::clamp<unsigned long>(v, 100ul, 1000ul));
    }();
    uint32_t g_eeCycleRate = g_eeCycleRateSetting; // EE thread only (ps2x_framepace::setCycleRate)
    bool g_batchingOff = false;                    // PS2X_CHECKPOINT_BATCH=0 or a diagnostic
    // The shift that does the same as cycles * 100 / rate. Other rates: 0xFF, no batches.
    constexpr uint8_t rateShift(uint32_t rate) noexcept
    {
        return rate == 100u ? 0u : rate == 200u ? 1u : rate == 400u ? 2u : rate == 800u ? 3u : 0xFFu;
    }
    uint8_t g_rateShift = rateShift(g_eeCycleRateSetting);
    // The machine this thread runs (EeScheduler::reset). Other threads have none, so their register accesses settle nothing.
    thread_local struct
    {
        const PS2Memory *memory = nullptr;
        EeScheduler *scheduler = nullptr;
    } t_machine;
    bool g_cycleRateChanged = false;

    constexpr uint32_t kVBlankMask = 1u << 2u;
    constexpr uint64_t kFrameTimerTurnCycles = 4096u; // 14 us
    // ps2x_framepace::armTimer. EE thread only.
    struct
    {
        bool armed = false;
        uint32_t pc = 0u, a0 = 0u, gp = 0u;
        int64_t hostNs = 0;
        bool queued = false; // its function waits to be run: no sleep before that
        bool due() const noexcept { return armed && static_cast<int64_t>(ps2x_eeprof::nowNs()) >= hostNs; }
    } g_frameTimer;
    std::atomic<int> g_windowRate{0};

    constexpr int KE_OK = 0;
    constexpr int KE_ERROR = -1;
    constexpr int KE_ILLEGAL_PRIORITY = -403;
    constexpr int KE_ILLEGAL_THID = -406;
    constexpr int KE_UNKNOWN_THID = -407;
    constexpr int KE_UNKNOWN_SEMID = -408;
    constexpr int KE_UNKNOWN_EVFID = -409;
    constexpr int KE_DORMANT = -413;
    constexpr int KE_NOT_DORMANT = -414;
    constexpr int KE_NOT_SUSPEND = -415;
    constexpr int KE_NOT_WAIT = -416;
    constexpr int KE_RELEASE_WAIT = -418;
    constexpr int KE_SEMA_ZERO = -419;
    constexpr int KE_SEMA_OVF = -420;
    constexpr int KE_EVF_COND = -421;
    constexpr int KE_WAIT_DELETE = -425;

    constexpr uint32_t WEF_OR = 0x01u;
    constexpr uint32_t WEF_CLEAR = 0x10u;
    constexpr uint32_t WEF_CLEAR_ALL = 0x20u;
    constexpr auto kVBlankPeriod = std::chrono::microseconds(16667);
    constexpr auto kVBlankDuration = std::chrono::microseconds(500);
    // PS2X_VSYNC_CATCHUP: how late (host time) a VBlank may run before the EE clock jumps to it. It must
    // stay well under a period: VBlanks later than a period are re-anchored to "now", so waiting a whole
    // period before catching up fired every other VBlank only (30 Hz).
    constexpr auto kCatchupSlack = std::chrono::microseconds(1000);
    // PS2X_VBLANK_BACKLOG=<n> (1..30 VBlanks, default 0 = off; needs PS2X_VSYNC_CATCHUP): how many overdue VBlanks are
    // still delivered instead of dropped. Guest time (EE timers, IOP, sound) moves with the VBlanks, so every dropped
    // one is lost time: at 25 VBlanks/s GTA SA runs in slow motion with slow sound, although it measures its frame
    // time and would take larger steps, as it does on the console. The limit keeps one long stall (loading) from being
    // replayed.
    const std::chrono::microseconds kVBlankBacklog = []()
    {
        const char *v = std::getenv("PS2X_VBLANK_BACKLOG");
        const long n = v ? std::strtol(v, nullptr, 10) : 0;
        return kVBlankPeriod * (n < 0 ? 0 : (n > 30 ? 30 : n));
    }();
    constexpr uint64_t kAlarmTickMicroseconds = 64u;
    constexpr uint32_t kDebugPublishDispatchInterval = 4096u;

    constexpr uint64_t microsecondsToEeCycles(uint64_t microseconds)
    {
        return (microseconds * EeScheduler::kEeClockHz + 999999ull) / 1000000ull;
    }

    std::chrono::nanoseconds eeCyclesToHostDuration(uint64_t cycles)
    {
        constexpr uint64_t kNanosecondsPerSecond = 1000000000ull;
        const uint64_t wholeSeconds = cycles / EeScheduler::kEeClockHz;
        const uint64_t remainingCycles = cycles % EeScheduler::kEeClockHz;
        const uint64_t remainingNanoseconds = (remainingCycles * kNanosecondsPerSecond + EeScheduler::kEeClockHz - 1u) / EeScheduler::kEeClockHz;
        return std::chrono::seconds(wholeSeconds) + std::chrono::nanoseconds(remainingNanoseconds);
    }

    constexpr uint64_t kVBlankPeriodCycles = microsecondsToEeCycles(16667u);
    constexpr uint64_t kVBlankDurationCycles = microsecondsToEeCycles(500u);
    constexpr uint64_t kAlarmTickCycles = microsecondsToEeCycles(kAlarmTickMicroseconds);

    template <typename Map>
    int allocatePositiveId(int &nextId, const Map &objects)
    {
        const int first = std::max(1, nextId);
        int candidate = first;
        do
        {
            if (!objects.contains(candidate))
            {
                nextId = (candidate == std::numeric_limits<int>::max()) ? 1 : candidate + 1;
                return candidate;
            }
            candidate = (candidate == std::numeric_limits<int>::max()) ? 1 : candidate + 1;
        } while (candidate != first);
        return 0;
    }
}

EeScheduler::EeScheduler(PS2Runtime &runtime)
    : m_runtime(runtime)
{
}

EeScheduler::~EeScheduler()
{
    requestStop();
    if (t_machine.scheduler == this)
        t_machine = {};
}

void EeScheduler::reset(uint8_t *rdram, const R5900Context &mainContext)
{
    m_executorThread = std::this_thread::get_id();
    t_machine.memory = &m_runtime.memory();
    t_machine.scheduler = this;
    m_rdram = rdram;
    ps2x_catchup::setGate(nullptr); // it was set for guest code that no longer runs
    g_frameTimer.armed = false;
    g_frameTimer.queued = false;
    ps2x_framepace::setCycleRate(0u);
    g_heldChecks = 0u;
    m_readyQueues = {};
    m_threads.clear();
    m_semaphores.clear();
    m_eventFlags.clear();
    m_alarms.clear();
    m_intcHandlers.clear();
    m_dmacHandlers.clear();
    m_nextThreadId = kFirstThreadId;
    m_nextInvocationThreadId = -1;
    m_nextSemaphoreId = 1;
    m_nextEventFlagId = 1;
    m_nextAlarmId = 1;
    m_nextIntcHandlerId = 1;
    m_nextDmacHandlerId = 1;
    m_intcHeadOrder = 0;
    m_intcTailOrder = 1000;
    m_dmacHeadOrder = 0;
    m_dmacTailOrder = 1000;
    m_enabledIntcMask = 0xFFFFFFFFu;
    m_enabledDmacMask = 0xFFFFFFFFu;
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
    m_insideInterrupt = false;
    m_pendingEeTimerInterrupts = 0u;
    m_eeCycle = 0u;
    m_iopPendingEeCycles = 0u;
    m_batchedCycles = 0u;
    {
        // PS2X_CHECKPOINT_BATCH=0: every check takes the long way.
        const char *batch = std::getenv("PS2X_CHECKPOINT_BATCH");
        g_batchingOff = (batch != nullptr && batch[0] == '0') || g_checkpointStats;
        m_batchLimit = 0u;
        g_rateShift = rateShift(g_eeCycleRate);
        m_rateShift = g_rateShift != 0xFFu ? g_rateShift : 0u;
        g_cycleRateChanged = false;
    }
    m_sliceEndCycle = kDefaultTimeSliceCycles;
    m_stopRequested.store(false, std::memory_order_release);
    m_checkpointPending.store(false, std::memory_order_release);
    m_debugPublishCountdown = 0u;
    {
        std::lock_guard lock(m_eventMutex);
        m_events.clear();
        m_deadlines.clear();
        m_pendingInvocations.clear();
    }
    m_eventSequence = 0;
    m_invocationSequence = 0;
    m_vsyncTick = 0;
    m_vsyncFlagAddress = 0;
    m_vsyncTickAddress = 0;
    m_gsVSyncCallback = 0;
    m_gsVSyncCallbackGp = 0;
    m_gsVSyncCallbackSp = 0;
    m_runtime.memory().gs().vsyncTick.store(0u, std::memory_order_release);
    m_runtime.memory().resetEeTimers();

    GuestThread main{};
    main.id = kMainThreadId;
    main.context = mainContext;
    main.entry = mainContext.pc;
    // $sp is live execution state, not the stable initial stack descriptor
    // returned by ReferThreadStatus. SetupThread records that metadata.
    main.stack = 0u;
    main.gp = getRegU32(&mainContext, 28);
    main.initialPriority = 0;
    main.currentPriority = 0;
    main.status = EeThreadStatus::Ready;
    m_threads.emplace(main.id, std::move(main));
    m_readyQueues[0].push_back(kMainThreadId);
    scheduleEvent(m_eeCycle + kVBlankPeriodCycles,
                  std::chrono::steady_clock::now() + kVBlankPeriod,
                  EeEvent{EeEventType::VBlankStart, 0, 0});
    publishSnapshot();
}

void EeScheduler::run()
{
    assertExecutor();
    m_running.store(true, std::memory_order_release);

    while (!m_stopRequested.load(std::memory_order_acquire))
    {
        processPendingEvents();
        if (m_stopRequested.load(std::memory_order_acquire))
        {
            break;
        }

        if (m_currentThreadId == 0)
        {
            GuestThread *next = selectReady();
            if (!next && m_pendingInvocations.empty())
            {
                copyMainContextToRuntime();
                publishIdleDebugContext();
                publishSnapshot();
                waitForEvent();
                continue;
            }
            if (next)
            {
                makeRunning(*next);
            }
            else
            {
                GuestThread *owner = &acquireInvocationThread();
                GuestInvocation invocation = std::move(m_pendingInvocations.front());
                m_pendingInvocations.pop_front();
                owner->status = EeThreadStatus::Running;
                m_currentThreadId = owner->id;
                renewTimeSlice();
                if (getRegU32(&invocation.context, 29) == 0u)
                {
                    SET_GPR_U32(&invocation.context, 29, invocationStackTop());
                }
                if (ps2x_eeprof::g_enabled)
                    ps2x_eeprof::invocationStarted(invocation);
                owner->invocations.push_back(std::move(invocation));
            }
        }

        GuestThread *running = currentThread();
        assert(running != nullptr);
        if (running->resumeCompletion)
        {
            auto completion = std::move(running->resumeCompletion);
            running->resumeCompletion = {};
            try
            {
                completion(running->activeContext());
            }
            catch (const EeDispatcherTransfer &)
            {
            }
            if (m_currentThreadId == 0)
            {
                continue;
            }
        }
        R5900Context &context = running->activeContext();
        if (m_debugPublishCountdown == 0u)
        {
            copyMainContextToRuntime();
            publishSnapshot();
            m_debugPublishCountdown = kDebugPublishDispatchInterval - 1u;
        }
        else
        {
            --m_debugPublishCountdown;
        }

        publishDebugContext(context);

        if (context.pc == 0u)
        {
            if (!running->invocations.empty())
            {
                GuestInvocation completed = std::move(running->invocations.back());
                running->invocations.pop_back();
                if (ps2x_eeprof::g_enabled)
                    ps2x_eeprof::invocationFinished(completed);
                if (completed.onComplete)
                {
                    try
                    {
                        completed.onComplete(completed.context, running->activeContext());
                    }
                    catch (const EeDispatcherTransfer &)
                    {
                    }
                }
                continue;
            }
            // Returning from the entry point is a normal exit, but a null call or corrupt $ra lands here too.
            if (running->id > 0)
                std::cerr << "[EeScheduler] thread " << running->id << " reached pc=0 from branch_pc=0x" << std::hex
                      << context.branch_pc << " ra=0x" << getRegU32(&context, 31) << std::dec
                      << "; treating as thread exit" << std::endl;
            makeDormant(*running);
            m_currentThreadId = 0;
            copyMainContextToRuntime();
            publishIdleDebugContext();
            publishSnapshot();
            continue;
        }

        if (!m_pendingInvocations.empty() && running->invocations.empty())
        {
            GuestInvocation invocation = std::move(m_pendingInvocations.front());
            m_pendingInvocations.pop_front();
            if (getRegU32(&invocation.context, 29) == 0u)
            {
                SET_GPR_U32(&invocation.context, 29, invocationStackTop());
            }
            if (ps2x_eeprof::g_enabled)
                ps2x_eeprof::invocationStarted(invocation);
            running->invocations.push_back(std::move(invocation));
            continue;
        }

        if (!m_runtime.hasFunction(context.pc))
        {
            if (!running->invocations.empty())
            {
                context.pc = 0u;
            }
            else
            {
                m_runtime.reportMissingFunction(m_rdram,
                                                &context,
                                                context.pc,
                                                context.pc,
                                                PS2Runtime::GuestBranchKind::DirectJump,
                                                "EE scheduler");
                makeDormant(*running);
                m_currentThreadId = 0;
            }
            continue;
        }
        PS2Runtime::RecompiledFunction function = m_runtime.lookupFunction(context.pc);

        if (checkpointDue(kGuestDispatchCycles))
        {
            continue;
        }

        if (ps2x_eeprof::g_enabled)
            ++ps2x_eeprof::g_schedDispatches;
        try
        {
            ps2x_eeprof::Scope guestScope(ps2x_eeprof::kGuest);
            m_insideInterrupt = !running->invocations.empty() && running->invocations.back().kind == GuestInvocationKind::Interrupt;
            m_guestExecuting.store(true, std::memory_order_release);
            ps2x_unwind::clear(); // fresh entry from the scheduler: no unwind in progress
            const uint32_t entryPc = context.pc;
            function(m_rdram, &context, &m_runtime);
            m_guestExecuting.store(false, std::memory_order_release);
            // A host function that never sets pc has returned to its caller, as in dispatchGuestBranch. It gets here when
            // the checkpoint fell exactly on the call to it: without this the thread would call it for ever.
            if (context.pc == entryPc && !ps2x_unwind::active())
            {
                context.pc = getRegU32(&context, 31);
            }
            m_insideInterrupt = false;
        }
        catch (const EeDispatcherTransfer &)
        {
            m_guestExecuting.store(false, std::memory_order_release);
            m_insideInterrupt = false;
        }
        catch (...)
        {
            m_guestExecuting.store(false, std::memory_order_release);
            m_running.store(false, std::memory_order_release);
            publishSnapshot();
            throw;
        }

        processPendingEvents();
        if (m_rescheduleRequested && m_currentThreadId != 0)
        {
            GuestThread *preempted = currentThread();
            assert(preempted != nullptr);
            if (ps2x_eeprof::g_enabled)
                ++ps2x_eeprof::g_preemptions;
            enqueueReady(*preempted, !m_timeSliceExpired);
            m_currentThreadId = 0;
            m_rescheduleRequested = false;
            m_timeSliceExpired = false;
        }
    }

    m_guestExecuting.store(false, std::memory_order_release);
    m_running.store(false, std::memory_order_release);
    copyMainContextToRuntime();
    publishSnapshot();
}

void EeScheduler::requestStop()
{
    m_stopRequested.store(true, std::memory_order_release);
    m_checkpointPending.store(true, std::memory_order_release);
    m_eventCv.notify_all();
}

void EeScheduler::postEvent(EeEvent event)
{
    if (event.type == EeEventType::Stop)
    {
        requestStop();
        return;
    }

    {
        std::lock_guard lock(m_eventMutex);
        m_events.push_back(event);
        m_checkpointPending.store(true, std::memory_order_release);
    }
    m_eventCv.notify_one();
}

bool EeScheduler::checkpointDueSlow(uint32_t cycles) noexcept
{
    // PS2X_CHECKPOINT_STATS=1 (g_checkpointStats): every 2^22 checks, print why checkpoints were due.
    const bool s_stats = g_checkpointStats;
    static uint64_t s_n = 0, s_pending = 0, s_deadline = 0, s_slice = 0, s_timer = 0;
    if (s_stats && ((++s_n & 0x3FFFFFu) == 0u))
    {
        std::cerr << "[checkpoint-stats] checks=" << s_n << " pending=" << s_pending << " timerIrq=" << s_timer
                  << " deadline=" << s_deadline << " sliceResched=" << s_slice << " pendingTimerMask=0x" << std::hex
                  << m_pendingEeTimerInterrupts << " cycle=" << std::dec << m_eeCycle << " nextDeadline="
                  << m_nextDeadlineCycle.load() << " thread=" << m_currentThreadId << " insideIrq=" << m_insideInterrupt << std::endl;
    }
    if (g_cycleRateChanged)
    {
        g_cycleRateChanged = false;
        g_rateShift = rateShift(g_eeCycleRate);
        m_rateShift = g_rateShift != 0xFFu ? g_rateShift : 0u;
    }
    if (g_eeCycleRate != 100u) // PS2X_EE_CYCLE_RATE (see g_eeCycleRateSetting)
        cycles = std::max<uint32_t>(1u, static_cast<uint32_t>((static_cast<uint64_t>(cycles) * 100u) / g_eeCycleRate));
    advanceGuestCycles(cycles); // m_batchLimit is 0 now
    if (m_iopPendingEeCycles >= kIopBatchEeCycles)
    {
        flushIopCycles();
    }

    if (g_heldChecks != 0u) // ps2x_checkpoint::Hold: what is due stays due and is taken at the first check after it
    {
        --g_heldChecks;
        return false;
    }
    m_batchLimit = cyclesUntilNextWork();

    if (m_checkpointPending.load(std::memory_order_acquire) ||
        m_stopRequested.load(std::memory_order_acquire))
    {
        if (s_stats)
        {
            ++s_pending;
            if (m_pendingEeTimerInterrupts != 0u)
                ++s_timer;
        }
        if (ps2x_eeprof::g_enabled)
            ++ps2x_eeprof::g_checkpointsTaken;
        return true;
    }

    const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    if (nextEventCycle != 0u && m_eeCycle >= nextEventCycle)
    {
        if (s_stats) ++s_deadline;
        if (ps2x_eeprof::g_enabled)
            ++ps2x_eeprof::g_checkpointsTaken;
        m_checkpointPending.store(true, std::memory_order_release);
        return true;
    }

    // PS2X_VSYNC_CATCHUP: look at the host clock every 1024 checks (with batches every 8th time the check gets here, at 400 % every 2nd;
    // some 10 µs of guest work) and take a checkpoint once a VBlank is overdue (kCatchupSlack); processDueDeadlines then
    // advances the EE clock to it. Not while the gate holds the clock: the checkpoint would do nothing.
    if (ps2x_eeprof::g_vsyncCatchup)
    {
        static uint32_t s_catchupPoll = 0u;
        if ((++s_catchupPoll & (m_batchLimit != 0u ? 7u >> m_rateShift : 0x3FFu)) == 0u &&
            static_cast<int64_t>(ps2x_eeprof::nowNs()) >=
                ps2x_eeprof::g_catchupHostDeadlineNs.load(std::memory_order_relaxed) &&
            ps2x_eeprof::catchupAllowed(m_rdram))
        {
            if (ps2x_eeprof::g_enabled)
                ++ps2x_eeprof::g_checkpointsTaken;
            m_checkpointPending.store(true, std::memory_order_release);
            return true;
        }
    }

    if (g_frameTimer.armed) // ps2x_framepace: a finished picture waits for its time
    {
        static uint32_t s_timerPoll = 0u;
        if ((m_enabledIntcMask & kVBlankMask) != 0u && (m_batchLimit != 0u || (++s_timerPoll & 0x1Fu) == 0u) && g_frameTimer.due())
        {
            m_checkpointPending.store(true, std::memory_order_release);
            return true;
        }
    }

    if (m_eeCycle < m_sliceEndCycle)
    {
        return false;
    }

    // PS2X_EE_NO_TIMESLICE=1: the EE kernel never rotates equal-priority threads on its own;
    // only blocking calls, RotateThreadReadyQueue or a higher-priority wakeup switch threads.
    if (ps2x_eeprof::g_noTimeSlice)
    {
        renewTimeSlice();
        return false;
    }

    const GuestThread *running = currentThread();
    if (running != nullptr && hasReadyAtOrAbovePriority(running->currentPriority))
    {
        if (s_stats) ++s_slice;
        if (ps2x_eeprof::g_enabled)
        {
            ++ps2x_eeprof::g_sliceExpiries;
            ++ps2x_eeprof::g_checkpointsTaken;
        }
        m_rescheduleRequested = true;
        m_timeSliceExpired = true;
        return true;
    }

    renewTimeSlice();
    return false;
}

void EeScheduler::accountCycles(uint32_t cycles) noexcept
{
    advanceGuestCycles(cycles);
    flushIopCycles();
}

void EeScheduler::advanceGuestCycles(uint32_t cycles) noexcept
{
    uint64_t elapsed = std::max<uint64_t>(1u, cycles);
    m_eeCycle += elapsed;
    elapsed += std::exchange(m_batchedCycles, 0u);
    m_batchLimit = 0u;
    // fromIPU drains here, as EE time passes. Its completion queues a DMAC cause, but the handler ran only on
    // the next guest Store32, and a decoder spinning on a flag the handler sets (libmpeg's CSC/BDEC waits)
    // stores nothing, so each wait lasted until a timeslice or VBlank: ~6 movie pictures/s instead of 30.
    // When the IPU's output finishes draining, take a checkpoint; processPendingEvents runs the handlers.
    Ps2Ipu &ipu = m_runtime.memory().ipu();
    const bool ipuWasActive = ipu.busy() || ipu.outputBytes() != 0u;
    m_pendingEeTimerInterrupts |= m_runtime.memory().advanceEeTimers(elapsed);
    if (ipuWasActive && !ipu.busy() && ipu.outputBytes() == 0u)
    {
        m_dmacDrainPending = true;
        m_checkpointPending.store(true, std::memory_order_release);
    }
    m_iopPendingEeCycles += elapsed;
    if (m_pendingEeTimerInterrupts != 0u)
    {
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

// How many cycles from now (nothing is batched) no check has anything to do except count: it would neither hand time to the IOP
// nor flush a timer, reach an event or the end of the time slice.
uint32_t EeScheduler::cyclesUntilNextWork() const noexcept
{
    if (g_batchingOff || g_rateShift == 0xFFu || t_machine.scheduler != this || m_iopPendingEeCycles >= kIopBatchEeCycles ||
        m_eeCycle >= m_sliceEndCycle)
        return 0u;
    uint64_t left = std::min({kIopBatchEeCycles - m_iopPendingEeCycles, m_sliceEndCycle - m_eeCycle, ps2x_eetime::quietCycles()});
    if (const uint64_t deadline = m_nextDeadlineCycle.load(std::memory_order_acquire); deadline != 0u)
        left = std::min(left, deadline > m_eeCycle ? deadline - m_eeCycle : 0u);
    // ps2x_framepace: a finished picture waits for its time. The host clock is looked at again before that time can have come: a
    // cycle takes some 4 ns at 400 %, 1 ns at 100 %, and this allows for 100 times as much. In the end it is at least every 32nd check.
    if (g_frameTimer.armed)
    {
        constexpr int64_t kWorstNsPerCycle = 100;
        const int64_t wait = g_frameTimer.hostNs - static_cast<int64_t>(ps2x_eeprof::nowNs());
        const uint64_t safe = wait > 0 ? static_cast<uint64_t>(wait / (kWorstNsPerCycle << m_rateShift)) : 0u;
        left = std::min(left, std::max<uint64_t>(safe, (32u * kGuestDispatchCycles) >> g_rateShift));
    }
    return static_cast<uint32_t>(left);
}

void EeScheduler::settleBatch() noexcept
{
    m_batchLimit = 0u;
    const uint64_t batched = std::exchange(m_batchedCycles, 0u);
    if (batched == 0u)
        return;
    m_pendingEeTimerInterrupts |= m_runtime.memory().advanceEeTimers(batched); // none: cyclesUntilNextWork
    m_iopPendingEeCycles += batched;
    if (m_pendingEeTimerInterrupts != 0u)
        m_checkpointPending.store(true, std::memory_order_release);
}

void EeScheduler::settle(const PS2Memory *memory) noexcept
{
    if (t_machine.scheduler != nullptr && (memory == nullptr || memory == t_machine.memory))
        t_machine.scheduler->settleBatch();
}

void EeScheduler::flushIopCycles() noexcept
{
    if (m_iopPendingEeCycles == 0u)
    {
        return;
    }
    const uint64_t pending = m_iopPendingEeCycles;
    m_iopPendingEeCycles = 0u;
    ps2x_eeprof::Scope iopScope(ps2x_eeprof::kIop);
    m_runtime.advanceIopEeCycles(pending);
}

bool EeScheduler::isExecutingGuest() const noexcept
{
    return m_guestExecuting.load(std::memory_order_acquire);
}

void EeScheduler::setupCurrentThread(uint32_t stack, uint32_t stackSize, uint32_t gp)
{
    assertExecutor();
    GuestThread *target = currentThread();
    if (!target)
    {
        return;
    }

    target->stack = stack;
    target->stackSize = stackSize;
    target->gp = gp;
    publishSnapshot();
}

int EeScheduler::createThread(const EeThreadCreateParams &params)
{
    assertExecutor();
    if (params.priority < 1 || params.priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }

    const int id = allocateThreadId();
    if (id == 0)
    {
        return KE_ERROR;
    }

    GuestThread thread{};
    thread.id = id;
    thread.entry = params.entry;
    thread.stack = params.stack;
    thread.stackSize = params.stackSize;
    thread.gp = params.gp;
    thread.attr = params.attr;
    thread.option = params.option;
    thread.initialPriority = params.priority;
    thread.currentPriority = params.priority;
    thread.status = EeThreadStatus::Dormant;
    m_threads.emplace(id, std::move(thread));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteThread(int id, uint32_t &ownedStack)
{
    assertExecutor();
    ownedStack = 0;
    if (id <= kMainThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    auto it = m_threads.find(id);
    if (it == m_threads.end())
    {
        return KE_UNKNOWN_THID;
    }
    if (it->second.status != EeThreadStatus::Dormant)
    {
        return KE_NOT_DORMANT;
    }
    if (it->second.ownsStack)
    {
        ownedStack = it->second.stack;
    }
    m_threads.erase(it);
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::startThread(int id, uint32_t arg, const R5900Context &caller, bool interruptSafe)
{
    assertExecutor();
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status != EeThreadStatus::Dormant)
    {
        return KE_NOT_DORMANT;
    }

    target->context = R5900Context{};
    target->context.pc = target->entry;
    target->arg = arg;
    target->suspendCount = 0;
    target->wakeupCount = 0;
    target->wait = {};
    SET_GPR_U32(&target->context, 4, arg);
    SET_GPR_U32(&target->context, 28, target->gp != 0u ? target->gp : getRegU32(&caller, 28));
    const uint32_t stackTop = target->stack != 0u
                                  ? (target->stack + target->stackSize) & ~0xFu
                                  : getRegU32(&caller, 29);
    SET_GPR_U32(&target->context, 29, stackTop);
    SET_GPR_U32(&target->context, 31, 0u);
    enqueueReady(*target);
    requestPreemptionIfHigher(*target, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

[[noreturn]] void EeScheduler::exitCurrent(bool deleteThreadRecord)
{
    assertExecutor();
    GuestThread *exiting = currentThread();
    assert(exiting != nullptr);
    const int id = exiting->id;
    const uint32_t ownedStack = deleteThreadRecord && exiting->ownsStack ? exiting->stack : 0u;
    makeDormant(*exiting);
    m_currentThreadId = 0;
    if (deleteThreadRecord && id != kMainThreadId)
    {
        m_threads.erase(id);
    }
    if (ownedStack != 0u)
    {
        m_runtime.guestFree(ownedStack);
    }
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

int EeScheduler::terminateThread(int id, uint32_t &ownedStack, bool interruptSafe)
{
    assertExecutor();
    ownedStack = 0;
    if (id == 0 || id == m_currentThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }
    if (target->ownsStack)
    {
        ownedStack = target->stack;
        target->ownsStack = false;
    }
    makeDormant(*target);
    (void)interruptSafe;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::suspendThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }

    ++target->suspendCount;
    switch (target->status)
    {
    case EeThreadStatus::Running:
        target->status = EeThreadStatus::Suspended;
        m_currentThreadId = 0;
        m_rescheduleRequested = true;
        break;
    case EeThreadStatus::Ready:
        removeReady(*target);
        target->status = EeThreadStatus::Suspended;
        break;
    case EeThreadStatus::Waiting:
        target->status = EeThreadStatus::WaitingSuspended;
        break;
    case EeThreadStatus::WaitingSuspended:
    case EeThreadStatus::Suspended:
        break;
    case EeThreadStatus::Dormant:
        break;
    }
    if (interruptSafe && m_insideInterrupt)
    {
        m_rescheduleRequested = true;
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::resumeThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->suspendCount == 0)
    {
        return KE_NOT_SUSPEND;
    }
    --target->suspendCount;
    if (target->suspendCount != 0)
    {
        return KE_OK;
    }
    if (target->status == EeThreadStatus::WaitingSuspended)
    {
        target->status = EeThreadStatus::Waiting;
    }
    else if (target->status == EeThreadStatus::Suspended)
    {
        enqueueReady(*target);
        requestPreemptionIfHigher(*target, interruptSafe);
    }
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::sleepCurrent()
{
    assertExecutor();
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (self->wakeupCount != 0u)
    {
        --self->wakeupCount;
        setReturnS32(&self->activeContext(), KE_OK);
        return;
    }
    blockCurrent(EeWaitState{EeWaitReason::Sleep, std::monostate{}});
}

int EeScheduler::wakeupThread(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0 || id == m_currentThreadId)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status == EeThreadStatus::Dormant)
    {
        return KE_DORMANT;
    }
    if ((target->status == EeThreadStatus::Waiting || target->status == EeThreadStatus::WaitingSuspended) &&
        target->wait.reason == EeWaitReason::Sleep)
    {
        makeReady(*target, KE_OK, interruptSafe);
    }
    else
    {
        ++target->wakeupCount;
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::cancelWakeup(int id)
{
    assertExecutor();
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    const int old = static_cast<int>(target->wakeupCount);
    target->wakeupCount = 0;
    publishSnapshot();
    return old;
}

int EeScheduler::changePriority(int id, int priority, bool interruptSafe, int &oldPriority)
{
    assertExecutor();
    if (priority < 1 || priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }
    if (id == 0)
    {
        id = m_currentThreadId;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    oldPriority = target->currentPriority;
    if (target->status == EeThreadStatus::Ready)
    {
        removeReady(*target);
        target->currentPriority = priority;
        enqueueReady(*target);
        requestPreemptionIfHigher(*target, interruptSafe);
    }
    else
    {
        target->currentPriority = priority;
        if (target->status == EeThreadStatus::Running)
        {
            for (int p = 0; p < target->currentPriority; ++p)
            {
                if (!m_readyQueues[p].empty())
                {
                    m_rescheduleRequested = true;
                    break;
                }
            }
        }
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::rotateReadyQueue(int priority, bool interruptSafe)
{
    assertExecutor();
    if (priority == 0)
    {
        const GuestThread *self = currentThread();
        priority = self ? self->currentPriority : 0;
    }
    if (priority < 0 || priority >= kPriorityCount)
    {
        return KE_ILLEGAL_PRIORITY;
    }

    GuestThread *self = currentThread();
    if (self && self->currentPriority == priority)
    {
        enqueueReady(*self);
        m_currentThreadId = 0;
        m_rescheduleRequested = true;
    }
    else
    {
        auto &queue = m_readyQueues[priority];
        if (queue.size() > 1u)
        {
            const int head = queue.front();
            queue.pop_front();
            queue.push_back(head);
        }
    }
    (void)interruptSafe;
    // A yield is a kernel call on hardware too. Without this charge a "while (1) RotateThreadReadyQueue()"
    // idle thread (libmpeg/ezmpeg players keep one at the decoder's priority) advanced EE time by a
    // few cycles per host round trip, so VBlanks, timers and the IOP fell far behind real time.
    advanceGuestCycles(kYieldSyscallCycles);
    publishSnapshot();
    return KE_OK;
}

bool EeScheduler::unwindIfTransferRequested(bool interruptSafe)
{
    assertExecutor();
    if (interruptSafe || m_insideInterrupt || !m_rescheduleRequested)
    {
        return false;
    }
    if (m_currentThreadId != 0)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        enqueueReady(*self, true);
        m_currentThreadId = 0;
    }
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
    publishSnapshot();
    // dispatchGuestBranch sees the flag and returns false up to the scheduler, which picks the next thread.
    ps2x_unwind::request();
    return true;
}

void EeScheduler::setVsyncCatchup(bool on) noexcept
{
    ps2x_eeprof::setVsyncCatchup(on);
}

bool EeScheduler::vsyncCatchup() const noexcept
{
    return ps2x_eeprof::vsyncCatchup();
}

int EeScheduler::releaseWait(int id, bool interruptSafe)
{
    assertExecutor();
    if (id == 0)
    {
        return KE_ILLEGAL_THID;
    }
    GuestThread *target = thread(id);
    if (!target)
    {
        return KE_UNKNOWN_THID;
    }
    if (target->status != EeThreadStatus::Waiting && target->status != EeThreadStatus::WaitingSuspended)
    {
        return KE_NOT_WAIT;
    }
    removeFromWaitObject(*target);
    makeReady(*target, KE_RELEASE_WAIT, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::transferIfRequested(bool interruptSafe)
{
    assertExecutor();
    if (interruptSafe || m_insideInterrupt || !m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId != 0)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        enqueueReady(*self, true);
        m_currentThreadId = 0;
    }
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

int EeScheduler::createSemaphore(int initCount, int maxCount, uint32_t attr, uint32_t option)
{
    assertExecutor();
    if (maxCount <= 0 || initCount < 0 || initCount > maxCount)
    {
        return KE_ERROR;
    }
    const int id = allocatePositiveId(m_nextSemaphoreId, m_semaphores);
    if (id == 0)
    {
        return KE_ERROR;
    }
    EeSemaphore semaphore{};
    semaphore.id = id;
    semaphore.count = initCount;
    semaphore.maxCount = maxCount;
    semaphore.initCount = initCount;
    semaphore.attr = attr;
    semaphore.option = option;
    m_semaphores.emplace(id, std::move(semaphore));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteSemaphore(int id, bool interruptSafe)
{
    assertExecutor();
    auto it = m_semaphores.find(id);
    if (it == m_semaphores.end())
    {
        return KE_UNKNOWN_SEMID;
    }
    std::deque<int> waiters = std::move(it->second.waiters);
    m_semaphores.erase(it);
    for (const int threadId : waiters)
    {
        if (GuestThread *waiter = thread(threadId))
        {
            makeReady(*waiter, KE_WAIT_DELETE, interruptSafe);
        }
    }
    publishSnapshot();
    return id;
}

int EeScheduler::signalSemaphore(int id, bool interruptSafe)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        return KE_UNKNOWN_SEMID;
    }
    if (!object->waiters.empty())
    {
        const int waiterId = object->waiters.front();
        object->waiters.pop_front();
        GuestThread *waiter = thread(waiterId);
        assert(waiter != nullptr);
        makeReady(*waiter, id, interruptSafe);
        publishSnapshot();
        return id;
    }
    if (object->count >= object->maxCount)
    {
        // The EE kernel only stores max_count (for ReferSemaStatus) and counts on; the IOP's is the one that refuses with
        // KE_SEMA_OVF. PS2X_SEMA_MAX=1: refuse here too, as before.
        static const bool s_refuse = []() { const char *v = std::getenv("PS2X_SEMA_MAX"); return v && v[0] == '1'; }();
        static uint64_t s_past = 0;
        if (ps2x::iop::countedLogDue(++s_past))
        {
            std::fprintf(stderr, "[ee] SignalSema %d past its maximum %d (count %d, thread %d, %llu so far)%s\n", id, object->maxCount,
                         object->count, m_currentThreadId, static_cast<unsigned long long>(s_past), s_refuse ? ": refused" : "");
        }
        if (s_refuse)
        {
            return KE_SEMA_OVF;
        }
    }
    ++object->count;
    publishSnapshot();
    return id;
}

int EeScheduler::pollSemaphore(int id)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        return KE_UNKNOWN_SEMID;
    }
    if (object->count == 0)
    {
        return KE_SEMA_ZERO;
    }
    --object->count;
    publishSnapshot();
    return id;
}

void EeScheduler::waitSemaphore(int id)
{
    assertExecutor();
    EeSemaphore *object = semaphore(id);
    if (!object)
    {
        GuestThread *self = currentThread();
        assert(self != nullptr);
        setReturnS32(&self->activeContext(), KE_UNKNOWN_SEMID);
        return;
    }
    if (object->count != 0)
    {
        --object->count;
        GuestThread *self = currentThread();
        assert(self != nullptr);
        setReturnS32(&self->activeContext(), id);
        publishSnapshot();
        return;
    }
    GuestThread *self = currentThread();
    assert(self != nullptr);
    object->waiters.push_back(self->id);
    blockCurrent(EeWaitState{EeWaitReason::Semaphore, EeSemaphoreWait{id}});
}

int EeScheduler::createEventFlag(uint32_t initialBits, uint32_t attr, uint32_t option)
{
    assertExecutor();
    const int id = allocatePositiveId(m_nextEventFlagId, m_eventFlags);
    if (id == 0)
    {
        return KE_ERROR;
    }
    EeEventFlag flag{};
    flag.id = id;
    flag.attr = attr;
    flag.option = option;
    flag.initBits = initialBits;
    flag.bits = initialBits;
    m_eventFlags.emplace(id, std::move(flag));
    publishSnapshot();
    return id;
}

int EeScheduler::deleteEventFlag(int id, bool interruptSafe)
{
    assertExecutor();
    auto it = m_eventFlags.find(id);
    if (it == m_eventFlags.end())
    {
        return KE_UNKNOWN_EVFID;
    }
    std::deque<int> waiters = std::move(it->second.waiters);
    m_eventFlags.erase(it);
    for (const int threadId : waiters)
    {
        if (GuestThread *waiter = thread(threadId))
        {
            makeReady(*waiter, KE_WAIT_DELETE, interruptSafe);
        }
    }
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::setEventFlag(int id, uint32_t bits, bool interruptSafe)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    flag->bits |= bits;
    finishEventWaiters(*flag, interruptSafe);
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::clearEventFlag(int id, uint32_t mask)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    flag->bits &= mask;
    publishSnapshot();
    return KE_OK;
}

int EeScheduler::pollEventFlag(int id, uint32_t bits, uint32_t mode, uint32_t &observedBits)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    if (!flag)
    {
        return KE_UNKNOWN_EVFID;
    }
    if (!eventCondition(flag->bits, bits, mode))
    {
        return KE_EVF_COND;
    }
    observedBits = flag->bits;
    if ((mode & WEF_CLEAR_ALL) != 0u)
    {
        flag->bits = 0;
    }
    else if ((mode & WEF_CLEAR) != 0u)
    {
        flag->bits &= ~bits;
    }
    publishSnapshot();
    return KE_OK;
}

void EeScheduler::waitEventFlag(int id, uint32_t bits, uint32_t mode, uint32_t resultAddress)
{
    assertExecutor();
    EeEventFlag *flag = eventFlag(id);
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (!flag)
    {
        setReturnS32(&self->activeContext(), KE_UNKNOWN_EVFID);
        return;
    }
    if (eventCondition(flag->bits, bits, mode))
    {
        const uint32_t observed = flag->bits;
        writeGuestU32(resultAddress, observed);
        if ((mode & WEF_CLEAR_ALL) != 0u)
        {
            flag->bits = 0;
        }
        else if ((mode & WEF_CLEAR) != 0u)
        {
            flag->bits &= ~bits;
        }
        setReturnS32(&self->activeContext(), KE_OK);
        publishSnapshot();
        return;
    }
    flag->waiters.push_back(self->id);
    blockCurrent(EeWaitState{EeWaitReason::EventFlag,
                             EeEventFlagWait{id, bits, mode, resultAddress}});
}

int EeScheduler::setAlarm(uint16_t ticks,
                          uint32_t handler,
                          uint32_t argument,
                          uint32_t gp,
                          uint32_t sp)
{
    assertExecutor();
    if (handler == 0u || !m_runtime.hasFunction(handler))
    {
        return KE_ERROR;
    }
    const int id = allocatePositiveId(m_nextAlarmId, m_alarms);
    if (id == 0)
    {
        return KE_ERROR;
    }
    m_alarms.emplace(id, EeAlarm{id, ticks, handler, argument, gp, sp});
    const uint64_t tickCount = ticks == 0u ? 1u : static_cast<uint64_t>(ticks);
    scheduleEvent(m_eeCycle + tickCount * kAlarmTickCycles,
                  std::chrono::steady_clock::now() + std::chrono::microseconds(tickCount * kAlarmTickMicroseconds),
                  EeEvent{EeEventType::Alarm, static_cast<uint32_t>(id), 0});
    return id;
}

int EeScheduler::cancelAlarm(int id)
{
    assertExecutor();
    if (m_alarms.erase(id) == 0u)
    {
        return KE_ERROR;
    }
    {
        std::lock_guard lock(m_eventMutex);
        std::erase_if(m_deadlines, [id](const ScheduledEvent &scheduled)
                      { return scheduled.event.type == EeEventType::Alarm &&
                               scheduled.event.id == static_cast<uint32_t>(id); });
        updateNextDeadline();
    }
    return KE_OK;
}

void EeScheduler::queueInvocation(GuestInvocation invocation)
{
    assertExecutor();
    invocation.sequence = ++m_invocationSequence;
    m_pendingInvocations.push_back(std::move(invocation));
    m_checkpointPending.store(true, std::memory_order_release);
}

[[noreturn]] void EeScheduler::invokeCurrent(GuestInvocation invocation)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
    if (getRegU32(&invocation.context, 29) == 0u)
    {
        SET_GPR_U32(&invocation.context, 29, invocationStackTop());
    }
    invocation.sequence = ++m_invocationSequence;
    owner->invocations.push_back(std::move(invocation));
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

[[noreturn]] void EeScheduler::invokeCurrentSequence(std::vector<GuestInvocation> invocations)
{
    assertExecutor();
    GuestThread *owner = currentThread();
    assert(owner != nullptr);
    assert(!invocations.empty());
    for (auto it = invocations.rbegin(); it != invocations.rend(); ++it)
    {
        if (getRegU32(&it->context, 29) == 0u)
        {
            SET_GPR_U32(&it->context, 29, invocationStackTop());
        }
        it->sequence = ++m_invocationSequence;
        owner->invocations.push_back(std::move(*it));
    }
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

bool EeScheduler::hasInvocation(GuestInvocationKind kind, uint64_t tag) const
{
    const GuestThread *owner = currentThread();
    if (!owner)
    {
        return false;
    }
    return std::any_of(owner->invocations.begin(), owner->invocations.end(),
                       [kind, tag](const GuestInvocation &invocation)
                       {
                           return invocation.kind == kind && invocation.tag == tag;
                       });
}

uint32_t EeScheduler::invocationStackTop()
{
    assertExecutor();
    const GuestThread *owner = currentThread();
    if (!owner)
    {
        throw std::logic_error("EE invocation stack requested without a current guest context");
    }
    const size_t depth = owner ? owner->invocations.size() : 0u;
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(owner->id)) << 32u) |
                         static_cast<uint32_t>(depth);
    const auto existing = m_invocationStackTops.find(key);
    if (existing != m_invocationStackTops.end())
    {
        return existing->second;
    }
    constexpr uint32_t kInvocationStackSize = 0x4000u;
    const uint32_t top = m_runtime.reserveAsyncCallbackStack(kInvocationStackSize, 16u);
    if (top == 0u)
    {
        throw std::runtime_error("EE invocation stack space exhausted");
    }
    m_invocationStackTops.emplace(key, top);
    return top;
}

int EeScheduler::addIrqHandler(bool dmac,
                               uint32_t cause,
                               uint32_t handler,
                               bool append,
                               uint32_t argument,
                               uint32_t gp,
                               uint32_t sp)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    int &nextId = dmac ? m_nextDmacHandlerId : m_nextIntcHandlerId;
    const int id = allocatePositiveId(nextId, handlers);
    if (id == 0)
    {
        return KE_ERROR;
    }
    int &head = dmac ? m_dmacHeadOrder : m_intcHeadOrder;
    int &tail = dmac ? m_dmacTailOrder : m_intcTailOrder;
    handlers.emplace(id,
                     EeIrqHandler{id,
                                  cause,
                                  handler,
                                  argument,
                                  gp,
                                  sp,
                                  true,
                                  append ? ++tail : --head});
    return id;
}

int EeScheduler::removeIrqHandler(bool dmac, uint32_t cause, int id)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    auto it = handlers.find(id);
    if (it != handlers.end() && it->second.cause == cause)
    {
        handlers.erase(it);
    }
    return KE_OK;
}

int EeScheduler::setIrqHandlerEnabled(bool dmac, int id, bool enabled)
{
    assertExecutor();
    auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    auto it = handlers.find(id);
    if (it != handlers.end())
    {
        it->second.enabled = enabled;
    }
    return KE_OK;
}

int EeScheduler::setIrqCauseEnabled(bool dmac, uint32_t cause, bool enabled)
{
    assertExecutor();
    // Kernel semantics: return 1 if this call changed the cause's state, 0 if it was already
    // enabled/disabled. Games use DisableIntc's result to decide whether to re-enable afterwards.
    if (cause >= 32u)
    {
        return 0;
    }
    uint32_t &mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
    const uint32_t bit = 1u << cause;
    const bool wasEnabled = (mask & bit) != 0u;
    if (wasEnabled == enabled)
    {
        return 0;
    }
    if (enabled)
    {
        mask |= bit;
    }
    else
    {
        mask &= ~bit;
    }
    return 1;
}

void EeScheduler::dispatchIrq(bool dmac, uint32_t cause)
{
    assertExecutor();
    const uint32_t mask = dmac ? m_enabledDmacMask : m_enabledIntcMask;
    if (cause < 32u && (mask & (1u << cause)) == 0u)
    {
        if (ps2x_eeprof::g_enabled)
            ++ps2x_eeprof::g_irqMasked;
        return;
    }
    if (ps2x_eeprof::g_enabled && cause < 32u)
        ++(dmac ? ps2x_eeprof::g_dmacRaised : ps2x_eeprof::g_intcRaised)[cause];
    const auto &handlers = dmac ? m_dmacHandlers : m_intcHandlers;
    std::vector<EeIrqHandler> matching;
    for (const auto &[id, handler] : handlers)
    {
        (void)id;
        if (handler.enabled && handler.cause == cause && handler.handler != 0u &&
            m_runtime.hasFunction(handler.handler))
        {
            matching.push_back(handler);
        }
    }
    std::sort(matching.begin(), matching.end(), [](const EeIrqHandler &left, const EeIrqHandler &right)
              { return left.order < right.order; });
    for (const EeIrqHandler &handler : matching)
    {
        GuestInvocation invocation{};
        invocation.kind = GuestInvocationKind::Interrupt;
        invocation.context.pc = handler.handler;
        SET_GPR_U32(&invocation.context, 4, cause);
        SET_GPR_U32(&invocation.context, 5, handler.argument);
        SET_GPR_U32(&invocation.context, 28, handler.gp);
        SET_GPR_U32(&invocation.context, 29, 0u);
        SET_GPR_U32(&invocation.context, 31, 0u);
        queueInvocation(std::move(invocation));
    }
}

void EeScheduler::setVSyncFlag(uint32_t flagAddress, uint32_t tickAddress)
{
    assertExecutor();
    m_vsyncFlagAddress = flagAddress;
    m_vsyncTickAddress = tickAddress;
    writeGuestU32(flagAddress, 0u);
    if (tickAddress != 0u)
    {
        const uint32_t physical = tickAddress & 0x1FFFFFFFu;
        if (m_rdram && physical <= PS2_RAM_SIZE - sizeof(uint64_t))
        {
            const uint64_t zero = 0u;
            std::memcpy(m_rdram + physical, &zero, sizeof(zero));
        }
    }
}

uint64_t EeScheduler::currentVSyncTick() const noexcept
{
    return m_vsyncTick;
}

uint32_t EeScheduler::setGsVSyncCallback(uint32_t callback, uint32_t gp, uint32_t sp)
{
    assertExecutor();
    (void)sp;
    const uint32_t previous = m_gsVSyncCallback;
    m_gsVSyncCallback = callback;
    m_gsVSyncCallbackGp = gp;
    m_gsVSyncCallbackSp = 0u;
    return previous;
}

[[noreturn]] void EeScheduler::waitVSync(uint64_t afterTick, int fixedResult, std::function<void(R5900Context &)> completion)
{
    blockCurrent(EeWaitState{
        EeWaitReason::VSync,
        EeVSyncWait{afterTick, fixedResult},
        std::move(completion)});
}

void EeScheduler::completeVSync(uint64_t tick)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status == EeThreadStatus::Waiting || candidate.status == EeThreadStatus::WaitingSuspended) &&
            candidate.wait.reason == EeWaitReason::VSync &&
            std::get<EeVSyncWait>(candidate.wait.payload).afterTick < tick)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        const EeVSyncWait wait = std::get<EeVSyncWait>(waiter->wait.payload);
        const int result = wait.fixedResult >= 0
                               ? wait.fixedResult
                               : static_cast<int>((tick - 1u) & 1u);
        makeReady(*waiter, result, false);
    }
    publishSnapshot();
}

void EeScheduler::completeExternalWait(uint32_t type, uint64_t token, int result)
{
    assertExecutor();
    std::vector<int> completed;
    for (const auto &[id, candidate] : m_threads)
    {
        if ((candidate.status != EeThreadStatus::Waiting && candidate.status != EeThreadStatus::WaitingSuspended) ||
            (candidate.wait.reason != EeWaitReason::External &&
             candidate.wait.reason != EeWaitReason::Mpeg))
        {
            continue;
        }
        const auto &external = std::get<EeExternalWait>(candidate.wait.payload);
        if (external.type == type && external.token == token)
        {
            completed.push_back(id);
        }
    }
    std::sort(completed.begin(), completed.end());
    for (const int id : completed)
    {
        GuestThread *waiter = thread(id);
        assert(waiter != nullptr);
        makeReady(*waiter, result, false);
    }
    publishSnapshot();
}

[[noreturn]] void EeScheduler::waitExternal(EeWaitReason reason,
                                            uint32_t type,
                                            uint64_t token,
                                            std::function<void(R5900Context &)> completion)
{
    EeWaitState wait{reason, EeExternalWait{type, token}, std::move(completion)};
    blockCurrent(std::move(wait));
}

GuestThread *EeScheduler::thread(int id)
{
    auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : &it->second;
}

const GuestThread *EeScheduler::thread(int id) const
{
    auto it = m_threads.find(id);
    return it == m_threads.end() ? nullptr : &it->second;
}

EeSemaphore *EeScheduler::semaphore(int id)
{
    auto it = m_semaphores.find(id);
    return it == m_semaphores.end() ? nullptr : &it->second;
}

const EeSemaphore *EeScheduler::semaphore(int id) const
{
    auto it = m_semaphores.find(id);
    return it == m_semaphores.end() ? nullptr : &it->second;
}

EeEventFlag *EeScheduler::eventFlag(int id)
{
    auto it = m_eventFlags.find(id);
    return it == m_eventFlags.end() ? nullptr : &it->second;
}

const EeEventFlag *EeScheduler::eventFlag(int id) const
{
    auto it = m_eventFlags.find(id);
    return it == m_eventFlags.end() ? nullptr : &it->second;
}

GuestThread *EeScheduler::currentThread()
{
    return thread(m_currentThreadId);
}

const GuestThread *EeScheduler::currentThread() const
{
    return thread(m_currentThreadId);
}

int EeScheduler::currentThreadId() const noexcept
{
    return m_currentThreadId;
}

R5900Context *EeScheduler::currentContext()
{
    GuestThread *self = currentThread();
    return self ? &self->activeContext() : nullptr;
}

uint8_t *EeScheduler::rdram() const noexcept
{
    return m_rdram;
}

void EeScheduler::bindMainContextForSyscall(R5900Context &ctx, uint8_t *rdram)
{
    if (m_executorThread == std::thread::id{})
    {
        reset(rdram, ctx);
        GuestThread *main = selectReady();
        assert(main != nullptr);
        makeRunning(*main);
        return;
    }
    assertExecutor();
    m_rdram = rdram;
    if (m_currentThreadId == 0)
    {
        GuestThread *main = thread(kMainThreadId);
        assert(main != nullptr);
        assert(main->status == EeThreadStatus::Ready);
        removeReady(*main);
        makeRunning(*main);
    }
}

EeKernelSnapshot EeScheduler::snapshot() const
{
    std::lock_guard lock(m_snapshotMutex);
    return m_snapshot;
}

void EeScheduler::publishSnapshot()
{
    EeKernelSnapshot next{};
    next.sequence = ++m_snapshotSequence;
    next.eeCycle = m_eeCycle;
    next.sliceEndCycle = m_sliceEndCycle;
    next.nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
    next.runningThreadId = m_currentThreadId;
    next.threads.reserve(m_threads.size());
    for (const auto &[id, item] : m_threads)
    {
        if (id < 0)
        {
            continue;
        }
        EeThreadSnapshot snapshot{};
        snapshot.id = id;
        const R5900Context &context = item.activeContext();
        snapshot.pc = context.pc;
        snapshot.ra = getRegU32(&context, 31);
        snapshot.sp = getRegU32(&context, 29);
        snapshot.contextGp = getRegU32(&context, 28);
        snapshot.entry = item.entry;
        snapshot.stack = item.stack;
        snapshot.stackSize = item.stackSize;
        snapshot.gp = item.gp;
        snapshot.initialPriority = item.initialPriority;
        snapshot.currentPriority = item.currentPriority;
        snapshot.status = item.status;
        snapshot.waitReason = item.wait.reason;
        snapshot.waitId = waitObjectId(item.wait);
        snapshot.suspendCount = item.suspendCount;
        snapshot.wakeupCount = item.wakeupCount;
        snapshot.invocationDepth = static_cast<uint32_t>(item.invocations.size());
        next.threads.push_back(snapshot);
    }
    std::sort(next.threads.begin(), next.threads.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    next.semaphores.reserve(m_semaphores.size());
    for (const auto &[id, item] : m_semaphores)
    {
        next.semaphores.push_back(EeSemaphoreSnapshot{id,
                                                      item.count,
                                                      item.maxCount,
                                                      static_cast<uint32_t>(item.waiters.size())});
    }
    std::sort(next.semaphores.begin(), next.semaphores.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    next.eventFlags.reserve(m_eventFlags.size());
    for (const auto &[id, item] : m_eventFlags)
    {
        next.eventFlags.push_back(EeEventFlagSnapshot{id,
                                                      item.bits,
                                                      item.initBits,
                                                      item.attr,
                                                      static_cast<uint32_t>(item.waiters.size())});
    }
    std::sort(next.eventFlags.begin(), next.eventFlags.end(), [](const auto &left, const auto &right)
              { return left.id < right.id; });
    {
        std::lock_guard lock(m_snapshotMutex);
        m_snapshot = std::move(next);
    }
}

void EeScheduler::assertExecutor() const
{
    assert(m_executorThread == std::this_thread::get_id());
}

int EeScheduler::allocateThreadId()
{
    for (int attempts = 0; attempts <= kLastThreadId - kFirstThreadId; ++attempts)
    {
        const int candidate = m_nextThreadId;
        m_nextThreadId = candidate == kLastThreadId ? kFirstThreadId : candidate + 1;
        if (!m_threads.contains(candidate))
        {
            return candidate;
        }
    }
    return 0;
}

GuestThread &EeScheduler::acquireInvocationThread()
{
    for (auto &[id, candidate] : m_threads)
    {
        if (id < 0 && candidate.status == EeThreadStatus::Dormant && candidate.invocations.empty())
        {
            return candidate;
        }
    }

    GuestThread dispatcher{};
    dispatcher.id = m_nextInvocationThreadId--;
    dispatcher.initialPriority = 0;
    dispatcher.currentPriority = 0;
    dispatcher.status = EeThreadStatus::Dormant;
    return m_threads.emplace(dispatcher.id, std::move(dispatcher)).first->second;
}

void EeScheduler::enqueueReady(GuestThread &item, bool front)
{
    assert(item.currentPriority >= 0 && item.currentPriority < kPriorityCount);
    item.status = EeThreadStatus::Ready;
    auto &queue = m_readyQueues[item.currentPriority];
    if (front)
    {
        queue.push_front(item.id);
    }
    else
    {
        queue.push_back(item.id);
    }
}

void EeScheduler::removeReady(GuestThread &item)
{
    if (item.status != EeThreadStatus::Ready)
    {
        return;
    }
    auto &queue = m_readyQueues[item.currentPriority];
    auto it = std::find(queue.begin(), queue.end(), item.id);
    assert(it != queue.end());
    queue.erase(it);
}

GuestThread *EeScheduler::selectReady()
{
    for (auto &queue : m_readyQueues)
    {
        if (queue.empty())
        {
            continue;
        }
        const int id = queue.front();
        queue.pop_front();
        GuestThread *selected = thread(id);
        assert(selected != nullptr);
        assert(selected->status == EeThreadStatus::Ready);
        return selected;
    }
    return nullptr;
}

void EeScheduler::makeRunning(GuestThread &item)
{
    assert(m_currentThreadId == 0);
    assert(item.status == EeThreadStatus::Ready);
    item.status = EeThreadStatus::Running;
    m_currentThreadId = item.id;
    if (ps2x_eeprof::g_enabled)
        ++ps2x_eeprof::g_contextSwitches;
    renewTimeSlice();
}

void EeScheduler::makeDormant(GuestThread &item)
{
    removeReady(item);
    removeFromWaitObject(item);
    item.status = EeThreadStatus::Dormant;
    item.wait = {};
    item.resumeCompletion = {};
    item.suspendCount = 0;
    item.wakeupCount = 0;
    item.invocations.clear();
}

void EeScheduler::removeFromWaitObject(GuestThread &item)
{
    const int id = item.id;
    if (item.wait.reason == EeWaitReason::Semaphore)
    {
        const int objectId = std::get<EeSemaphoreWait>(item.wait.payload).id;
        if (EeSemaphore *object = semaphore(objectId))
        {
            auto it = std::find(object->waiters.begin(), object->waiters.end(), id);
            if (it != object->waiters.end())
            {
                object->waiters.erase(it);
            }
        }
    }
    else if (item.wait.reason == EeWaitReason::EventFlag)
    {
        const int objectId = std::get<EeEventFlagWait>(item.wait.payload).id;
        if (EeEventFlag *object = eventFlag(objectId))
        {
            auto it = std::find(object->waiters.begin(), object->waiters.end(), id);
            if (it != object->waiters.end())
            {
                object->waiters.erase(it);
            }
        }
    }
    item.wait = {};
}

void EeScheduler::blockCurrent(EeWaitState wait)
{
    GuestThread *self = currentThread();
    assert(self != nullptr);
    self->wait = std::move(wait);
    self->status = self->suspendCount == 0 ? EeThreadStatus::Waiting : EeThreadStatus::WaitingSuspended;
    m_currentThreadId = 0;
    publishSnapshot();
    throw EeDispatcherTransfer{};
}

void EeScheduler::makeReady(GuestThread &item, int result, bool interruptSafe)
{
    auto completion = std::move(item.wait.completion);
    item.wait = {};
    setReturnS32(&item.activeContext(), result);
    item.resumeCompletion = std::move(completion);
    if (item.suspendCount != 0)
    {
        item.status = EeThreadStatus::Suspended;
        return;
    }
    enqueueReady(item);
    requestPreemptionIfHigher(item, interruptSafe);
}

void EeScheduler::requestPreemptionIfHigher(const GuestThread &readyThread, bool interruptSafe)
{
    const GuestThread *running = currentThread();
    if (!running || readyThread.currentPriority >= running->currentPriority)
    {
        return;
    }
    m_rescheduleRequested = true;
    if (interruptSafe || m_insideInterrupt)
    {
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

void EeScheduler::applyPendingPreemption()
{
    if (!m_rescheduleRequested)
    {
        return;
    }
    if (m_currentThreadId == 0)
    {
        m_rescheduleRequested = false;
        m_timeSliceExpired = false;
        return;
    }
    GuestThread *self = currentThread();
    assert(self != nullptr);
    if (ps2x_eeprof::g_enabled)
        ++ps2x_eeprof::g_preemptions;
    enqueueReady(*self, !m_timeSliceExpired);
    m_currentThreadId = 0;
    m_rescheduleRequested = false;
    m_timeSliceExpired = false;
}

void EeScheduler::processPendingEvents()
{
    assertExecutor();
    if (ps2x_eeprof::g_enabled)
        ps2x_eeprof::report(m_vsyncTick, m_eeCycle, m_rdram);
    // The guest comes back here ~100,000 times a second, before and after each piece of guest code, and nearly always nothing
    // has happened: everything below sets m_checkpointPending when it has work. A VBlank that is overdue in host time only
    // (PS2X_VSYNC_CATCHUP) is seen by checkpointDueSlow and by every 32nd call here.
    if (g_quickEvents && (++g_quickEventCalls & 31u) != 0u && !m_checkpointPending.load(std::memory_order_acquire) &&
        !m_stopRequested.load(std::memory_order_acquire) && !m_dmacDrainPending && m_pendingEeTimerInterrupts == 0u &&
        !((m_enabledIntcMask & kVBlankMask) != 0u && g_frameTimer.due()))
    {
        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
        if (nextEventCycle == 0u || m_eeCycle < nextEventCycle)
        {
            applyPendingPreemption();
            return;
        }
    }
    if ((m_enabledIntcMask & kVBlankMask) != 0u && g_frameTimer.due()) // the game holds back a flip with the VBlank interrupt
    {
        g_frameTimer.armed = false;
        if (m_runtime.hasFunction(g_frameTimer.pc))
        {
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::Interrupt;
            invocation.context.pc = g_frameTimer.pc;
            SET_GPR_U32(&invocation.context, 4, g_frameTimer.a0);
            SET_GPR_U32(&invocation.context, 28, g_frameTimer.gp);
            SET_GPR_U32(&invocation.context, 29, 0u);
            SET_GPR_U32(&invocation.context, 31, 0u);
            queueInvocation(std::move(invocation));
            g_frameTimer.queued = true;
        }
    }
    processDueDeadlines();
    if (m_dmacDrainPending)
    {
        m_dmacDrainPending = false;
        m_runtime.drainCompletedDmacHandlers(m_rdram);
    }
    const uint32_t timerInterrupts = m_pendingEeTimerInterrupts;
    m_pendingEeTimerInterrupts = 0u;
    for (uint32_t timer = 0u; timer < 4u; ++timer)
    {
        if ((timerInterrupts & (1u << timer)) != 0u)
        {
            dispatchIrq(false, 9u + timer);
        }
    }
    // Take the queue and leave the spare (empty, with capacity) in its place; give the buffer back afterwards.
    // A nested call takes the spare as it is then (possibly without capacity), which is only slower.
    std::vector<EeEvent> pending = std::move(m_eventsSpare);
    pending.clear();
    {
        std::lock_guard lock(m_eventMutex);
        pending.swap(m_events);
    }
    for (const EeEvent &event : pending)
    {
        processEvent(event);
    }
    pending.clear();
    m_eventsSpare = std::move(pending);

    {
        std::lock_guard lock(m_eventMutex);
        const uint64_t nextEventCycle = m_nextDeadlineCycle.load(std::memory_order_acquire);
        const bool cycleEventDue = nextEventCycle != 0u && m_eeCycle >= nextEventCycle;
        const bool pendingWork = !m_events.empty() || cycleEventDue || m_stopRequested.load(std::memory_order_acquire);
        m_checkpointPending.store(pendingWork, std::memory_order_release);
    }
    applyPendingPreemption();
}

void EeScheduler::processDueDeadlines()
{
    std::chrono::steady_clock::time_point knownNow{}; // read a moment ago: good enough for the first look below
    if (ps2x_eeprof::g_vsyncCatchup && ps2x_eeprof::catchupAllowed(m_rdram))
    {
        // A VBlank overdue in host time while the guest has not yet run its cycles: move the
        // EE clock (timers, IOP) to it, as waitForEvent does when idle.
        uint64_t catchupTo = 0u;
        {
            std::lock_guard lock(m_eventMutex);
            const auto now = std::chrono::steady_clock::now();
            knownNow = now;
            for (const ScheduledEvent &item : m_deadlines)
            {
                if (item.event.type == EeEventType::VBlankStart && item.deadlineCycle > m_eeCycle &&
                    now - item.hostDeadline >= kCatchupSlack)
                {
                    catchupTo = std::max(catchupTo, item.deadlineCycle);
                }
            }
        }
        if (catchupTo > m_eeCycle)
        {
            knownNow = {}; // the sound processor runs now, which takes time
            uint64_t remaining = catchupTo - m_eeCycle;
            if (ps2x_eeprof::g_enabled)
            {
                ++ps2x_eeprof::g_catchups;
                ps2x_eeprof::g_catchupCycles += remaining;
            }
            while (remaining > 0u)
            {
                const uint32_t step = static_cast<uint32_t>(std::min<uint64_t>(remaining, std::numeric_limits<uint32_t>::max()));
                accountCycles(step);
                remaining -= step;
            }
        }
    }

    for (;;)
    {
        std::vector<ScheduledEvent> due;
        std::chrono::steady_clock::time_point pacingDeadline{};
        {
            std::unique_lock lock(m_eventMutex);
            const auto now = knownNow != std::chrono::steady_clock::time_point{} ? knownNow : std::chrono::steady_clock::now();
            knownNow = {};
            // PS2X_VSYNC_CATCHUP: only VBlankStart is paced to the host clock. Events inside a frame (VBlankEnd,
            // DMAC, alarms) fire as soon as their guest cycle is reached, as on the console; waiting for their host
            // time stalled the EE ~15% of gameplay while the game was already behind real time (12-12 sampler).
            const auto hostTime = [](const ScheduledEvent &item)
            {
                return (ps2x_eeprof::g_vsyncCatchup && item.event.type != EeEventType::VBlankStart)
                           ? std::chrono::steady_clock::time_point::min()
                           : item.hostDeadline;
            };
            for (const ScheduledEvent &item : m_deadlines)
            {
                if (item.deadlineCycle <= m_eeCycle &&
                    (pacingDeadline == std::chrono::steady_clock::time_point{} ||
                     hostTime(item) < pacingDeadline))
                {
                    pacingDeadline = hostTime(item);
                }
            }

            if (pacingDeadline == std::chrono::steady_clock::time_point{})
            {
                updateNextDeadline();
                return;
            }

            if (now < pacingDeadline)
            {
                ps2x_eeprof::Scope paceScope(ps2x_eeprof::kPace);
                // ps2x_framepace: guest code that is ahead of the host clock sleeps here, and a finished picture may have to be
                // shown before that sleep ends (waitForEvent does the same for an idle guest).
                auto wakeTime = pacingDeadline;
                if (g_frameTimer.armed && (m_enabledIntcMask & kVBlankMask) != 0u)
                    wakeTime = std::min(wakeTime, std::chrono::steady_clock::time_point{std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                      std::chrono::nanoseconds(g_frameTimer.hostNs))});
                // Its function waits for its turn or is running: no sleep until it has returned. What is due in guest cycles only would
                // stop it at every check, so the next look comes a little later.
                const GuestThread *running = currentThread();
                g_frameTimer.queued = g_frameTimer.queued && (!m_pendingInvocations.empty() || (running != nullptr && !running->invocations.empty()));
                if (g_frameTimer.queued)
                {
                    updateNextDeadline();
                    m_nextDeadlineCycle.store(m_eeCycle + kFrameTimerTurnCycles, std::memory_order_release);
                    return;
                }
                m_eventCv.wait_until(lock, wakeTime, [this]()
                                     { return !m_events.empty() ||
                                              m_stopRequested.load(std::memory_order_acquire); });
                if (wakeTime < pacingDeadline || !m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
                {
                    updateNextDeadline(); // still due: the next check comes back here
                    return;
                }
            }

            const auto pacedNow = std::chrono::steady_clock::now();
            auto firstFuture = std::partition(m_deadlines.begin(), m_deadlines.end(),
                                              [this, pacedNow, &hostTime](const ScheduledEvent &item)
                                              { return item.deadlineCycle <= m_eeCycle &&
                                                       hostTime(item) <= pacedNow; });
            due.insert(due.end(),
                       std::make_move_iterator(m_deadlines.begin()),
                       std::make_move_iterator(firstFuture));
            m_deadlines.erase(m_deadlines.begin(), firstFuture);
            updateNextDeadline();
        }

        std::sort(due.begin(), due.end(), [](const ScheduledEvent &left, const ScheduledEvent &right)
                  {
                      if (left.deadlineCycle != right.deadlineCycle)
                      {
                          return left.deadlineCycle < right.deadlineCycle;
                      }
                      if (left.event.type != right.event.type)
                      {
                          return left.event.type < right.event.type;
                      }
                      if (left.event.id != right.event.id)
                      {
                          return left.event.id < right.event.id;
                      }
                      return left.sequence < right.sequence; });

        if (due.empty())
        {
            return;
        }

        for (ScheduledEvent &scheduled : due)
        {
            if (scheduled.event.type == EeEventType::VBlankStart)
            {
                // A vblank that fired more than a period late (the GS or EE fell behind real
                // time) is re-anchored to now. Chaining from the missed deadline would leave a
                // backlog of past deadlines that fire back-to-back once the load drops, running
                // the game faster than real time until the debt is repaid.
                const auto now = std::chrono::steady_clock::now();
                auto hostBase = scheduled.hostDeadline;
                if (now - scheduled.hostDeadline > kVBlankPeriod)
                {
                    // PS2X_VBLANK_BACKLOG: only the part beyond the limit is dropped. The EE clock jumps to each
                    // overdue VBlank (PS2X_VSYNC_CATCHUP), so the debt is repaid at once, not by running faster later.
                    // Not while a gate is set (movies): that debt comes almost without guest work in between, the movie
                    // player could not refill its 128 ms of sound in time, and the sound broke up and stayed late.
                    hostBase = (kVBlankBacklog.count() > 0 && ps2x_eeprof::g_vsyncCatchup &&
                                ps2x_eeprof::g_catchupGate.load(std::memory_order_relaxed) == nullptr)
                                   ? std::max<std::chrono::steady_clock::time_point>(scheduled.hostDeadline, now - kVBlankBacklog)
                                   : now;
                }
                if (ps2x_eeprof::g_enabled)
                {
                    // Lag = how long after its host deadline this VBlank fired. A large lag with
                    // the EE busy means the VBlank waited for guest cycles, not for real time.
                    const auto lag = std::chrono::duration_cast<std::chrono::nanoseconds>(now - scheduled.hostDeadline).count();
                    const uint64_t lagNs = lag > 0 ? static_cast<uint64_t>(lag) : 0u;
                    ++ps2x_eeprof::g_vblanks;
                    ps2x_eeprof::g_vblankLagNs += lagNs;
                    ps2x_eeprof::g_vblankMaxLagNs = std::max(ps2x_eeprof::g_vblankMaxLagNs, lagNs);
                    if (now - scheduled.hostDeadline > kVBlankPeriod)
                        ++ps2x_eeprof::g_vblankLate;
                }
                scheduleEvent(scheduled.deadlineCycle + kVBlankDurationCycles,
                              hostBase + kVBlankDuration,
                              EeEvent{EeEventType::VBlankEnd, 0, m_vsyncTick + 1u});
                scheduleEvent(scheduled.deadlineCycle + kVBlankPeriodCycles,
                              hostBase + kVBlankPeriod,
                              EeEvent{EeEventType::VBlankStart, 0, 0});
            }
            processEvent(scheduled.event);
        }
    }
}

void EeScheduler::processEvent(const EeEvent &event)
{
    switch (event.type)
    {
    case EeEventType::Stop:
        requestStop();
        break;
    case EeEventType::VBlankStart:
        // PS2X_VU1_ASYNC: VIF1/VU1 work kicked before this VBlank reaches the GS before the tick moves (the GS
        // thread captures the frame at the first command after the tick changes).
        // PS2X_VU1_ASYNC_VBLANK=lag only waits for the previous frame and queues a marker instead.
        ps2vif1async::onVBlank(&m_runtime.memory(), m_vsyncTick + 1u);
        ++m_vsyncTick;
        m_runtime.memory().gs().vsyncTick.store(m_vsyncTick, std::memory_order_release);
        if ((m_vsyncTick & 1u) != 0u)
        {
            m_runtime.memory().gs().csr.fetch_or(0x2000ull, std::memory_order_acq_rel);
        }
        else
        {
            m_runtime.memory().gs().csr.fetch_and(~0x2000ull, std::memory_order_acq_rel);
        }
        writeGuestU32(m_vsyncFlagAddress, 1u);
        if (m_vsyncTickAddress != 0u)
        {
            const uint32_t physical = m_vsyncTickAddress & 0x1FFFFFFFu;
            if (m_rdram && physical <= PS2_RAM_SIZE - sizeof(uint64_t))
            {
                std::memcpy(m_rdram + physical, &m_vsyncTick, sizeof(m_vsyncTick));
            }
        }
        m_vsyncFlagAddress = 0u;
        m_vsyncTickAddress = 0u;
        completeVSync(m_vsyncTick);
        if (m_gsVSyncCallback != 0u && m_runtime.hasFunction(m_gsVSyncCallback))
        {
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::GsCallback;
            invocation.context.pc = m_gsVSyncCallback;
            SET_GPR_U32(&invocation.context, 4, static_cast<uint32_t>(m_vsyncTick));
            SET_GPR_U32(&invocation.context, 28, m_gsVSyncCallbackGp);
            SET_GPR_U32(&invocation.context, 29, m_gsVSyncCallbackSp);
            SET_GPR_U32(&invocation.context, 31, 0u);
            queueInvocation(std::move(invocation));
        }
        dispatchIrq(false, 2u);
        break;
    case EeEventType::ExternalWake:
        completeExternalWait(event.id, event.value, KE_OK);
        break;
    case EeEventType::VBlankEnd:
        dispatchIrq(false, 3u);
        break;
    case EeEventType::Dmac:
        break;
    case EeEventType::Alarm:
    {
        auto it = m_alarms.find(static_cast<int>(event.id));
        if (it == m_alarms.end())
        {
            break;
        }
        const EeAlarm alarm = it->second;
        m_alarms.erase(it);
        GuestInvocation invocation{};
        invocation.kind = GuestInvocationKind::Alarm;
        invocation.context.pc = alarm.handler;
        SET_GPR_U32(&invocation.context, 4, static_cast<uint32_t>(alarm.id));
        SET_GPR_U32(&invocation.context, 5, static_cast<uint32_t>(alarm.ticks));
        SET_GPR_U32(&invocation.context, 6, alarm.argument);
        SET_GPR_U32(&invocation.context, 28, alarm.gp);
        SET_GPR_U32(&invocation.context, 29, 0u);
        SET_GPR_U32(&invocation.context, 31, 0u);
        queueInvocation(std::move(invocation));
        break;
    }
    }
}

void EeScheduler::finishEventWaiters(EeEventFlag &flag, bool interruptSafe)
{
    for (auto it = flag.waiters.begin(); it != flag.waiters.end();)
    {
        GuestThread *waiter = thread(*it);
        assert(waiter != nullptr);
        const EeEventFlagWait wait = std::get<EeEventFlagWait>(waiter->wait.payload);
        if (!eventCondition(flag.bits, wait.bits, wait.mode))
        {
            ++it;
            continue;
        }
        const uint32_t observed = flag.bits;
        writeGuestU32(wait.resultAddress, observed);
        if ((wait.mode & WEF_CLEAR_ALL) != 0u)
        {
            flag.bits = 0;
        }
        else if ((wait.mode & WEF_CLEAR) != 0u)
        {
            flag.bits &= ~wait.bits;
        }
        it = flag.waiters.erase(it);
        makeReady(*waiter, KE_OK, interruptSafe);
    }
}

bool EeScheduler::eventCondition(uint32_t current, uint32_t requested, uint32_t mode)
{
    return (mode & WEF_OR) != 0u ? (current & requested) != 0u
                                 : (current & requested) == requested;
}

int EeScheduler::waitObjectId(const EeWaitState &wait)
{
    switch (wait.reason)
    {
    case EeWaitReason::Semaphore:
        return std::get<EeSemaphoreWait>(wait.payload).id;
    case EeWaitReason::EventFlag:
        return std::get<EeEventFlagWait>(wait.payload).id;
    default:
        return 0;
    }
}

void EeScheduler::writeGuestU32(uint32_t address, uint32_t value)
{
    if (address == 0u)
    {
        return;
    }
    const uint32_t physical = address & 0x1FFFFFFFu;
    if (!m_rdram || physical > PS2_RAM_SIZE - sizeof(value))
    {
        return;
    }
    std::memcpy(m_rdram + physical, &value, sizeof(value));
}

void ps2x_framepace::armTimer(uint32_t pc, uint32_t a0, uint32_t gp, int64_t hostNs) noexcept
{
    EeScheduler::settle(); // the checks look at the host clock from now on
    g_frameTimer.armed = true;
    g_frameTimer.pc = pc;
    g_frameTimer.a0 = a0;
    g_frameTimer.gp = gp;
    g_frameTimer.hostNs = hostNs;
}

bool ps2x_framepace::timerArmed() noexcept
{
    return g_frameTimer.armed;
}

int64_t ps2x_framepace::hostNowNs() noexcept
{
    return static_cast<int64_t>(ps2x_eeprof::nowNs());
}

bool ps2x_framepace::present(PS2Runtime &runtime)
{
    return ps2vif1async::onFlip(&runtime.memory());
}

void ps2x_framepace::setCycleRate(uint32_t percent) noexcept
{
    EeScheduler::settle(); // the next check takes the long way and the new rate
    g_eeCycleRate = percent == 0u ? g_eeCycleRateSetting : std::clamp<uint32_t>(percent, 100u, 1000u);
    g_cycleRateChanged = true;
}

void ps2x_framepace::setWindowRate(int fps) noexcept
{
    g_windowRate.store(fps, std::memory_order_relaxed);
}

int ps2x_framepace::windowRate() noexcept
{
    return g_windowRate.load(std::memory_order_relaxed);
}

void EeScheduler::waitForEvent()
{
    if (ps2x_eeprof::g_enabled)
        ps2x_eeprof::report(m_vsyncTick, m_eeCycle, m_rdram, true);
    ps2x_eeprof::Scope idleScope(ps2x_eeprof::kIdle);
    std::unique_lock lock(m_eventMutex);
    if (!m_events.empty() || m_stopRequested.load(std::memory_order_acquire))
    {
        return;
    }
    settleBatch();
    const uint64_t timerCycles = m_runtime.memory().cyclesUntilNextEeTimerInterrupt();
    const bool hasTimerDeadline = timerCycles != std::numeric_limits<uint64_t>::max();
    if (m_deadlines.empty() && !hasTimerDeadline)
    {
        m_eventCv.wait(lock, [this]()
                       { return !m_events.empty() || m_stopRequested.load(std::memory_order_acquire); });
        return;
    }

    uint64_t deadlineCycle = 0u;
    auto hostDeadline = std::chrono::steady_clock::time_point::max();
    if (!m_deadlines.empty())
    {
        const auto next = std::min_element(m_deadlines.begin(), m_deadlines.end(),
                                           [](const ScheduledEvent &left, const ScheduledEvent &right)
                                           {
                                               if (left.deadlineCycle != right.deadlineCycle)
                                               {
                                                   return left.deadlineCycle < right.deadlineCycle;
                                               }
                                               return left.sequence < right.sequence;
                                           });
        deadlineCycle = next->deadlineCycle;
        hostDeadline = next->hostDeadline;
    }
    if (hasTimerDeadline)
    {
        const auto timerHostDeadline = std::chrono::steady_clock::now() + eeCyclesToHostDuration(timerCycles);
        if (timerHostDeadline < hostDeadline)
        {
            deadlineCycle = m_eeCycle + timerCycles;
            hostDeadline = timerHostDeadline;
        }
    }

    if (g_frameTimer.armed && (m_enabledIntcMask & kVBlankMask) != 0u) // ps2x_framepace: up to the picture's time, and the EE clock by as much
    {
        const auto start = std::chrono::steady_clock::now();
        const std::chrono::steady_clock::time_point pictureTime{std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::nanoseconds(g_frameTimer.hostNs))};
        if (pictureTime < hostDeadline)
        {
            if (m_eventCv.wait_until(lock, pictureTime, [this]()
                                     { return !m_events.empty() || m_stopRequested.load(std::memory_order_acquire); }))
                return;
            lock.unlock();
            const auto waited = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
            const uint64_t left = deadlineCycle > m_eeCycle ? deadlineCycle - m_eeCycle : 0u;
            accountCycles(static_cast<uint32_t>(std::min<uint64_t>(left, static_cast<uint64_t>(static_cast<double>(waited) * 0.294912))));
            m_checkpointPending.store(true, std::memory_order_release);
            return;
        }
    }
    const bool signaled = m_eventCv.wait_until(lock, hostDeadline, [this]()
                                               { return !m_events.empty() ||
                                                        m_stopRequested.load(std::memory_order_acquire); });
    if (!signaled)
    {
        const uint64_t elapsed = deadlineCycle > m_eeCycle ? deadlineCycle - m_eeCycle : 0u;
        lock.unlock();
        uint64_t remaining = elapsed;
        while (remaining > 0u)
        {
            const uint32_t step = static_cast<uint32_t>(std::min<uint64_t>(remaining, std::numeric_limits<uint32_t>::max()));
            accountCycles(step);
            remaining -= step;
        }
        m_checkpointPending.store(true, std::memory_order_release);
    }
}

void EeScheduler::scheduleEvent(uint64_t deadlineCycle,
                                std::chrono::steady_clock::time_point hostDeadline,
                                EeEvent event)
{
    {
        std::lock_guard lock(m_eventMutex);
        m_deadlines.push_back(ScheduledEvent{deadlineCycle, hostDeadline, event, ++m_eventSequence});
        updateNextDeadline();
        if (event.type == EeEventType::VBlankStart && ps2x_eeprof::g_vsyncCatchup)
        {
            const auto overdue = hostDeadline + kCatchupSlack;
            ps2x_eeprof::g_catchupHostDeadlineNs.store(
                static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(overdue.time_since_epoch()).count()),
                std::memory_order_relaxed);
        }
    }
    m_eventCv.notify_one();
}

void EeScheduler::updateNextDeadline()
{
    m_batchLimit = 0u; // the next check works out again how far the next event is
    if (m_deadlines.empty())
    {
        m_nextDeadlineCycle.store(0u, std::memory_order_release);
        return;
    }
    const auto it = std::min_element(m_deadlines.begin(), m_deadlines.end(),
                                     [](const ScheduledEvent &left, const ScheduledEvent &right)
                                     {
                                         if (left.deadlineCycle != right.deadlineCycle)
                                         {
                                             return left.deadlineCycle < right.deadlineCycle;
                                         }
                                         return left.sequence < right.sequence;
                                     });
    m_nextDeadlineCycle.store(it->deadlineCycle, std::memory_order_release);
}

bool EeScheduler::hasReadyAtOrAbovePriority(int priority) const
{
    const int last = std::clamp(priority, 0, kPriorityCount - 1);
    for (int p = 0; p <= last; ++p)
    {
        if (!m_readyQueues[static_cast<size_t>(p)].empty())
        {
            return true;
        }
    }
    return false;
}

void EeScheduler::renewTimeSlice()
{
    m_sliceEndCycle = m_eeCycle + kDefaultTimeSliceCycles;
    m_timeSliceExpired = false;
}

void EeScheduler::copyMainContextToRuntime()
{
    const GuestThread *main = thread(kMainThreadId);
    if (main)
    {
        m_runtime.m_cpuContext = main->context;
    }
}

void EeScheduler::publishDebugContext(const R5900Context &context)
{
    m_runtime.m_debugPc.store(context.pc, std::memory_order_relaxed);
    m_runtime.m_debugRa.store(getRegU32(&context, 31), std::memory_order_relaxed);
    m_runtime.m_debugSp.store(getRegU32(&context, 29), std::memory_order_relaxed);
    m_runtime.m_debugGp.store(getRegU32(&context, 28), std::memory_order_relaxed);
}

void EeScheduler::publishIdleDebugContext()
{
    // Temporary IRQ/RPC/alarm invocations deliberately return to PC=0. Once
    // the scheduler is idle, show a real EE thread context instead of leaving
    // the debugger pinned to that completed dispatcher frame.
    const GuestThread *selected = thread(kMainThreadId);
    if (!selected)
    {
        for (const auto &[id, candidate] : m_threads)
        {
            if (id > 0 && candidate.status != EeThreadStatus::Dormant)
            {
                selected = &candidate;
                break;
            }
        }
    }

    if (selected)
    {
        publishDebugContext(selected->activeContext());
    }
}
