#include "ps2_vif1_async.h"
#include "ThreadNaming.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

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

        thread_local bool t_onWorker = false;
        thread_local uint32_t t_jobFbrst = 0u;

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
            const uint64_t bytes = take(s.bytes);
            const uint64_t busy = take(s.busyNs);
            const uint64_t fullWaits = take(s.fullWaits);
            const uint64_t fullNs = take(s.fullWaitNs);
            char line[1024];
            int n = std::snprintf(line, sizeof(line),
                                  "[perf:vu1async] jobs/s=%.0f MB/s=%.1f worker_busy=%.1f%% full_waits/s=%.1f (%.1f%%) syncs(n/s wait/s wait%%):",
                                  jobs / seconds, bytes / seconds / (1024.0 * 1024.0), busy * 1e-9 / seconds * 100.0,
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
            Worker()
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
                    stats().jobs.fetch_add(1u, std::memory_order_relaxed);
                    stats().bytes.fetch_add(bytes, std::memory_order_relaxed);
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

        private:
            struct Job
            {
                std::function<void()> fn;
                uint64_t bytes = 0u;
                uint32_t fbrst = 0u;
            };

            void run()
            {
                ThreadNaming::SetCurrentThreadName("VIF1-VU1 async");
                t_onWorker = true;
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
                        stats().busyNs.fetch_add(nowNs() - start, std::memory_order_relaxed);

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
            std::atomic<bool> m_pending{false};
            bool m_stop = false;
            std::thread m_thread;
        };

        struct Entry
        {
            const void *owner = nullptr;
            std::unique_ptr<Worker> worker;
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

        Worker *findWorker(const void *owner)
        {
            if (g_workerCount.load(std::memory_order_acquire) == 0u)
                return nullptr;
            std::lock_guard<std::mutex> lock(g_registryMutex);
            Entry *e = findLocked(owner);
            return e ? e->worker.get() : nullptr;
        }
    }

    bool enabled()
    {
        const int ov = g_override.load(std::memory_order_relaxed);
        if (ov >= 0)
            return ov != 0;
        static const bool env = []()
        {
            const bool on = readFlag("PS2X_VU1_ASYNC");
            if (on)
                std::fprintf(stderr, "[vu1async] PS2X_VU1_ASYNC=1: VIF1/VU1/PATH1-2 run on a worker thread\n");
            return on;
        }();
        return env;
    }

    void setEnabledOverride(int value)
    {
        g_override.store(value < 0 ? -1 : (value != 0 ? 1 : 0), std::memory_order_relaxed);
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
                e.worker = std::make_unique<Worker>();
                g_workerCount.fetch_add(1u, std::memory_order_release);
            }
            worker = e.worker.get();
        }
        worker->enqueue(std::move(job), bytes, fbrst);
    }

    void sync(const void *owner, Reason reason)
    {
        if (t_onWorker)
            return;
        Worker *worker = findWorker(owner);
        if (!worker)
            return;
        const bool stat = statsEnabled();
        const uint32_t r = static_cast<uint32_t>(reason);
        if (stat)
            stats().syncs[r].fetch_add(1u, std::memory_order_relaxed);
        if (!worker->busy())
            return;
        const uint64_t start = stat ? nowNs() : 0u;
        const bool waited = worker->sync();
        if (stat && waited)
        {
            stats().waits[r].fetch_add(1u, std::memory_order_relaxed);
            stats().waitNs[r].fetch_add(nowNs() - start, std::memory_order_relaxed);
        }
    }

    bool busy(const void *owner)
    {
        Worker *worker = findWorker(owner);
        return worker && worker->busy();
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
        {
            std::lock_guard<std::mutex> lock(g_registryMutex);
            for (auto it = g_registry.begin(); it != g_registry.end(); ++it)
            {
                if ((*it)->owner != owner)
                    continue;
                worker = std::move((*it)->worker);
                g_registry.erase(it);
                break;
            }
        }
        if (worker)
        {
            worker->sync();
            worker.reset();
            g_workerCount.fetch_sub(1u, std::memory_order_acq_rel);
        }
    }
}
