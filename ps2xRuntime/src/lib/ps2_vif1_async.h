#pragma once
// Asynchronous VIF1 / VU1 / PATH1-PATH2 execution (PS2X_VU1_ASYNC=1, off by default).
// Runtime-private: not reachable from ps2_runtime.h / ps2_memory.h, so generated code never sees it.
//
// With the switch on, a VIF1 DMA transfer is not interpreted on the EE thread. PS2Memory snapshots the
// transfer's bytes (the DMA chain walk already copies them), completes the channel at once (CHCR.STR,
// D_STAT.CIS, the DMAC handler) and queues the bytes to one worker per PS2Memory. The worker runs them
// in kick order through the unchanged synchronous path: VIF1 interpreter, VU1 MSCAL/MSCNT, XGKICK
// (PATH1), DIRECT (PATH2), MSKPATH3 grants and the GIF arbiter into the GS. The GS therefore receives
// the same packets in the same order as with the switch off; only the moment the EE continues changes.
//
// Everything the worker owns (vif1_regs, VU1 micro/data memory, VU1 registers, the GIF arbiter, the
// PATH3 mask/FIFO, GS frontend state and GS privileged registers) is reached from the EE only after
// sync(), which waits until the queue is empty. The sync points (see Reason):
//   - EE loads/stores to VU1 micro or data memory;
//   - VIF1 registers (STAT, FBRST, ...), the VIF1 FIFO, GIF registers (GIF_STAT, GIF_CTRL reset, ...);
//   - GS privileged registers (CSR FINISH/SIGNAL/VSINT, IMR, SIGLBLID, display registers);
//   - GIF DMA (PATH3) and the native GIF chain shortcuts, so PATH3 stays ordered after PATH1/PATH2;
//   - a VIF1 kick while VU1 D/T bits are enabled (FBRST.DE1/TE1), which then runs synchronously;
//   - VBlank start, before the vsync tick moves, so frame captures see the same GS stream position;
//   - PS2Memory teardown.
// Waiting on the worker from the worker itself is a no-op (reentrant GS callbacks cannot deadlock).
//
// PS2X_VU1_ASYNC_STATS=1 (or PS2X_EE_PROFILE=1) prints a [perf:vu1async] line every 5 s: jobs, bytes,
// worker busy %, EE wait time per sync reason.
#include <cstdint>
#include <functional>

namespace ps2vif1async
{
    enum class Reason : uint32_t
    {
        Vu1Memory = 0,
        VifRegister,
        VifFifo,
        GifRegister,
        GsPrivRegister,
        GifDma,
        DebugBits,
        VBlank,
        Shutdown,
        External,
        Count
    };

    // PS2X_VU1_ASYNC=1 (read once). Tests override it: 1 = on, 0 = off, -1 = environment.
    bool enabled();
    void setEnabledOverride(int value);

    // Runtime hooks for one PS2Memory (owner). readFbrst runs on the EE thread at enqueue time and returns
    // the current context's VU0 FBRST, so the worker uses the kick-time DE1/TE1 bits without touching
    // scheduler state.
    void setFbrstProvider(const void *owner, std::function<uint32_t()> readFbrst);
    // FBRST of the kick being run (worker thread); 0 when there is none.
    uint32_t currentJobFbrst();
    // Reads the owner's provider on the calling (EE) thread; 0 without one.
    uint32_t readFbrst(const void *owner);

    // Queues a job; jobs of one owner run in order on its worker.
    void enqueue(const void *owner, std::function<void()> job, uint64_t bytes, uint32_t fbrst);
    // Waits until every queued job of the owner finished. Cheap when idle; a no-op on the worker itself.
    void sync(const void *owner, Reason reason);
    // True when the owner has queued or running jobs.
    bool busy(const void *owner);
    // True on any VIF1 async worker thread.
    bool onWorker();
    // Drains and stops the owner's worker.
    void shutdown(const void *owner);
}
