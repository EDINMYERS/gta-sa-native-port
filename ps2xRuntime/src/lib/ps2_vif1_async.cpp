#include "ps2_vif1_async.h"
#include "ThreadNaming.h"
#include "runtime/ps2_memory.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

extern uint8_t g_ps2GifCurrentPath; // gs_frontend.cpp: PATH of the packet being processed (GS dump)

namespace ps2vif1async
{
    namespace
    {
        bool readFlag(const char *name)
        {
            const char *value = std::getenv(name);
            return value != nullptr && value[0] != '\0' && value[0] != '0';
        }

        std::atomic<int> g_override{-1};

        uint64_t nowNs()
        {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
        }

        bool statsEnabled()
        {
            static const bool on = readFlag("PS2X_VU1_ASYNC_STATS") || readFlag("PS2X_EE_PROFILE");
            return on;
        }

        // Back-pressure: the EE waits when this much transfer data is queued (a busy frame is a few MB).
        const uint64_t kMaxQueuedBytes = []()
        {
            const char *value = std::getenv("PS2X_VU1_ASYNC_MAX_MB");
            const unsigned long long mb = value ? std::strtoull(value, nullptr, 0) : 0ull;
            return (mb >= 1ull && mb <= 4096ull ? mb : 256ull) << 20u;
        }();

        struct GifForward
        {
            const std::function<void(const uint8_t *, uint32_t)> *fn = nullptr;
            uint8_t path = 0u;
            std::vector<uint8_t> data;
            std::function<void()> call; // an ordered callback (VBlank marker, display registers) instead of a packet
        };

        thread_local bool t_onWorker = false;
        thread_local uint32_t t_jobFbrst = 0u;
        // Set on the VIF1/VU1 stage when a GS stage exists (PS2X_VU1_ASYNC=2).
        class Worker;
        thread_local Worker *t_stage1 = nullptr;

        // The VIF1/VU1 stage hands GIF work to the GS stage in batches of this many packets or bytes, and at the
        // end of every job. A game frame can be one VIF1 transfer (one job), so waiting for the end of the job
        // would run the two stages one after the other.
        const size_t kBatchPackets = []()
        {
            const char *value = std::getenv("PS2X_VU1_ASYNC_BATCH");
            const unsigned long n = value ? std::strtoul(value, nullptr, 0) : 0ul;
            return n >= 1ul ? static_cast<size_t>(n) : size_t(16u);
        }();
        constexpr uint64_t kBatchBytes = 64u * 1024u;

        const char *reasonName(uint32_t r)
        {
            static const char *const names[] = {"vu1mem", "vifreg", "viffifo", "gifreg", "gspriv",
                                                "gifdma", "dtbits", "vblank", "shutdown", "external"};
            return r < static_cast<uint32_t>(Reason::Count) ? names[r] : "?";
        }

        struct Stats
        {
            std::atomic<uint64_t> jobs{0};
            std::atomic<uint64_t> bytes{0};
            std::atomic<uint64_t> busyNs{0};
            std::atomic<uint64_t> gsBusyNs{0};
            std::atomic<uint64_t> gsBatches{0};
            std::atomic<uint64_t> fullWaits{0};
            std::atomic<uint64_t> fullWaitNs{0};
            std::atomic<uint64_t> syncs[static_cast<uint32_t>(Reason::Count)]{};
            std::atomic<uint64_t> waits[static_cast<uint32_t>(Reason::Count)]{};
            std::atomic<uint64_t> waitNs[static_cast<uint32_t>(Reason::Count)]{};
            std::atomic<uint64_t> lastPrintNs{0};
        };

        Stats &stats()
        {
            static Stats s;
            return s;
        }

