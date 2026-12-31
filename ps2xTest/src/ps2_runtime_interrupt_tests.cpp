#include "MiniTest.h"
#include "ps2_runtime.h"
#include "ps2_syscalls.h"
#include "runtime/ee_catchup_gate.h"
#include "runtime/ee_checkpoint_hold.h"
#include "runtime/ee_frame_pace.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace ps2_syscalls;

namespace
{
    constexpr int KE_OK = 0;
    constexpr int KE_EVF_COND = -421;

    constexpr uint32_t WEF_OR = 1u;
    constexpr uint32_t WEF_CLEAR = 0x10u;
    constexpr uint32_t WEF_CLEAR_ALL = 0x20u;

    struct Ps2EventFlagInfo
    {
        uint32_t attr;
        uint32_t option;
        uint32_t initBits;
        uint32_t currBits;
        int32_t numThreads;
        int32_t reserved1;
        int32_t reserved2;
    };

    static_assert(sizeof(Ps2EventFlagInfo) == 28u, "Unexpected Ps2EventFlagInfo layout.");

    struct TestEnv
    {
        std::vector<uint8_t> rdram;
        PS2Runtime runtime;

        TestEnv() : rdram(PS2_RAM_SIZE, 0u)
        {
        }
    };

    std::atomic<uint32_t> g_lastIntcArg{0u};
    constexpr uint32_t kIdleVSyncWaitPc = 0x00160000u;
    constexpr uint32_t kVSyncWaitPc = 0x00160100u;
    constexpr uint32_t kVSyncResumePc = 0x00160110u;
    constexpr uint32_t kIrqWaitPc = 0x00160200u;
    constexpr uint32_t kIrqResumePc = 0x00160210u;
    constexpr uint32_t kIntcHandlerPc = 0x00160220u;
    constexpr uint32_t kIrqStackWaitPc = 0x00160230u;
    constexpr uint32_t kIrqStackResumePc = 0x00160240u;
    constexpr uint32_t kIrqStackHandlerPc = 0x00160250u;
    constexpr uint32_t kIrqRegistrationSp = 0x001E0000u;
    constexpr uint32_t kIrqRegistrationGuardAddr = kIrqRegistrationSp - 16u;
    constexpr uint32_t kISemaWaitPc = 0x00160300u;
    constexpr uint32_t kISemaResumePc = 0x00160310u;
    constexpr uint32_t kISemaDriverPc = 0x00160320u;
    constexpr uint32_t kISemaHandlerPc = 0x00160330u;
    constexpr uint32_t kEventWaitPc = 0x00160400u;
    constexpr uint32_t kEventResumePc = 0x00160410u;
    constexpr uint32_t kEventProducerPc = 0x00160420u;
    constexpr uint32_t kTimer2WaitPc = 0x00160500u;
    constexpr uint32_t kTimer2ResumePc = 0x00160510u;
    constexpr uint32_t kTimer2HandlerPc = 0x00160520u;
    constexpr uint32_t kInvocationQueuePc = 0x00160530u;
    constexpr uint32_t kInvocationQueueResumePc = 0x00160540u;
    constexpr uint32_t kInvocationQueueHandlerPc = 0x00160550u;
    constexpr uint32_t kCatchupSpinPc = 0x00160560u;
    constexpr uint32_t kHostCallPc = 0x00160570u;
    constexpr uint32_t kHostCallReturnPc = 0x00160580u;
    constexpr uint32_t kHostFunctionPc = 0x00160590u;
    constexpr uint32_t kHeldTimerPc = 0x001605A0u;
    constexpr uint32_t kHeldTimerNextPc = 0x001605B0u;
    constexpr uint32_t kHeldTimerEndPc = 0x001605C0u;
    constexpr uint32_t kHeldTimerHandlerPc = 0x001605D0u;

    constexpr uint32_t kTimer2Count = 0x10001000u;
    constexpr uint32_t kTimer2Mode = 0x10001010u;
    constexpr uint32_t kTimer2Compare = 0x10001020u;
    constexpr uint32_t kTimerModeBusClockDiv256 = 2u;
    constexpr uint32_t kTimerModeCue = 1u << 7u;
    constexpr uint32_t kTimerModeCmpe = 1u << 8u;
    constexpr uint32_t kTimerModeEquf = 1u << 10u;

    constexpr uint32_t kVSyncFlagAddr = 0x1800u;
    constexpr uint32_t kVSyncTickAddr = 0x1810u;
    constexpr uint32_t kEventResultAddr = 0x1820u;
    constexpr uint32_t kCatchupGateAddr = 0x1830u;

    std::vector<int> g_dispatchTrace;
    int g_testSemaphoreId = 0;
    int g_testEventFlagId = 0;
    int32_t g_resumedResult = 0;
    uint32_t g_vsyncFlag = 0;
    uint64_t g_vsyncTick = 0;
    uint64_t g_vsyncCsr = 0;
    std::atomic<bool> g_timer2Resumed{false};
    uint32_t g_irqObservedSp = 0u;
    uint32_t g_invocationQueueRuns = 0u;
    uint32_t g_invocationQueueSp = 0u;
    bool g_invocationQueueSpChanged = false;

    // Loop passes in each half of schedulerCatchupSpin: 32 cycles each, so both halves together are a tenth of a VBlank
    // period, and at least 8 looks at the host clock in each. A VBlank can only come from catch-up.
    constexpr uint32_t kCatchupSpins = 8192u;
    uint32_t g_catchupSpins = 0u;
    uint32_t g_catchupEntries = 0u;
    uint32_t g_catchupGateCalls = 0u;
    uint32_t g_catchupHalfEntries = 0u;
    uint64_t g_catchupHalfTick = 0u;
    uint64_t g_catchupEndTick = 0u;

    uint32_t g_hostFunctionCalls = 0u;
    bool g_hostCallPaused = false;
    bool g_hostCallReturned = false;
    bool g_dueAfterHold = false;
    uint32_t g_heldTimerIrqs = 0u;       // how often the handler ran
    uint32_t g_heldTimerDueInside = 0u;  // checks in the short hold that answered "due"
    uint32_t g_heldTimerIrqsNext = 0u;   // when the thread went on after the short hold
    uint32_t g_heldTimerChecks = 0u;     // of the hold without end until one answered "due"
    uint32_t g_heldTimerIrqsEnd = 0u;

