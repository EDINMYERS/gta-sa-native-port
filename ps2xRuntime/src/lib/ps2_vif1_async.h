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
// PS2X_VU1_ASYNC=2 splits the worker into two FIFO stages: VIF1 + VU1 + PATH ordering (arbiter queue, PATH3
// grants) on the first, the GS frontend / CPU backend submission on the second. Every sync point waits for
// both stages, so the EE sees the same state as with one worker.
//
// PS2X_VU1_ASYNC_STATS=1 (or PS2X_EE_PROFILE=1) prints a [perf:vu1async] line every 5 s: jobs, bytes,
// worker busy %, EE wait time per sync reason.
#include <cstdint>
#include <functional>
#include <vector>

struct GSRegisters;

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

    // PS2X_VU1_ASYNC (read once): 0 off, 1 one worker, 2 two stages (VIF1/VU1 -> GIF/GS). Tests override it
    // with setEnabledOverride: 0, 1, 2, or -1 = environment.
    int mode();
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
    // For the EE's "is VIF1 / the GIF idle" status reads, which return no worker data. GTA SA asks once per game
    // frame, before the PATH3 texture upload, and a full sync there made it wait for its own frame's 3D (218 ms per
    // second in traffic). In lag mode with a poll depth of N > 0 this waits only until the work queued before the
    // N-th last poll has reached the GS, so the picture stays at most N game frames behind; otherwise it is sync().
    // Anything that reads real results (VU memory, GS registers, image read-back) still syncs by itself.
    void syncPoll(const void *owner, Reason reason);
    // True while syncPoll() may answer early (lag mode and PS2X_VU1_ASYNC_POLL_DEPTH > 0).
    bool relaxedPolls();
    // Replaces PS2X_VU1_ASYNC_POLL_DEPTH (0..4; -1: environment). For comparisons within one run and tests.
    void setPollDepth(int polls);
    // Statistics only: the register the calling thread is about to sync for (printed with the time it cost).
    void noteSite(uint32_t address, bool write, uint32_t value);
    // PS2X_VU1_ASYNC=2, on the VIF1/VU1 stage: takes a GIF packet the arbiter releases (with the arbiter's
    // process function and PATH id) for the GS stage and returns true. Packets reach the GS stage in release
    // order, one batch per job. Elsewhere returns false and the caller processes the packet itself.
    bool forwardGifPacket(const std::function<void(const uint8_t *, uint32_t)> *processFn, uint8_t path,
                          std::vector<uint8_t> &&data);
    // The same for a packet that is copied (PATH1, PATH2: many and small). No allocation.
    bool forwardGifBytes(const std::function<void(const uint8_t *, uint32_t)> *processFn, uint8_t path,
                         const uint8_t *data, uint32_t sizeBytes);
    // Memory for the PATH1 packets of a VU1 run on this thread: forwardGifBytes passes a packet on where it lies there,
    // without a copy. At least `bytes` free bytes, 64-byte aligned (capacity: how many); the same ones again until
    // packetsUsed. When the room is too small, the caller asks for more and copies; the old room stays readable until
    // then. Null away from the VIF1/VU1 stage of PS2X_VU1_ASYNC=2. PS2X_VU1_PACKETS_IN_PLACE=0: always null.
    uint8_t *packetRoom(size_t bytes, size_t &capacity);
    // The first `bytes` of the room hold packets that were handed over and must not change any more.
    void packetsUsed(size_t bytes);
    // True when the owner has queued or running jobs.
    bool busy(const void *owner);
    // True on any VIF1 async worker thread.
    bool onWorker();
    // Drains and stops the owner's worker.
    void shutdown(const void *owner);

    // ---- PS2X_VU1_ASYNC_VBLANK=lag (default: full drain at VBlank) -----------------------------------
    // With lag the EE no longer waits for the whole queue at VBlank start; the worker may run up to one frame
    // behind. What VBlank needed from the drained state is the GS backend's frame capture, which pairs VRAM
    // with the display registers at the first GS command after the vsync tick moves. Under lag the backend
    // reads a shadow GSRegisters instead of the live one: its vsync tick moves (VBlank marker) and its display
    // registers change (EE writes to PMODE..BGCOLOR) in GS-stream order, so every capture is taken at the
    // same stream position with the same display registers as with a full drain; the host shows the newest
    // complete capture (one frame of display latency). CSR/IMR/SIGLBLID/BUSDIR, VIF1/GIF registers, VU1
    // memory and PATH3 stay full sync points, so FINISH/SIGNAL and interrupt timing are unchanged.
    bool displayLag();
    // Busy time of the two stages since the last call (needs PS2X_VU1_ASYNC_STATS=1); for tools.
    void takeBusyNs(uint64_t &vifStageNs, uint64_t &gsStageNs);
    // Lag mode: how long the picture trailed the game since the last call (part of the input delay), in ms.
    void takePictureTrail(double &averageMs, double &maxMs);
    // Since the start, never reset: for a caller that measures over its own windows.
    void pictureTrailTotals(uint64_t &ns, uint64_t &count);
    // How many VBlanks the picture may trail (1..8); replaces PS2X_VU1_ASYNC_LAG_DEPTH. For comparisons within one run.
    void setLagDepth(int vblanks);
    void setVBlankLagOverride(int value); // tests: 1 lag, 0 drain, -1 environment
    // Display registers the GS backend should read (the shadow under lag, else real).
    const GSRegisters *displayRegisters(const void *owner, GSRegisters *real);
    // After an EE write to a display register (lag only): the shadow takes the new values in stream order.
    void mirrorDisplayRegisters(const void *owner, const GSRegisters &real);
    // VBlank start, before the tick moves to `tick`: full drain, or (lag) wait for the previous frame's
    // marker and queue this one.
    void onVBlank(const void *owner, uint64_t tick);
    // Lag mode: a finished picture between two VBlanks (ps2x_framepace::present). Queues a marker like a VBlank's, with the same
    // limit on how far the picture may trail; until three VBlanks have passed without one, VBlanks queue none. False without
    // lag mode: nothing was done.
    bool onFlip(const void *owner);
}