        void maybePrintStats()
        {
            Stats &s = stats();
            const uint64_t now = nowNs();
            uint64_t last = s.lastPrintNs.load(std::memory_order_relaxed);
            if (last == 0u)
            {
                s.lastPrintNs.compare_exchange_strong(last, now, std::memory_order_relaxed);
                return;
            }
            if (now - last < 5000000000ull || !s.lastPrintNs.compare_exchange_strong(last, now, std::memory_order_relaxed))
                return;
            const double seconds = static_cast<double>(now - last) * 1e-9;
            auto take = [](std::atomic<uint64_t> &c) { return c.exchange(0u, std::memory_order_relaxed); };
            const uint64_t jobs = take(s.jobs);
            const uint64_t gsBatches = take(s.gsBatches);
            const uint64_t bytes = take(s.bytes);
            const uint64_t busy = take(s.busyNs);
            const uint64_t gsBusy = take(s.gsBusyNs);
            const uint64_t fullWaits = take(s.fullWaits);
            const uint64_t fullNs = take(s.fullWaitNs);
            char line[1024];
            int n = std::snprintf(line, sizeof(line),
                                  "[perf:vu1async] jobs/s=%.0f gs_batches/s=%.0f MB/s=%.1f worker_busy=%.1f%% gs_stage_busy=%.1f%% full_waits/s=%.1f (%.1f%%) syncs(n/s wait/s wait%%):",
                                  jobs / seconds, gsBatches / seconds, bytes / seconds / (1024.0 * 1024.0), busy * 1e-9 / seconds * 100.0, gsBusy * 1e-9 / seconds * 100.0,
                                  fullWaits / seconds, fullNs * 1e-9 / seconds * 100.0);
            for (uint32_t r = 0; r < static_cast<uint32_t>(Reason::Count) && n > 0 && n < static_cast<int>(sizeof(line)); ++r)
            {
                const uint64_t syncs = take(s.syncs[r]);
                const uint64_t waits = take(s.waits[r]);
                const uint64_t waitNs = take(s.waitNs[r]);
                if (syncs == 0u)
                    continue;
                n += std::snprintf(line + n, sizeof(line) - static_cast<size_t>(n), " %s=%.0f/%.0f/%.1f%%", reasonName(r),
                                   syncs / seconds, waits / seconds, waitNs * 1e-9 / seconds * 100.0);
            }
            std::fprintf(stderr, "%s\n", line);
        }

        class Worker
        {
        public:
            // next: the GS stage (PS2X_VU1_ASYNC=2); GIF packets the arbiter releases during a job are
            // handed to it, in order, when the job ends.
            explicit Worker(Worker *next = nullptr, const char *name = "VIF1-VU1 async", bool gsStage = false)
                : m_next(next), m_name(name), m_gsStage(gsStage)
            {
                m_thread = std::thread([this]() { run(); });
            }

            ~Worker()
            {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_stop = true;
                }
                m_ready.notify_all();
                if (m_thread.joinable())
                    m_thread.join();
            }

            void enqueue(std::function<void()> &&job, uint64_t bytes, uint32_t fbrst)
            {
                {
                    std::unique_lock<std::mutex> lock(m_mutex);
                    if (m_queuedBytes > kMaxQueuedBytes)
                    {
                        const uint64_t start = statsEnabled() ? nowNs() : 0u;
                        m_progress.wait(lock, [this]() { return m_queuedBytes <= kMaxQueuedBytes; });
                        if (statsEnabled())
                        {
                            stats().fullWaits.fetch_add(1u, std::memory_order_relaxed);
                            stats().fullWaitNs.fetch_add(nowNs() - start, std::memory_order_relaxed);
                        }
                    }
                    m_queue.push_back(Job{std::move(job), bytes, fbrst});
                    m_queuedBytes += bytes;
                    ++m_submitted;
                    m_pending.store(true, std::memory_order_release);
                }
                m_ready.notify_one();
                if (statsEnabled())
                {
                    if (m_gsStage)
                    {
                        stats().gsBatches.fetch_add(1u, std::memory_order_relaxed);
                    }
                    else
                    {
                        stats().jobs.fetch_add(1u, std::memory_order_relaxed);
                        stats().bytes.fetch_add(bytes, std::memory_order_relaxed);
                    }
                    maybePrintStats();
                }
            }

            // Returns true when it had to wait.
            bool sync()
            {
                if (!m_pending.load(std::memory_order_acquire))
                    return false;
                std::unique_lock<std::mutex> lock(m_mutex);
                const uint64_t target = m_submitted;
                if (m_completed >= target)
                    return false;
                m_progress.wait(lock, [this, target]() { return m_completed >= target; });
                return true;
            }