    void setRegU32(R5900Context &ctx, int reg, uint32_t value)
    {
        ctx.r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(value));
    }

    int32_t getRegS32(const R5900Context &ctx, int reg)
    {
        return static_cast<int32_t>(::getRegU32(&ctx, reg));
    }

    bool callSyscall(uint32_t syscallNumber, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        return dispatchNumericSyscall(syscallNumber, rdram, ctx, runtime);
    }

    void writeGuestU32(uint8_t *rdram, uint32_t addr, uint32_t value)
    {
        std::memcpy(rdram + addr, &value, sizeof(value));
    }

    uint32_t readGuestU32(const uint8_t *rdram, uint32_t addr)
    {
        uint32_t value = 0;
        std::memcpy(&value, rdram + addr, sizeof(value));
        return value;
    }

    uint64_t readGuestU64(const uint8_t *rdram, uint32_t addr)
    {
        uint64_t value = 0;
        std::memcpy(&value, rdram + addr, sizeof(value));
        return value;
    }

    template <typename Predicate>
    bool waitUntil(Predicate pred, std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (pred())
            {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return pred();
    }

    void cleanupRuntime(TestEnv &env)
    {
        env.runtime.requestStop();
    }

    void idleVSyncWait(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        WaitVSyncTick(rdram, ctx, runtime, -1);
    }

    void schedulerVSyncWait(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        EeScheduler &scheduler = runtime->eeScheduler();
        scheduler.setVSyncFlag(kVSyncFlagAddr, kVSyncTickAddr);
        ctx->pc = kVSyncResumePc;
        scheduler.waitVSync(scheduler.currentVSyncTick());
    }

    void schedulerVSyncResume(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_vsyncFlag = readGuestU32(rdram, kVSyncFlagAddr);
        g_vsyncTick = readGuestU64(rdram, kVSyncTickAddr);
        g_vsyncCsr = runtime->memory().gs().csr.load(std::memory_order_acquire);
        g_resumedResult = getRegS32(*ctx, 2);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void schedulerIntcHandler(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        g_dispatchTrace.push_back(2);
        g_lastIntcArg.store(getRegU32(ctx, 5), std::memory_order_relaxed);
        ctx->pc = 0u;
    }

    void schedulerIrqWait(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(1);
        EeScheduler &scheduler = runtime->eeScheduler();
        scheduler.addIrqHandler(false, 2u, kIntcHandlerPc, true, 0xCAFEu, 0u, 0u);
        ctx->pc = kIrqResumePc;
        scheduler.waitVSync(scheduler.currentVSyncTick());
    }

    void schedulerIrqResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(3);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void schedulerIrqStackHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        g_irqObservedSp = getRegU32(ctx, 29);
        const uint64_t clobber = 0u;
        std::memcpy(rdram + g_irqObservedSp - sizeof(clobber), &clobber, sizeof(clobber));
        ctx->pc = 0u;
    }

    void schedulerIrqStackWait(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        EeScheduler &scheduler = runtime->eeScheduler();
        scheduler.addIrqHandler(false,
                                2u,
                                kIrqStackHandlerPc,
                                true,
                                0u,
                                0u,
                                kIrqRegistrationSp);
        ctx->pc = kIrqStackResumePc;
        scheduler.waitVSync(scheduler.currentVSyncTick());
    }

    void schedulerIrqStackResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void schedulerISemaHandler(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(3);
        runtime->eeScheduler().signalSemaphore(g_testSemaphoreId, true);
        g_dispatchTrace.push_back(4);
        ctx->pc = 0u;
    }

    void schedulerISemaDriver(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(2);
        ctx->pc = 0u;
        runtime->eeScheduler().dispatchIrq(true, 5u);
    }

    void schedulerISemaWait(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(1);
        EeScheduler &scheduler = runtime->eeScheduler();
        g_testSemaphoreId = scheduler.createSemaphore(0, 1, 0u, 0u);
        scheduler.addIrqHandler(true, 5u, kISemaHandlerPc, true, 0u, 0u, 0u);

        EeThreadCreateParams driver{};
        driver.entry = kISemaDriverPc;
        driver.stack = 0x1C000u;
        driver.stackSize = 0x1000u;
        driver.priority = 10;
        const int driverId = scheduler.createThread(driver);
        scheduler.startThread(driverId, 0u, *ctx, false);

        ctx->pc = kISemaResumePc;
        scheduler.waitSemaphore(g_testSemaphoreId);
    }

    void schedulerISemaResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(5);
        g_resumedResult = getRegS32(*ctx, 2);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void schedulerEventProducer(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(2);
        ctx->pc = 0u;
        runtime->eeScheduler().setEventFlag(g_testEventFlagId, 0x6u, false);
        runtime->eeScheduler().transferIfRequested(false);
    }

    void schedulerEventWait(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(1);
        EeScheduler &scheduler = runtime->eeScheduler();
        g_testEventFlagId = scheduler.createEventFlag(0u, 0u, 0u);

        EeThreadCreateParams producer{};
        producer.entry = kEventProducerPc;
        producer.stack = 0x1D000u;
        producer.stackSize = 0x1000u;
        producer.priority = 10;
        const int producerId = scheduler.createThread(producer);
        scheduler.startThread(producerId, 0u, *ctx, false);

        ctx->pc = kEventResumePc;
        scheduler.waitEventFlag(g_testEventFlagId, 0x2u, WEF_OR | WEF_CLEAR, kEventResultAddr);
    }

    void schedulerEventResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(3);
        g_resumedResult = getRegS32(*ctx, 2);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void schedulerTimer2Handler(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(2);
        PS2Memory &memory = runtime->memory();
        memory.writeIORegister(kTimer2Mode, memory.readIORegister(kTimer2Mode) | kTimerModeEquf);
        runtime->eeScheduler().signalSemaphore(g_testSemaphoreId, true);
        ctx->pc = 0u;
    }

    void schedulerTimer2Wait(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(1);
        EeScheduler &scheduler = runtime->eeScheduler();
        g_testSemaphoreId = scheduler.createSemaphore(0, 1, 0u, 0u);
        scheduler.addIrqHandler(false, 11u, kTimer2HandlerPc, true, 0u, 0u, 0u);

        PS2Memory &memory = runtime->memory();
        memory.writeIORegister(kTimer2Count, 0u);
        memory.writeIORegister(kTimer2Compare, 8u);
        memory.writeIORegister(kTimer2Mode,
                               kTimerModeBusClockDiv256 | kTimerModeCue | kTimerModeCmpe | kTimerModeEquf);

        ctx->pc = kTimer2ResumePc;
        scheduler.waitSemaphore(g_testSemaphoreId);
    }

    void schedulerTimer2Resume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_dispatchTrace.push_back(3);
        g_resumedResult = getRegS32(*ctx, 2);
        g_timer2Resumed.store(true, std::memory_order_release);
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void schedulerInvocationQueueHandler(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        const uint32_t sp = getRegU32(ctx, 29);
        if (g_invocationQueueSp == 0u)
        {
            g_invocationQueueSp = sp;
        }
        else if (g_invocationQueueSp != sp)
        {
            g_invocationQueueSpChanged = true;
        }
        ++g_invocationQueueRuns;
        ctx->pc = 0u;
    }

    void schedulerQueueManyInvocations(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        constexpr uint32_t kInvocationCount = 96u;
        EeScheduler &scheduler = runtime->eeScheduler();
        for (uint32_t i = 0u; i < kInvocationCount; ++i)
        {
            GuestInvocation invocation{};
            invocation.kind = GuestInvocationKind::Interrupt;
            invocation.tag = i;
            invocation.context.pc = kInvocationQueueHandlerPc;
            setRegU32(invocation.context, 31, 0u);
            scheduler.queueInvocation(std::move(invocation));
        }
        ctx->pc = kInvocationQueueResumePc;
    }

    void schedulerInvocationQueueResume(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        ctx->pc = 0u;
        runtime->requestStop();
    }

    // Guest code that calls a host function just when a checkpoint is due, so the thread pauses on the call itself.
    void callHostFunctionAtCheckpoint(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setRegU32(*ctx, 31, kHostCallReturnPc);
        runtime->eeScheduler().postEvent({EeEventType::Dmac, 0u, 0u}); // asks for a checkpoint, does nothing else
        g_hostCallPaused = !runtime->dispatchGuestBranch(rdram, ctx, kHostFunctionPc, kHostCallPc, kHostCallReturnPc,
                                                         PS2Runtime::GuestBranchKind::DirectCall, "test call") &&
                           g_hostFunctionCalls == 0u;
    }

    // A host wrapper around a guest call: the checkpoint waits for the end of the hold.
    void callHostFunctionWithHold(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setRegU32(*ctx, 31, kHostCallReturnPc);
        runtime->eeScheduler().postEvent({EeEventType::Dmac, 0u, 0u});
        {
            const ps2x_checkpoint::Hold hold;
            g_hostCallPaused = !runtime->dispatchGuestBranch(rdram, ctx, kHostFunctionPc, kHostCallPc, kHostCallReturnPc,
                                                             PS2Runtime::GuestBranchKind::DirectCall, "held call");
        }
        g_dueAfterHold = runtime->eeCheckpointDue(); // returns to the scheduler, which goes on at pc = kHostCallReturnPc
    }

    // Like the handlers bound at run time: it does not touch pc.
    void hostFunctionWithoutPc(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        setRegU32(*ctx, 2, 0x1234u);
        if (++g_hostFunctionCalls == 100u)
        {
            runtime->requestStop(); // called over and over: give up
        }
    }

    void startHeldTimer(PS2Runtime *runtime)
    {
        PS2Memory &memory = runtime->memory();
        memory.writeIORegister(kTimer2Count, 0u);
        memory.writeIORegister(kTimer2Compare, 1u); // 512 cycles of the EE
        memory.writeIORegister(kTimer2Mode, kTimerModeBusClockDiv256 | kTimerModeCue | kTimerModeCmpe | kTimerModeEquf);
    }

    void heldTimerHandler(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        ++g_heldTimerIrqs;
        PS2Memory &memory = runtime->memory();
        memory.writeIORegister(kTimer2Mode, memory.readIORegister(kTimer2Mode) | kTimerModeEquf);
        ctx->pc = 0u;
    }

    // The timer comes in the middle of a hold of 400 checks (one hold lasts 512).
    void heldTimer(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        runtime->eeScheduler().addIrqHandler(false, 11u, kHeldTimerHandlerPc, true, 0u, 0u, 0u);
        startHeldTimer(runtime);
        {
            const ps2x_checkpoint::Hold hold;
            for (int i = 0; i < 400; ++i)
                g_heldTimerDueInside += runtime->eeCheckpointDue() ? 1u : 0u;
        }
        g_dueAfterHold = runtime->eeCheckpointDue();
        ctx->pc = kHeldTimerNextPc;
    }

    // A hold around code that does not end: it runs out.
    void heldTimerNext(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_heldTimerIrqsNext = g_heldTimerIrqs;
        startHeldTimer(runtime);
        {
            const ps2x_checkpoint::Hold hold;
            while (g_heldTimerChecks < 10000u && !runtime->eeCheckpointDue())
                ++g_heldTimerChecks;
        }
        ctx->pc = kHeldTimerEndPc;
    }

    void heldTimerEnd(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_heldTimerIrqsEnd = g_heldTimerIrqs;
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void hostCallReturned(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_hostCallReturned = ::getRegU32(ctx, 2) == 0x1234u;
        ctx->pc = 0u;
        runtime->requestStop();
    }

    // ps2x_framepace::armTimer: what the guest function of the timer saw, and when.
    constexpr uint32_t kFrameTimerPc = 0x001605D0u;
    constexpr uint32_t kFrameSpinPc = 0x001605E0u;
    bool g_frameTimerMasked = false;
    int64_t g_frameTimerRan = 0, g_frameTimerUnmasked = 0;
    uint32_t g_frameTimerRuns = 0u, g_frameTimerA0 = 0u, g_frameTimerGp = 0u, g_frameSpins = 0u;

    void frameTimerHandler(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        g_frameTimerRan = ps2x_framepace::hostNowNs();
        ++g_frameTimerRuns;
        g_frameTimerA0 = getRegU32(ctx, 4);
        g_frameTimerGp = getRegU32(ctx, 28);
        ctx->pc = 0u;
    }

    // Guest code that is busy until 10 ms after the handler ran, 300 ms at most. It lets the VBlank interrupt through after 30 ms.
    uint32_t g_frameAheadCycles = 0u; // the guest code begins with so many cycles at once: it is ahead of the host clock
    void frameTimerSpin(uint8_t *, R5900Context *ctx, PS2Runtime *runtime)
    {
        static int64_t s_start = 0;
        if (g_frameSpins++ == 0u)
        {
            s_start = ps2x_framepace::hostNowNs();
            if (g_frameAheadCycles != 0u)
                runtime->eeScheduler().accountCycles(g_frameAheadCycles);
            if (g_frameTimerMasked)
            {
                runtime->eeScheduler().setIrqCauseEnabled(false, 2u, false);
                ps2x_framepace::armTimer(kFrameTimerPc, 0x102u, 0u, 0);
            }
        }
        for (;;)
        {
            const int64_t now = ps2x_framepace::hostNowNs();
            if (g_frameTimerMasked && g_frameTimerUnmasked == 0 && now - s_start > 30'000'000)
            {
                g_frameTimerUnmasked = now;
                runtime->eeScheduler().setIrqCauseEnabled(false, 2u, true);
            }
            if ((g_frameTimerRuns != 0u && now - g_frameTimerRan > 10'000'000) || now - s_start > 300'000'000)
                break;
            if (runtime->eeCheckpointDue())
            {
                ctx->pc = kFrameSpinPc;
                return;
            }
        }
        ctx->pc = 0u;
        runtime->requestStop();
    }

    void resetFrameTimer(bool masked = false)
    {
        g_frameTimerMasked = masked;
        g_frameTimerRan = g_frameTimerUnmasked = 0;
        g_frameTimerRuns = g_frameTimerA0 = g_frameTimerGp = g_frameSpins = 0u;
    }

    bool catchupGateFromGuestWord(const uint8_t *rdram) noexcept
    {
        ++g_catchupGateCalls;
        return readGuestU32(rdram, kCatchupGateAddr) != 0u;
    }

    // A guest that is late: it uses 40 ms of host time (the first VBlank is due after 16.7) and almost no EE cycles, then
    // spins. Half-way through it notes the VBlank count and writes 1 to the word the gate reads.
    void schedulerCatchupSpin(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        EeScheduler &scheduler = runtime->eeScheduler();
        if (g_catchupEntries++ == 0u)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            setRegU32(*ctx, 31, kCatchupSpinPc);
            return; // back to the start, by way of the scheduler, which looks for due events first
        }
        while (g_catchupSpins < 2u * kCatchupSpins)
        {
            if (g_catchupSpins++ == kCatchupSpins)
            {
                g_catchupHalfTick = scheduler.currentVSyncTick();
                g_catchupHalfEntries = g_catchupEntries;
                writeGuestU32(rdram, kCatchupGateAddr, 1u);
            }
            if (scheduler.checkpointDue(EeScheduler::kGeneratedCheckpointCycles))
            {
                return;
            }
        }
        g_catchupEndTick = scheduler.currentVSyncTick();
        ctx->pc = 0u;
        runtime->requestStop();
    }

    // Catch-up and its gate are global to the process: put them back for the other tests.
    struct CatchupScope
    {
        EeScheduler &scheduler;
        const bool before;

        explicit CatchupScope(EeScheduler &target) : scheduler(target), before(target.vsyncCatchup())
        {
            scheduler.setVsyncCatchup(true); // before reset(), which schedules the first VBlank
            g_catchupSpins = 0u;
            g_catchupEntries = 0u;
            g_catchupGateCalls = 0u;
            g_catchupHalfEntries = 0u;
            g_catchupHalfTick = 0u;
            g_catchupEndTick = 0u;
        }

        ~CatchupScope()
        {
            ps2x_catchup::setGate(nullptr);
            scheduler.setVsyncCatchup(before);
        }
    };
}