            bool busy() const
            {
                return m_pending.load(std::memory_order_acquire);
            }

            // VIF1/VU1 stage thread only.
            void pushForward(GifForward &&f)
            {
                m_batchBytes += f.data.size();
                m_batch.push_back(std::move(f));
                if (m_batch.size() >= kBatchPackets || m_batchBytes >= kBatchBytes)
                    forwardBatch();
            }

        private:
            struct Job
            {
                std::function<void()> fn;
                uint64_t bytes = 0u;
                uint32_t fbrst = 0u;
            };

            void run()
            {
                ThreadNaming::SetCurrentThreadName(m_name);
                t_onWorker = true;
                t_stage1 = m_next ? this : nullptr;
                std::unique_lock<std::mutex> lock(m_mutex);
                for (;;)
                {
                    m_ready.wait(lock, [this]() { return m_stop || !m_queue.empty(); });
                    if (m_queue.empty())
                        return; // m_stop with nothing left
                    Job job = std::move(m_queue.front());
                    m_queue.pop_front();
                    lock.unlock();

                    const uint64_t start = statsEnabled() ? nowNs() : 0u;
                    t_jobFbrst = job.fbrst;
                    try
                    {
                        job.fn();
                    }
                    catch (const std::exception &e)
                    {
                        std::fprintf(stderr, "[vu1async] job threw: %s\n", e.what());
                    }
                    catch (...)
                    {
                        std::fprintf(stderr, "[vu1async] job threw an unknown exception\n");
                    }
                    t_jobFbrst = 0u;
                    job.fn = nullptr; // release captured buffers before signalling completion
                    if (statsEnabled())
                        (m_gsStage ? stats().gsBusyNs : stats().busyNs).fetch_add(nowNs() - start, std::memory_order_relaxed);
                    // Hand this job's GIF packets to the GS stage before the job counts as complete, so a
                    // sync that saw this stage finish also waits for them in the GS stage.
                    if (m_next && !m_batch.empty())
                        forwardBatch();

                    lock.lock();
                    m_queuedBytes -= job.bytes;
                    ++m_completed;
                    if (m_completed == m_submitted)
                        m_pending.store(false, std::memory_order_release);
                    m_progress.notify_all();
                }
            }

            std::mutex m_mutex;
            std::condition_variable m_ready;
            std::condition_variable m_progress;
            std::deque<Job> m_queue;
            uint64_t m_queuedBytes = 0u;
            uint64_t m_submitted = 0u;
            uint64_t m_completed = 0u;
            void forwardBatch()
            {
                uint64_t bytes = 0u;
                for (const GifForward &f : m_batch)
                    bytes += f.data.size();
                auto batch = std::make_shared<std::vector<GifForward>>(std::move(m_batch));
                m_batch.clear();
                m_batchBytes = 0u;
                m_next->enqueue([batch]()
                                {
                                    for (const GifForward &f : *batch)
                                    {
                                        if (f.call)
                                        {
                                            f.call();
                                            continue;
                                        }
                                        g_ps2GifCurrentPath = f.path;
                                        (*f.fn)(f.data.data(), static_cast<uint32_t>(f.data.size()));
                                        g_ps2GifCurrentPath = 0u;
                                    } },
                                bytes, 0u);
            }

            std::atomic<bool> m_pending{false};
            bool m_stop = false;
            Worker *m_next = nullptr;
            const char *m_name = "";
            bool m_gsStage = false;
            std::vector<GifForward> m_batch; // only touched by this worker's thread
            uint64_t m_batchBytes = 0u;
            std::thread m_thread;
        };

        struct Entry
        {
            const void *owner = nullptr;
            std::unique_ptr<Worker> worker;
            std::unique_ptr<Worker> gsWorker; // PS2X_VU1_ASYNC=2
            // PS2X_VU1_ASYNC_VBLANK=lag: display registers and vsync tick as the GS stream has reached them.
            std::unique_ptr<GSRegisters> shadow;
            uint64_t vblanksIssued = 0u;
            std::atomic<uint64_t> vblanksDone{0u};
            std::function<uint32_t()> readFbrst;
        };

        // Few owners (one PS2Memory in the game, a handful in tests); a linear scan under a mutex is enough
        // for the enqueue side, and sync() keeps a lock-free fast path through the per-thread cache below.
        std::mutex g_registryMutex;
        std::vector<std::unique_ptr<Entry>> g_registry;
        std::atomic<uint32_t> g_workerCount{0u};

        Entry *findLocked(const void *owner)
        {
            for (auto &e : g_registry)
                if (e->owner == owner)
                    return e.get();
            return nullptr;
        }

        Entry &entryLocked(const void *owner)
        {
            if (Entry *e = findLocked(owner))
                return *e;
            g_registry.push_back(std::make_unique<Entry>());
            g_registry.back()->owner = owner;
            return *g_registry.back();
        }

        struct Workers
        {
            Worker *vif = nullptr;
            Worker *gs = nullptr;
        };

        Workers findWorkers(const void *owner)
        {
            if (g_workerCount.load(std::memory_order_acquire) == 0u)
                return {};
            std::lock_guard<std::mutex> lock(g_registryMutex);
            Entry *e = findLocked(owner);
            return e ? Workers{e->worker.get(), e->gsWorker.get()} : Workers{};
        }

        int envMode()
        {
            static const int mode = []()
            {
                const char *value = std::getenv("PS2X_VU1_ASYNC");
                int m = (value && value[0] != '\0') ? std::atoi(value) : 0;
                if (m < 0)
                    m = 0;
                if (m > 2)
                    m = 2;
                if (m == 1)
                    std::fprintf(stderr, "[vu1async] PS2X_VU1_ASYNC=1: VIF1/VU1/PATH1-2 + GS run on one worker thread\n");
                else if (m == 2)
                    std::fprintf(stderr, "[vu1async] PS2X_VU1_ASYNC=2: VIF1/VU1 stage + GS stage (two worker threads)\n");
                return m;
            }();
            return mode;
        }
    }

    int mode()
    {
        const int ov = g_override.load(std::memory_order_relaxed);
        return ov >= 0 ? ov : envMode();
    }

    bool enabled()
    {
        return mode() >= 1;
    }

    void setEnabledOverride(int value)
    {
        g_override.store(value < 0 ? -1 : (value > 2 ? 2 : value), std::memory_order_relaxed);
    }

    void setFbrstProvider(const void *owner, std::function<uint32_t()> readFbrst)
    {
        std::lock_guard<std::mutex> lock(g_registryMutex);
        entryLocked(owner).readFbrst = std::move(readFbrst);
    }

    uint32_t currentJobFbrst()
    {
        return t_jobFbrst;
    }

    uint32_t readFbrst(const void *owner)
    {
        std::function<uint32_t()> fn;
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            if (Entry *e = findLocked(owner))
                fn = e->readFbrst;
        }
        return fn ? fn() : 0u;
    }

    void enqueue(const void *owner, std::function<void()> job, uint64_t bytes, uint32_t fbrst)
    {
        Worker *worker = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            Entry &e = entryLocked(owner);
            if (!e.worker)
            {
                // The stage layout is fixed when the first job arrives.
                if (mode() >= 2)
                    e.gsWorker = std::make_unique<Worker>(nullptr, "GIF-GS async", true);
                e.worker = std::make_unique<Worker>(e.gsWorker.get());
                g_workerCount.fetch_add(1u, std::memory_order_release);
            }
            worker = e.worker.get();
        }
        worker->enqueue(std::move(job), bytes, fbrst);
    }

    bool forwardGifPacket(const std::function<void(const uint8_t *, uint32_t)> *processFn, uint8_t path,
                          std::vector<uint8_t> &&data)
    {
        if (!t_stage1 || !processFn)
            return false;
        t_stage1->pushForward(GifForward{processFn, path, std::move(data)});
        return true;
    }

    void sync(const void *owner, Reason reason)
    {
        if (t_onWorker)
            return;
        const Workers w = findWorkers(owner);
        if (!w.vif)
            return;
        const bool stat = statsEnabled();
        const uint32_t r = static_cast<uint32_t>(reason);
        if (stat)
            stats().syncs[r].fetch_add(1u, std::memory_order_relaxed);
        if (!w.vif->busy() && !(w.gs && w.gs->busy()))
            return;
        const uint64_t start = stat ? nowNs() : 0u;
        // VIF1/VU1 stage first: its last jobs feed the GS stage before they count as complete.
        bool waited = w.vif->sync();
        if (w.gs)
            waited = w.gs->sync() || waited;
        if (stat && waited)
        {
            stats().waits[r].fetch_add(1u, std::memory_order_relaxed);
            stats().waitNs[r].fetch_add(nowNs() - start, std::memory_order_relaxed);
        }
    }

    bool busy(const void *owner)
    {
        const Workers w = findWorkers(owner);
        return (w.vif && w.vif->busy()) || (w.gs && w.gs->busy());
    }

    bool onWorker()
    {
        return t_onWorker;
    }

    void shutdown(const void *owner)
    {
        if (t_onWorker)
            return;
        std::unique_ptr<Worker> worker;
        std::unique_ptr<Worker> gsWorker;
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            for (auto it = g_registry.begin(); it != g_registry.end(); ++it)
            {
                if ((*it)->owner != owner)
                    continue;
                worker = std::move((*it)->worker);
                gsWorker = std::move((*it)->gsWorker);
                g_registry.erase(it);
                break;
            }
        }
        if (worker)
        {
            worker->sync();
            worker.reset(); // stops the first stage before the GS stage it feeds
            if (gsWorker)
            {
                gsWorker->sync();
                gsWorker.reset();
            }
            g_workerCount.fetch_sub(1u, std::memory_order_acq_rel);
        }
    }

    // ---- PS2X_VU1_ASYNC_VBLANK=lag -------------------------------------------------------------------

    namespace
    {
        std::atomic<int> g_lagOverride{-1};
        std::mutex g_vblankMutex;
        std::condition_variable g_vblankDone;

        void copyDisplayFields(GSRegisters &dst, const GSRegisters &src)
        {
            dst.pmode = src.pmode;
            dst.smode1 = src.smode1;
            dst.smode2 = src.smode2;
            dst.srfsh = src.srfsh;
            dst.synch1 = src.synch1;
            dst.synch2 = src.synch2;
            dst.syncv = src.syncv;
            dst.dispfb1 = src.dispfb1;
            dst.display1 = src.display1;
            dst.dispfb2 = src.dispfb2;
            dst.display2 = src.display2;
            dst.extbuf = src.extbuf;
            dst.extdata = src.extdata;
            dst.extwrite = src.extwrite;
            dst.bgcolor = src.bgcolor;
        }

        Entry *findEntry(const void *owner)
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            return findLocked(owner);
        }

        // Runs fn after everything queued so far has reached the GS (on the last stage), or now when idle.
        void enqueueOrdered(const void *owner, std::function<void()> fn)
        {
            const Workers w = findWorkers(owner);
            if (!w.vif || (!w.vif->busy() && !(w.gs && w.gs->busy())))
            {
                fn();
                return;
            }
            if (!w.gs)
            {
                enqueue(owner, std::move(fn), 0u, 0u);
                return;
            }
            enqueue(owner, [fn = std::move(fn)]()
                    {
                        if (t_stage1)
                            t_stage1->pushForward(GifForward{nullptr, 0u, {}, fn});
                        else
                            fn(); },
                    0u, 0u);
        }
    }

    void takeBusyNs(uint64_t &vifStageNs, uint64_t &gsStageNs)
    {
        vifStageNs = stats().busyNs.exchange(0u);
        gsStageNs = stats().gsBusyNs.exchange(0u);
    }

    bool displayLag()
    {
        if (!enabled())
            return false;
        const int ov = g_lagOverride.load(std::memory_order_relaxed);
        if (ov >= 0)
            return ov != 0;
        static const bool env = []()
        {
            const char *value = std::getenv("PS2X_VU1_ASYNC_VBLANK");
            const bool lag = value && std::string(value) == "lag";
            if (lag)
                std::fprintf(stderr, "[vu1async] PS2X_VU1_ASYNC_VBLANK=lag: VIF1/VU1/GS may run one frame behind the EE\n");
            return lag;
        }();
        return env;
    }

    void setVBlankLagOverride(int value)
    {
        g_lagOverride.store(value < 0 ? -1 : (value != 0 ? 1 : 0), std::memory_order_relaxed);
    }

    const GSRegisters *displayRegisters(const void *owner, GSRegisters *real)
    {
        if (!displayLag())
            return real;
        std::lock_guard<std::mutex> lock(g_registryMutex);
        Entry &e = entryLocked(owner);
        if (!e.shadow)
        {
            e.shadow = std::make_unique<GSRegisters>();
            copyDisplayFields(*e.shadow, *real);
            e.shadow->csr.store(real->csr.load());
            e.shadow->vsyncTick.store(real->vsyncTick.load());
        }
        return e.shadow.get();
    }

    void mirrorDisplayRegisters(const void *owner, const GSRegisters &real)
    {
        Entry *e = findEntry(owner);
        if (!e || !e->shadow)
            return;
        auto values = std::make_shared<GSRegisters>();
        copyDisplayFields(*values, real);
        GSRegisters *shadow = e->shadow.get();
        enqueueOrdered(owner, [shadow, values]() { copyDisplayFields(*shadow, *values); });
    }

    void onVBlank(const void *owner, uint64_t tick)
    {
        Entry *e = findEntry(owner);
        if (!displayLag() || !e || !e->shadow)
        {
            sync(owner, Reason::VBlank);
            // Lag switched off at run time (setVBlankLagOverride(0), e.g. while a movie plays): the GS backend
            // still reads the shadow made while lag was on, so its tick must keep moving or no frame is captured
            // (magenta screen). After the full drain the shadow is at the same stream point as the real registers.
            if (e && e->shadow)
                e->shadow->vsyncTick.store(tick, std::memory_order_release);
            return;
        }
        const bool stat = statsEnabled();
        const uint32_t r = static_cast<uint32_t>(Reason::VBlank);
        if (stat)
            stats().syncs[r].fetch_add(1u, std::memory_order_relaxed);
        // At most PS2X_VU1_ASYNC_LAG_DEPTH VBlanks behind (default 1: the previous VBlank's marker must have
        // reached the GS). GTA SA draws one game frame every 2-5 VBlanks as one large VIF1 job, so depth 1 makes the
        // EE wait for the whole job at the next VBlank; a deeper lag lets the EE build the next frame meanwhile.
        static const uint64_t s_depth = []() -> uint64_t
        {
            const char *v = std::getenv("PS2X_VU1_ASYNC_LAG_DEPTH");
            const long n = v ? std::strtol(v, nullptr, 10) : 1;
            return static_cast<uint64_t>(n < 1 ? 1 : (n > 8 ? 8 : n));
        }();
        if (e->vblanksDone.load(std::memory_order_acquire) + s_depth <= e->vblanksIssued)
        {
            const uint64_t start = stat ? nowNs() : 0u;
            std::unique_lock<std::mutex> lock(g_vblankMutex);
            const uint64_t target = e->vblanksIssued + 1u - s_depth;
            g_vblankDone.wait(lock, [e, target]() { return e->vblanksDone.load(std::memory_order_acquire) >= target; });
            if (stat)
            {
                stats().waits[r].fetch_add(1u, std::memory_order_relaxed);
                stats().waitNs[r].fetch_add(nowNs() - start, std::memory_order_relaxed);
            }
        }
        ++e->vblanksIssued;
        GSRegisters *shadow = e->shadow.get();
        enqueueOrdered(owner, [e, shadow, tick]()
                       {
                           // The GS backend captures the frame at its first command after this tick change,
                           // i.e. at the same point of the GS stream as with a full drain at VBlank.
                           shadow->vsyncTick.store(tick, std::memory_order_release);
                           {
                               std::lock_guard<std::mutex> lock(g_vblankMutex);
                               e->vblanksDone.fetch_add(1u, std::memory_order_acq_rel);
                           }
                           g_vblankDone.notify_all(); });
    }
}