void register_ps2_runtime_interrupt_tests()
{
    MiniTest::Case("PS2RuntimeInterrupt", [](TestCase &tc)
    {
        tc.Run("negative interrupt-safe EE syscall ids dispatch", [](TestCase &t)
        {
            TestEnv env;

            constexpr uint32_t kEventParamAddr = 0x1200u;
            constexpr uint32_t kStatusAddr = 0x1210u;

            const uint32_t eventParam[3] = {
                0u,
                0u,
                0u
            };
            std::memcpy(env.rdram.data() + kEventParamAddr, eventParam, sizeof(eventParam));

            R5900Context createCtx{};
            setRegU32(createCtx, 4, kEventParamAddr);
            CreateEventFlag(env.rdram.data(), &createCtx, &env.runtime);
            const int32_t eid = getRegS32(createCtx, 2);
            t.IsTrue(eid > 0, "CreateEventFlag should return a valid event id");

            R5900Context disableIntcCtx{};
            setRegU32(disableIntcCtx, 4, 2u);
            t.IsTrue(callSyscall(static_cast<uint32_t>(-0x1B), env.rdram.data(), &disableIntcCtx, &env.runtime),
                     "negative iDisableIntc syscall id should dispatch");
            t.Equals(getRegS32(disableIntcCtx, 2), 1, "iDisableIntc of an enabled cause should return 1");

            R5900Context disableIntcAgainCtx{};
            setRegU32(disableIntcAgainCtx, 4, 2u);
            t.IsTrue(callSyscall(static_cast<uint32_t>(-0x1B), env.rdram.data(), &disableIntcAgainCtx, &env.runtime),
                     "repeated iDisableIntc syscall should dispatch");
            t.Equals(getRegS32(disableIntcAgainCtx, 2), 0, "iDisableIntc of a disabled cause should return 0");

            R5900Context enableIntcCtx{};
            setRegU32(enableIntcCtx, 4, 2u);
            t.IsTrue(callSyscall(static_cast<uint32_t>(-0x1A), env.rdram.data(), &enableIntcCtx, &env.runtime),
                     "negative iEnableIntc syscall id should dispatch");
            t.Equals(getRegS32(enableIntcCtx, 2), 1, "iEnableIntc of a disabled cause should return 1");

            R5900Context enableIntcAgainCtx{};
            setRegU32(enableIntcAgainCtx, 4, 2u);
            t.IsTrue(callSyscall(static_cast<uint32_t>(-0x1A), env.rdram.data(), &enableIntcAgainCtx, &env.runtime),
                     "repeated iEnableIntc syscall should dispatch");
            t.Equals(getRegS32(enableIntcAgainCtx, 2), 0, "iEnableIntc of an enabled cause should return 0");

            R5900Context disableDmacCtx{};
            setRegU32(disableDmacCtx, 4, 5u);
            t.IsTrue(callSyscall(static_cast<uint32_t>(-0x1D), env.rdram.data(), &disableDmacCtx, &env.runtime),
                     "negative iDisableDmac syscall id should dispatch");
            t.Equals(getRegS32(disableDmacCtx, 2), 1, "iDisableDmac of an enabled channel should return 1");

            R5900Context enableDmacCtx{};
            setRegU32(enableDmacCtx, 4, 5u);
            t.IsTrue(callSyscall(static_cast<uint32_t>(-0x1C), env.rdram.data(), &enableDmacCtx, &env.runtime),
                     "negative iEnableDmac syscall id should dispatch");
            t.Equals(getRegS32(enableDmacCtx, 2), 1, "iEnableDmac of a disabled channel should return 1");

            R5900Context setEventFlagCtx{};
            setRegU32(setEventFlagCtx, 4, static_cast<uint32_t>(eid));
            setRegU32(setEventFlagCtx, 5, 0x6u);
            t.IsTrue(callSyscall(static_cast<uint32_t>(-0x53), env.rdram.data(), &setEventFlagCtx, &env.runtime),
                     "negative iSetEventFlag syscall id should dispatch");
            t.Equals(getRegS32(setEventFlagCtx, 2), KE_OK, "negative iSetEventFlag should return KE_OK");

            R5900Context referCtx{};
            setRegU32(referCtx, 4, static_cast<uint32_t>(eid));
            setRegU32(referCtx, 5, kStatusAddr);
            ReferEventFlagStatus(env.rdram.data(), &referCtx, &env.runtime);
            t.Equals(getRegS32(referCtx, 2), KE_OK, "ReferEventFlagStatus should succeed after iSetEventFlag");
            t.Equals(readGuestU32(env.rdram.data(), kStatusAddr + 12u), 0x6u,
                     "negative iSetEventFlag should publish the requested bits");

            R5900Context deleteCtx{};
            setRegU32(deleteCtx, 4, static_cast<uint32_t>(eid));
            DeleteEventFlag(env.rdram.data(), &deleteCtx, &env.runtime);

            cleanupRuntime(env);
        });

        tc.Run("PollEventFlag WEF_CLEAR clears only matched bits", [](TestCase &t)
        {
            TestEnv env;

            constexpr uint32_t kParamAddr = 0x1400u;
            constexpr uint32_t kResBitsAddr = 0x1410u;
            constexpr uint32_t kStatusAddr = 0x1420u;

            const uint32_t eventParam[3] = {
                0u, // attr
                0u, // option
                0x7u // init bits: 0b111
            };
            std::memcpy(env.rdram.data() + kParamAddr, eventParam, sizeof(eventParam));

            R5900Context createCtx{};
            setRegU32(createCtx, 4, kParamAddr);
            CreateEventFlag(env.rdram.data(), &createCtx, &env.runtime);
            const int32_t eid = getRegS32(createCtx, 2);
            t.IsTrue(eid > 0, "CreateEventFlag should return a valid id");

            R5900Context pollCtx{};
            setRegU32(pollCtx, 4, static_cast<uint32_t>(eid));
            setRegU32(pollCtx, 5, 0x1u);
            setRegU32(pollCtx, 6, WEF_OR | WEF_CLEAR);
            setRegU32(pollCtx, 7, kResBitsAddr);
            PollEventFlag(env.rdram.data(), &pollCtx, &env.runtime);
            t.Equals(getRegS32(pollCtx, 2), KE_OK, "PollEventFlag should succeed when condition is met");
            t.Equals(readGuestU32(env.rdram.data(), kResBitsAddr), 0x7u, "PollEventFlag should report bits before clear");

            R5900Context referCtx{};
            setRegU32(referCtx, 4, static_cast<uint32_t>(eid));
            setRegU32(referCtx, 5, kStatusAddr);
            ReferEventFlagStatus(env.rdram.data(), &referCtx, &env.runtime);
            t.Equals(getRegS32(referCtx, 2), KE_OK, "ReferEventFlagStatus should succeed");

            Ps2EventFlagInfo info{};
            std::memcpy(&info, env.rdram.data() + kStatusAddr, sizeof(info));
            t.Equals(info.currBits, 0x6u, "WEF_CLEAR should clear only requested bits, not all bits");

            R5900Context pollMissCtx{};
            setRegU32(pollMissCtx, 4, static_cast<uint32_t>(eid));
            setRegU32(pollMissCtx, 5, 0x1u);
            setRegU32(pollMissCtx, 6, WEF_OR);
            setRegU32(pollMissCtx, 7, 0u);
            PollEventFlag(env.rdram.data(), &pollMissCtx, &env.runtime);
            t.Equals(getRegS32(pollMissCtx, 2), KE_EVF_COND,
                     "after clearing bit 0, polling for bit 0 should fail condition");

            R5900Context deleteCtx{};
            setRegU32(deleteCtx, 4, static_cast<uint32_t>(eid));
            DeleteEventFlag(env.rdram.data(), &deleteCtx, &env.runtime);
            t.Equals(getRegS32(deleteCtx, 2), KE_OK, "DeleteEventFlag should succeed");

            cleanupRuntime(env);
        });

        tc.Run("VBlank deadline resumes the waiter and publishes flag tick and FIELD atomically", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
            env.runtime.registerFunction(kVSyncWaitPc, schedulerVSyncWait);
            env.runtime.registerFunction(kVSyncResumePc, schedulerVSyncResume);

            g_resumedResult = -1;
            g_vsyncFlag = 0u;
            g_vsyncTick = 0u;
            g_vsyncCsr = 0u;
            R5900Context mainContext{};
            mainContext.pc = kVSyncWaitPc;
            env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
            env.runtime.eeScheduler().run();

            t.Equals(g_vsyncFlag, 1u, "VBlank start should set the registered guest flag");
            t.Equals(g_vsyncTick, 1ull, "the first centralized VBlank deadline should publish tick one");
            t.Equals(g_resumedResult, 0, "the first VBlank field should return even-field parity");
            t.Equals(g_vsyncCsr & 0x2000ull, 0x2000ull,
                     "the first VBlank should publish GS CSR.FIELD before resuming guest code");
        });

        tc.Run("VBlank IRQ invocation completes before the resumed base context", [](TestCase &t)
        {
            TestEnv env;
            env.runtime.registerFunction(kIrqWaitPc, schedulerIrqWait);
            env.runtime.registerFunction(kIrqResumePc, schedulerIrqResume);
            env.runtime.registerFunction(kIntcHandlerPc, schedulerIntcHandler);

            g_dispatchTrace.clear();
            g_lastIntcArg.store(0u, std::memory_order_relaxed);
            R5900Context mainContext{};
            mainContext.pc = kIrqWaitPc;
            env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
            env.runtime.eeScheduler().run();

            const std::vector<int> expected{1, 2, 3};
            t.IsTrue(g_dispatchTrace == expected,
                     "the dispatcher should run wait, IRQ frame, then the resumed base context in exact order");
            t.Equals(g_lastIntcArg.load(std::memory_order_relaxed), 0xCAFEu,
                     "the IRQ frame should receive its registered argument");
        });

        tc.Run("IRQ callbacks use an isolated invocation stack", [](TestCase &t)
        {
            TestEnv env;
            env.runtime.registerFunction(kIrqStackWaitPc, schedulerIrqStackWait);
            env.runtime.registerFunction(kIrqStackResumePc, schedulerIrqStackResume);
            env.runtime.registerFunction(kIrqStackHandlerPc, schedulerIrqStackHandler);

            constexpr uint64_t guard = 0x1122334455667788ull;
            std::memcpy(env.rdram.data() + kIrqRegistrationGuardAddr, &guard, sizeof(guard));
            g_irqObservedSp = 0u;

            R5900Context mainContext{};
            mainContext.pc = kIrqStackWaitPc;
            env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
            env.runtime.eeScheduler().run();

            uint64_t guardAfter = 0u;
            std::memcpy(&guardAfter,
                        env.rdram.data() + kIrqRegistrationGuardAddr,
                        sizeof(guardAfter));
            t.IsTrue(g_irqObservedSp != 0u && g_irqObservedSp != kIrqRegistrationSp,
                     "IRQ handler must not reuse the transient stack captured at registration");
            t.Equals(guardAfter, guard,
                     "IRQ handler stack writes must not clobber the registering thread's live frame");
        });

        tc.Run("pending async callbacks execute sequentially on a reusable invocation stack", [](TestCase &t)
        {
            TestEnv env;
            env.runtime.registerFunction(kInvocationQueuePc, schedulerQueueManyInvocations);
            env.runtime.registerFunction(kInvocationQueueResumePc, schedulerInvocationQueueResume);
            env.runtime.registerFunction(kInvocationQueueHandlerPc, schedulerInvocationQueueHandler);

            g_invocationQueueRuns = 0u;
            g_invocationQueueSp = 0u;
            g_invocationQueueSpChanged = false;

            R5900Context mainContext{};
            mainContext.pc = kInvocationQueuePc;
            env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);

            bool exhausted = false;
            try
            {
                env.runtime.eeScheduler().run();
            }
            catch (const std::runtime_error &error)
            {
                exhausted = std::string_view(error.what()) == "EE invocation stack space exhausted";
            }

            t.IsFalse(exhausted, "queued callbacks must not consume one invocation stack per pending item");
            t.Equals(g_invocationQueueRuns, 96u, "every queued callback should execute exactly once");
            t.IsFalse(g_invocationQueueSpChanged, "sequential callbacks should reuse the same stack depth");
        });

        tc.Run("iSignalSema defers selection until IRQ return", [](TestCase &t)
        {
            TestEnv env;
            env.runtime.registerFunction(kISemaWaitPc, schedulerISemaWait);
            env.runtime.registerFunction(kISemaResumePc, schedulerISemaResume);
            env.runtime.registerFunction(kISemaDriverPc, schedulerISemaDriver);
            env.runtime.registerFunction(kISemaHandlerPc, schedulerISemaHandler);

            g_dispatchTrace.clear();
            g_resumedResult = -1;
            R5900Context mainContext{};
            mainContext.pc = kISemaWaitPc;
            env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
            env.runtime.eeScheduler().run();

            const std::vector<int> expected{1, 2, 3, 4, 5};
            t.IsTrue(g_dispatchTrace == expected,
                     "iSignalSema should make the waiter ready but finish the IRQ frame before selecting it");
            t.Equals(g_resumedResult, g_testSemaphoreId,
                     "the resumed waiter should receive the semaphore id from the direct FIFO handoff");
            const EeSemaphore *semaphore = env.runtime.eeScheduler().semaphore(g_testSemaphoreId);
            t.IsTrue(semaphore != nullptr, "the signaled semaphore should still exist");
            if (semaphore)
            {
                t.Equals(semaphore->count, 0, "direct handoff must not increment the semaphore count");
                t.Equals(static_cast<uint32_t>(semaphore->waiters.size()), 0u,
                         "the awakened waiter must be removed from the semaphore queue");
            }
        });

        tc.Run("event-flag completion writes observed bits before strict-priority resume", [](TestCase &t)
        {
            TestEnv env;
            env.runtime.registerFunction(kEventWaitPc, schedulerEventWait);
            env.runtime.registerFunction(kEventResumePc, schedulerEventResume);
            env.runtime.registerFunction(kEventProducerPc, schedulerEventProducer);

            g_dispatchTrace.clear();
            g_resumedResult = -1;
            R5900Context mainContext{};
            mainContext.pc = kEventWaitPc;
            env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
            env.runtime.eeScheduler().run();

            const std::vector<int> expected{1, 2, 3};
            t.IsTrue(g_dispatchTrace == expected,
                     "the higher-priority event waiter should resume at the producer scheduling point");
            t.Equals(g_resumedResult, KE_OK, "the resumed event waiter should receive KE_OK");
            t.Equals(readGuestU32(env.rdram.data(), kEventResultAddr), 0x6u,
                     "the event output should contain the bits observed before clear mode is applied");
            const EeEventFlag *flag = env.runtime.eeScheduler().eventFlag(g_testEventFlagId);
            t.IsTrue(flag != nullptr, "the event flag should still exist");
            if (flag)
            {
                t.Equals(flag->bits, 0x4u, "WEF_CLEAR should remove only the requested matched bit");
            }
        });

        tc.Run("EE Timer2 compare IRQ wakes a DelayThread-style semaphore wait", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
            env.runtime.registerFunction(kTimer2WaitPc, schedulerTimer2Wait);
            env.runtime.registerFunction(kTimer2ResumePc, schedulerTimer2Resume);
            env.runtime.registerFunction(kTimer2HandlerPc, schedulerTimer2Handler);

            g_dispatchTrace.clear();
            g_resumedResult = -1;
            g_timer2Resumed.store(false, std::memory_order_release);
            R5900Context mainContext{};
            mainContext.pc = kTimer2WaitPc;
            std::atomic<bool> schedulerThrew{false};
            std::thread gameThread([&]()
            {
                try
                {
                    env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
                    env.runtime.eeScheduler().run();
                }
                catch (...)
                {
                    schedulerThrew.store(true, std::memory_order_release);
                }
            });

            const bool resumed = waitUntil([]()
            {
                return g_timer2Resumed.load(std::memory_order_acquire);
            }, std::chrono::milliseconds(150));
            if (!resumed)
            {
                env.runtime.requestStop();
            }
            gameThread.join();

            t.IsTrue(resumed, "Timer2 compare should dispatch INTC_TIM2 and wake the semaphore waiter");
            t.IsFalse(schedulerThrew.load(std::memory_order_acquire), "Timer2 IRQ path should not throw");
            const std::vector<int> expected{1, 2, 3};
            t.IsTrue(g_dispatchTrace == expected,
                     "Timer2 flow should run wait, interrupt handler, then the resumed thread");
            t.Equals(g_resumedResult, g_testSemaphoreId,
                     "the Timer2 handler should hand the semaphore directly to the waiter");
        });

        tc.Run("a host function returns to its caller when a checkpoint falls on the call", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
            env.runtime.registerFunction(kHostCallPc, callHostFunctionAtCheckpoint);
            env.runtime.registerFunction(kHostCallReturnPc, hostCallReturned);
            env.runtime.registerFunction(kHostFunctionPc, hostFunctionWithoutPc);
            g_hostFunctionCalls = 0u;
            g_hostCallPaused = false;
            g_hostCallReturned = false;

            EeScheduler &scheduler = env.runtime.eeScheduler();
            R5900Context mainContext{};
            mainContext.pc = kHostCallPc;
            scheduler.reset(env.rdram.data(), mainContext);
            scheduler.run();

            t.IsTrue(g_hostCallPaused, "the checkpoint should fall on the call, before the host function runs");
            t.Equals(g_hostFunctionCalls, 1u, "the host function should run once, not for ever");
            t.IsTrue(g_hostCallReturned, "the caller should go on with the result");
        });

        tc.Run("a held checkpoint waits for the end of the wrapped call", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
            env.runtime.registerFunction(kHostCallPc, callHostFunctionWithHold);
            env.runtime.registerFunction(kHostCallReturnPc, hostCallReturned);
            env.runtime.registerFunction(kHostFunctionPc, hostFunctionWithoutPc);
            g_hostFunctionCalls = 0u;
            g_hostCallPaused = false;
            g_hostCallReturned = false;
            g_dueAfterHold = false;

            EeScheduler &scheduler = env.runtime.eeScheduler();
            R5900Context mainContext{};
            mainContext.pc = kHostCallPc;
            scheduler.reset(env.rdram.data(), mainContext);
            scheduler.run();

            t.IsFalse(g_hostCallPaused, "the call should not leave at the checkpoint");
            t.IsTrue(g_dueAfterHold, "the checkpoint should still be due after the hold");
            t.Equals(g_hostFunctionCalls, 1u, "the function should run once");
            t.IsTrue(g_hostCallReturned, "the caller should go on");
        });

        // Whatever way the scheduler counts its checks.
        tc.Run("a timer interrupt due inside a hold comes once, right after it", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
            env.runtime.registerFunction(kHeldTimerPc, heldTimer);
            env.runtime.registerFunction(kHeldTimerNextPc, heldTimerNext);
            env.runtime.registerFunction(kHeldTimerEndPc, heldTimerEnd);
            env.runtime.registerFunction(kHeldTimerHandlerPc, heldTimerHandler);
            g_heldTimerIrqs = g_heldTimerDueInside = g_heldTimerIrqsNext = g_heldTimerChecks = g_heldTimerIrqsEnd = 0u;
            g_dueAfterHold = false;

            EeScheduler &scheduler = env.runtime.eeScheduler();
            R5900Context mainContext{};
            mainContext.pc = kHeldTimerPc;
            scheduler.reset(env.rdram.data(), mainContext);
            scheduler.run();

            t.Equals(g_heldTimerDueInside, 0u, "no check inside the hold should answer that something is due");
            t.IsTrue(g_dueAfterHold, "the first check after the hold should");
            t.Equals(g_heldTimerIrqsNext, 1u, "the handler should have run once before the thread goes on");
            t.IsTrue(g_heldTimerChecks <= 1024u, "a hold should run out");
            t.Equals(g_heldTimerIrqsEnd, 2u, "the second interrupt should come once as well, at the end of the hold");
        });

        tc.Run("VSync catch-up waits for its gate and follows it when it opens", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
            env.runtime.registerFunction(kCatchupSpinPc, schedulerCatchupSpin);
            EeScheduler &scheduler = env.runtime.eeScheduler();
            const CatchupScope scope(scheduler);

            R5900Context mainContext{};
            mainContext.pc = kCatchupSpinPc;
            scheduler.reset(env.rdram.data(), mainContext);
            ps2x_catchup::setGate(&catchupGateFromGuestWord); // the guest word is 0: closed
            scheduler.run();

            t.IsTrue(g_catchupGateCalls != 0u, "an overdue VBlank should ask the gate");
            t.Equals(g_catchupHalfTick, 0ull, "a closed gate must keep the EE clock from jumping to the overdue VBlank");
            t.Equals(g_catchupHalfEntries, 2u, "a closed gate should not cost the guest any checkpoint");
            t.IsTrue(g_catchupEndTick != 0u, "the overdue VBlank should come as soon as the gate opens");
        });

        tc.Run("a frame timer runs its function once, at its host time, in busy guest code", [](TestCase &t)
        {
            // The best of some tries: on a busy PC (the one of GitHub) Windows can take the processor away for longer than that.
            int64_t late = INT64_MAX;
            for (int attempt = 0; attempt < 12 && late >= 8'000'000; ++attempt)
            {
                TestEnv env;
                t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
                env.runtime.registerFunction(kFrameTimerPc, frameTimerHandler);
                env.runtime.registerFunction(kFrameSpinPc, frameTimerSpin);
                EeScheduler &scheduler = env.runtime.eeScheduler();
                R5900Context mainContext{};
                mainContext.pc = kFrameSpinPc;
                resetFrameTimer();
                ps2x_framepace::armTimer(kFrameTimerPc, 1u, 2u, 0);
                scheduler.reset(env.rdram.data(), mainContext);
                t.IsFalse(ps2x_framepace::timerArmed(), "a reset should remove the timer");
                const int64_t due = ps2x_framepace::hostNowNs() + 5'000'000;
                ps2x_framepace::armTimer(kFrameTimerPc, 0x102u, 0x66B870u, due);
                scheduler.run();

                t.Equals(g_frameTimerRuns, 1u, "the function should run once");
                t.Equals(g_frameTimerA0, 0x102u, "a0 should be the one given");
                t.Equals(g_frameTimerGp, 0x66B870u, "gp should be the one given");
                t.IsTrue(g_frameTimerRan >= due, "it should not run before its time");
                late = std::min<int64_t>(late, g_frameTimerRan - due);
            }
            t.IsTrue(late < 8'000'000, "it should run at its time, the best try was late by " + std::to_string(late / 1000) + " us");
        });

        tc.Run("a frame timer is not late when guest code is ahead of the host clock", [](TestCase &t)
        {
            // The cycles of a whole VBlank are used up at once, so the scheduler sleeps until the host clock is there (16.7 ms).
            int64_t late = INT64_MAX;
            for (int attempt = 0; attempt < 12 && late >= 8'000'000; ++attempt)
            {
                TestEnv env;
                t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
                env.runtime.registerFunction(kFrameTimerPc, frameTimerHandler);
                env.runtime.registerFunction(kFrameSpinPc, frameTimerSpin);
                EeScheduler &scheduler = env.runtime.eeScheduler();
                R5900Context mainContext{};
                mainContext.pc = kFrameSpinPc;
                resetFrameTimer();
                scheduler.reset(env.rdram.data(), mainContext);
                g_frameAheadCycles = 5'000'000u;
                const int64_t due = ps2x_framepace::hostNowNs() + 5'000'000;
                ps2x_framepace::armTimer(kFrameTimerPc, 0x102u, 0x66B870u, due);
                scheduler.run();
                g_frameAheadCycles = 0u;
                t.Equals(g_frameTimerRuns, 1u, "the function should run once");
                t.IsTrue(g_frameTimerRan >= due, "it should not run before its time");
                late = std::min<int64_t>(late, g_frameTimerRan - due);
            }
            t.IsTrue(late < 8'000'000, "it should not wait for the VBlank, the best try was late by " + std::to_string(late / 1000) + " us");
        });

        tc.Run("a frame timer waits while the guest holds back the VBlank interrupt", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
            env.runtime.registerFunction(kFrameTimerPc, frameTimerHandler);
            env.runtime.registerFunction(kFrameSpinPc, frameTimerSpin);
            EeScheduler &scheduler = env.runtime.eeScheduler();
            R5900Context mainContext{};
            mainContext.pc = kFrameSpinPc;
            resetFrameTimer(true);
            scheduler.reset(env.rdram.data(), mainContext);
            scheduler.run();

            t.Equals(g_frameTimerRuns, 1u, "the function should run once");
            t.IsTrue(g_frameTimerUnmasked != 0 && g_frameTimerRan >= g_frameTimerUnmasked, "it should run after the interrupt is let through");
        });

        tc.Run("a frame timer wakes an idle guest before the VBlank", [](TestCase &t)
        {
            // Without a window nothing here asks Windows for the 1 ms timer, so a wait can end 15.6 ms late: the best of some tries
            // counts. A timer that waits for the VBlank is 12 ms late in every one.
            int64_t late = INT64_MAX;
            for (int attempt = 0; attempt < 12 && late >= 8'000'000; ++attempt)
            {
                TestEnv env;
                t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
                env.runtime.registerFunction(kFrameTimerPc, frameTimerHandler);
                env.runtime.registerFunction(kIdleVSyncWaitPc, idleVSyncWait);
                EeScheduler &scheduler = env.runtime.eeScheduler();
                R5900Context mainContext{};
                mainContext.pc = kIdleVSyncWaitPc;
                resetFrameTimer();
                scheduler.reset(env.rdram.data(), mainContext);
                const int64_t due = ps2x_framepace::hostNowNs() + 4'000'000;
                ps2x_framepace::armTimer(kFrameTimerPc, 0x102u, 0u, due);
                std::thread stop([&]()
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(60));
                    env.runtime.requestStop();
                });
                scheduler.run();
                stop.join();

                t.Equals(g_frameTimerRuns, 1u, "the function should run once");
                t.IsTrue(g_frameTimerRan >= due, "it should not run before its time");
                late = std::min<int64_t>(late, g_frameTimerRan - due);
                if (std::getenv("PS2X_TEST_TIMER_TRACE"))
                    std::fprintf(stderr, "frame timer: %.2f ms late\n", static_cast<double>(g_frameTimerRan - due) / 1e6);
            }
            t.IsTrue(late < 8'000'000, "it should run at its time, not at the VBlank");
        });

        tc.Run("scheduler reset removes the VSync catch-up gate", [](TestCase &t)
        {
            TestEnv env;
            t.IsTrue(env.runtime.memory().initialize(), "runtime memory initialize should succeed");
            env.runtime.registerFunction(kCatchupSpinPc, schedulerCatchupSpin);
            EeScheduler &scheduler = env.runtime.eeScheduler();
            const CatchupScope scope(scheduler);

            R5900Context mainContext{};
            mainContext.pc = kCatchupSpinPc;
            ps2x_catchup::setGate(&catchupGateFromGuestWord);
            scheduler.reset(env.rdram.data(), mainContext);
            scheduler.run();

            t.Equals(g_catchupGateCalls, 0u, "a gate from before the reset must not be asked");
            t.IsTrue(g_catchupHalfTick != 0u, "without a gate the EE clock should jump to the overdue VBlank");
        });

        tc.Run("scheduler stop wakes an idle VSync wait without a timeout", [](TestCase &t)
        {
            TestEnv env;
            env.runtime.registerFunction(kIdleVSyncWaitPc, idleVSyncWait);

            R5900Context mainContext{};
            mainContext.pc = kIdleVSyncWaitPc;
            std::atomic<bool> schedulerDone{false};
            std::atomic<bool> schedulerThrew{false};
            std::thread gameThread([&]()
            {
                try
                {
                    env.runtime.eeScheduler().reset(env.rdram.data(), mainContext);
                    env.runtime.eeScheduler().run();
                }
                catch (...)
                {
                    schedulerThrew.store(true, std::memory_order_release);
                }
                schedulerDone.store(true, std::memory_order_release);
            });

            const bool becameIdle = waitUntil([&]() {
                const EeKernelSnapshot snapshot = env.runtime.eeScheduler().snapshot();
                return snapshot.runningThreadId == 0 &&
                       !snapshot.threads.empty() &&
                       snapshot.threads.front().waitReason == EeWaitReason::VSync;
            }, std::chrono::milliseconds(80));

            env.runtime.requestStop();
            gameThread.join();

            t.IsTrue(becameIdle, "VSync wait should leave the sole guest thread waiting");
            t.IsTrue(schedulerDone.load(std::memory_order_acquire),
                     "requestStop should wake the scheduler's event wait");
            t.IsFalse(schedulerThrew.load(std::memory_order_acquire),
                      "the scheduler stop path should not throw");

            cleanupRuntime(env);
        });
    });
}
