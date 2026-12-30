#include "ps2_vif1_async.h"
#include "ps2_cores.h"
#include "gs/ps2_gif_path3.h"
#include "ThreadNaming.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

        using ProcessFn = std::function<void(const uint8_t *, uint32_t)>;

        // PATH1 packets of the native programs: written once by the VIF1/VU1 stage and read where they lie by the GS stage.
        // The first stage fills a block from front to back and counts as one user; each batch with a packet in it is another.
        struct PacketBlock
        {
            static constexpr size_t kBytes = size_t(256u) << 10u;
            explicit PacketBlock(size_t size) : memory(new uint8_t[size + 64u]), capacity(size)
            {
                bytes = reinterpret_cast<uint8_t *>((reinterpret_cast<uintptr_t>(memory.get()) + 63u) & ~uintptr_t(63u));
            }
            std::atomic<uint32_t> users{1u};
            std::unique_ptr<uint8_t[]> memory; // not cleared
            uint8_t *bytes = nullptr;          // 64-byte aligned
            size_t capacity = 0u;
            size_t used = 0u; // first stage only
        };

        // What the VIF1/VU1 stage hands to the GS stage in one go. Packets lie behind each other in one buffer, and the
        // batches go round (Worker::takeBatch / giveBatch): a frame has thousands of small packets, and an allocation, a
        // cleared buffer and a free on the other thread for each cost about 15 % of the VU1 thread.
        struct GifBatch
        {
            struct Item
            {
                const ProcessFn *fn = nullptr; // null: calls[index]
                const uint8_t *place = nullptr; // in one of `blocks`
                size_t offset = 0u;            // in bytes, or index = position in `owned`
                uint32_t size = 0u;
                uint32_t index = 0u;
                bool owned = false;
                uint8_t path = 0u;
            };
            std::vector<Item> items;
            std::unique_ptr<uint8_t[]> bytes; // not cleared; 16-byte aligned like every packet in it
            size_t used = 0u;
            size_t capacity = 0u;
            std::vector<std::vector<uint8_t>> owned;  // packets that came in their own buffer (PATH3)
            std::vector<std::function<void()>> calls; // ordered callbacks (VBlank marker, display registers)
            std::vector<PacketBlock *> blocks;        // one user each; given back by Worker::giveBatch

            uint8_t *reserve(size_t size)
            {
                const size_t start = used;
                used += (size + 15u) & ~size_t(15u);
                if (used > capacity)
                {
                    const size_t grown = std::max<size_t>(used + used / 2u, size_t(192u) << 10u);
                    std::unique_ptr<uint8_t[]> larger(new uint8_t[grown]);
                    if (start != 0u)
                        std::memcpy(larger.get(), bytes.get(), start);
                    bytes = std::move(larger);
                    capacity = grown;
                }
                return bytes.get() + start;
            }

            void clear()
            {
                items.clear();
                owned.clear();
                calls.clear();
                used = 0u;
            }

            void run() const
            {
                for (const Item &item : items)
                {
                    if (!item.fn)
                    {
                        calls[item.index]();
                        continue;
                    }
                    g_ps2GifCurrentPath = item.path;
                    if (item.place)
                        (*item.fn)(item.place, item.size);
                    else if (item.owned)
                        (*item.fn)(owned[item.index].data(), item.size);
                    else
                        (*item.fn)(bytes.get() + item.offset, item.size);
                    g_ps2GifCurrentPath = 0u;
                }
            }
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
            return n >= 1ul ? static_cast<size_t>(n) : size_t(64u);
        }();
        const uint64_t kBatchBytes = kBatchPackets * 4096u;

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

        // Which register a sync was for, how often, and what it cost (EE thread only, so no locking).
        struct Site
        {
            uint32_t address = 0u;
            bool write = false;
            uint32_t value = 0u;
            uint32_t count = 0u;
            uint64_t ns = 0u;
        };
        thread_local Site t_site;
        thread_local std::vector<Site> t_sites;

        void countSite(uint64_t ns)
        {
            if (t_site.address == 0u)
                return;
            for (Site &s : t_sites)
                if (s.address == t_site.address && s.write == t_site.write && s.value == t_site.value)
                {
                    ++s.count;
                    s.ns += ns;
                    t_site.address = 0u;
                    return;
                }
            if (t_sites.size() < 64u)
            {
                t_sites.push_back(t_site);
                t_sites.back().count = 1u;
                t_sites.back().ns = ns;
            }
            t_site.address = 0u;
        }

        void printSites(double seconds)
        {
            if (t_sites.empty())
                return;
            std::string line = "[perf:vu1sites] n/s ms/s:";
            char part[96];
            for (Site &s : t_sites)
            {
                if (s.count)
                {
                    std::snprintf(part, sizeof(part), " %c%08X(%X)=%.0f/%.1f", s.write ? 'W' : 'R', s.address, s.value,
                                  s.count / seconds, static_cast<double>(s.ns) * 1e-6 / seconds);
                    line += part;
                }
                s.count = 0u;
                s.ns = 0u;
            }
            std::fprintf(stderr, "%s\n", line.c_str());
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
                for (PacketBlock *block : {m_block, m_lastBlock}) // not to m_next: it may be gone already at exit
                    if (block && block->users.fetch_sub(1u, std::memory_order_acq_rel) == 1u)
                        delete block;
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

            uint64_t submitted()
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                return m_submitted;
            }

            // The next three: VIF1/VU1 stage thread only.
            void pushCall(std::function<void()> call)
            {
                GifBatch &b = openBatch();
                GifBatch::Item item;
                item.index = static_cast<uint32_t>(b.calls.size());
                b.calls.push_back(std::move(call));
                pushItem(item);
            }

            void pushOwned(const ProcessFn *fn, uint8_t path, std::vector<uint8_t> &&data)
            {
                GifBatch &b = openBatch();
                GifBatch::Item item;
                item.fn = fn;
                item.path = path;
                item.owned = true;
                item.index = static_cast<uint32_t>(b.owned.size());
                item.size = static_cast<uint32_t>(data.size());
                b.owned.push_back(std::move(data));
                pushItem(item);
            }

            void pushBytes(const ProcessFn *fn, uint8_t path, const uint8_t *data, uint32_t size)
            {
                GifBatch &b = openBatch();
                GifBatch::Item item;
                item.fn = fn;
                item.path = path;
                item.size = size;
                if (inRoom(data, size))
                {
                    item.place = data;
                    if (b.blocks.empty() || b.blocks.back() != m_block)
                    {
                        m_block->users.fetch_add(1u, std::memory_order_relaxed);
                        b.blocks.push_back(m_block);
                    }
                }
                else
                {
                    item.offset = b.used;
                    std::memcpy(b.reserve(size), data, size);
                }
                pushItem(item);
            }

            uint8_t *packetRoom(size_t bytes, size_t &capacity)
            {
                if (!m_block || m_block->capacity - m_block->used < bytes)
                {
                    if (m_lastBlock)
                        m_next->dropBlock(m_lastBlock);
                    m_lastBlock = m_block; // the caller may still copy out of it
                    m_block = m_next->takeBlock(bytes);
                }
                capacity = m_block->capacity - m_block->used;
                return m_block->bytes + m_block->used;
            }

            void packetsUsed(size_t bytes)
            {
                if (m_block)
                    m_block->used = std::min(m_block->capacity, m_block->used + ((bytes + 63u) & ~size_t(63u)));
            }

            // Batches of this (GS) stage: taken by the stage before it, given back when run. They belong to the later stage
            // because it is stopped last.
            std::unique_ptr<GifBatch> takeBatch()
            {
                {
                    std::lock_guard<std::mutex> lock(m_spareMutex);
                    if (!m_spare.empty())
                    {
                        std::unique_ptr<GifBatch> b = std::move(m_spare.back());
                        m_spare.pop_back();
                        m_spareBytes -= b->capacity;
                        return b;
                    }
                }
                return std::make_unique<GifBatch>();
            }

            void giveBatch(std::unique_ptr<GifBatch> b)
            {
                for (PacketBlock *block : b->blocks)
                    dropBlock(block);
                b->blocks.clear();
                ps2gif::recyclePackets(b->owned);
                b->clear();
                if (b->capacity > (size_t(4u) << 20u))
                    return; // one huge upload: do not keep it
                std::lock_guard<std::mutex> lock(m_spareMutex);
                if (m_spare.size() < 256u && m_spareBytes + b->capacity <= (size_t(96u) << 20u))
                {
                    m_spareBytes += b->capacity;
                    m_spare.push_back(std::move(b));
                }
            }

            // Packet blocks belong to this (GS) stage like the batches.
            PacketBlock *takeBlock(size_t bytes)
            {
                if (bytes <= PacketBlock::kBytes)
                {
                    std::lock_guard<std::mutex> lock(m_spareMutex);
                    if (!m_spareBlocks.empty())
                    {
                        PacketBlock *block = m_spareBlocks.back().release();
                        m_spareBlocks.pop_back();
                        block->users.store(1u, std::memory_order_relaxed);
                        block->used = 0u;
                        return block;
                    }
                }
                return new PacketBlock(std::max(bytes, PacketBlock::kBytes));
            }

            void dropBlock(PacketBlock *block)
            {
                if (block->users.fetch_sub(1u, std::memory_order_acq_rel) != 1u)
                    return;
                std::unique_ptr<PacketBlock> own(block);
                if (own->capacity != PacketBlock::kBytes)
                    return;
                std::lock_guard<std::mutex> lock(m_spareMutex);
                if (m_spareBlocks.size() < 64u)
                    m_spareBlocks.push_back(std::move(own));
            }

        private:
            bool inRoom(const uint8_t *data, uint32_t size) const
            {
                if (!m_block)
                    return false;
                const uintptr_t at = reinterpret_cast<uintptr_t>(data), block = reinterpret_cast<uintptr_t>(m_block->bytes);
                return at >= block + m_block->used && at + size <= block + m_block->capacity;
            }

            struct Job
            {
                std::function<void()> fn;
                uint64_t bytes = 0u;
                uint32_t fbrst = 0u;
            };

            void run()
            {
                ThreadNaming::SetCurrentThreadName(m_name);
                ps2x_cores::claim(m_gsStage ? ps2x_cores::Role::Gs : ps2x_cores::Role::Vu1);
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
                    if (m_next && m_batch)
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
            GifBatch &openBatch()
            {
                if (!m_batch)
                    m_batch = m_next->takeBatch();
                return *m_batch;
            }

            void pushItem(const GifBatch::Item &item)
            {
                m_batchBytes += item.size;
                m_batch->items.push_back(item);
                if (m_batch->items.size() >= kBatchPackets || m_batchBytes >= kBatchBytes)
                    forwardBatch();
            }

            void forwardBatch()
            {
                const uint64_t bytes = m_batchBytes;
                m_batchBytes = 0u;
                // A raw pointer keeps the job within std::function's own storage (no allocation).
                GifBatch *batch = m_batch.release();
                Worker *stage = m_next;
                stage->enqueue([stage, batch]()
                               {
                                   struct Give // also when a packet throws
                                   {
                                       Worker *stage;
                                       GifBatch *batch;
                                       ~Give() { stage->giveBatch(std::unique_ptr<GifBatch>(batch)); }
                                   } give{stage, batch};
                                   batch->run(); },
                               bytes, 0u);
            }

            std::atomic<bool> m_pending{false};
            bool m_stop = false;
            Worker *m_next = nullptr;
            const char *m_name = "";
            bool m_gsStage = false;
            std::unique_ptr<GifBatch> m_batch; // being filled; only touched by this worker's thread
            std::mutex m_spareMutex;
            std::vector<std::unique_ptr<GifBatch>> m_spare;
            size_t m_spareBytes = 0u;
            std::vector<std::unique_ptr<PacketBlock>> m_spareBlocks;
            PacketBlock *m_block = nullptr;     // being filled; only touched by this worker's thread
            PacketBlock *m_lastBlock = nullptr; // the one before it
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
            // onFlip (EE thread): the shadow's tick is the VBlank's plus one for each flip.
            uint64_t lastTick = 0u, flipTicks = 0u;
            uint32_t vblanksSinceFlip = 0u;
            bool flipsShown = false;
            // syncPoll(): markers in the GS stream, one per poll that had new work before it.
            uint64_t pollsIssued = 0u;
            uint64_t pollJobs = 0u;
            std::atomic<uint64_t> pollsDone{0u};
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
        t_stage1->pushOwned(processFn, path, std::move(data));
        return true;
    }

    bool forwardGifBytes(const std::function<void(const uint8_t *, uint32_t)> *processFn, uint8_t path,
                         const uint8_t *data, uint32_t sizeBytes)
    {
        if (!t_stage1 || !processFn)
            return false;
        t_stage1->pushBytes(processFn, path, data, sizeBytes);
        return true;
    }

    uint8_t *packetRoom(size_t bytes, size_t &capacity)
    {
        static const bool on = []() { const char *v = std::getenv("PS2X_VU1_PACKETS_IN_PLACE"); return !(v && v[0] == '0'); }();
        capacity = 0u;
        return on && t_stage1 ? t_stage1->packetRoom(bytes, capacity) : nullptr;
    }

    void packetsUsed(size_t bytes)
    {
        if (t_stage1)
            t_stage1->packetsUsed(bytes);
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
        {
            if (stat)
                countSite(0u);
            return;
        }
        const uint64_t start = stat ? nowNs() : 0u;
        // VIF1/VU1 stage first: its last jobs feed the GS stage before they count as complete.
        bool waited = w.vif->sync();
        if (w.gs)
            waited = w.gs->sync() || waited;
        if (stat)
        {
            countSite(nowNs() - start);
            thread_local uint64_t t_lastPrintNs = 0u;
            const uint64_t now = nowNs();
            if (t_lastPrintNs == 0u)
                t_lastPrintNs = now;
            else if (now - t_lastPrintNs >= 5000000000ull)
            {
                printSites(static_cast<double>(now - t_lastPrintNs) * 1e-9);
                t_lastPrintNs = now;
            }
        }
        if (stat && waited)
        {
            stats().waits[r].fetch_add(1u, std::memory_order_relaxed);
            stats().waitNs[r].fetch_add(nowNs() - start, std::memory_order_relaxed);
        }
    }

    void noteSite(uint32_t address, bool write, uint32_t value)
    {
        if (statsEnabled() && !t_onWorker)
        {
            t_site.address = address;
            t_site.write = write;
            t_site.value = value;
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
        std::unique_ptr<Entry> entry; // queued markers point into it, so it goes last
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
                entry = std::move(*it);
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

        // How far the picture trails the game: from the VBlank on the EE to the GS stream reaching it.
        std::atomic<uint64_t> g_trailNs{0};
        std::atomic<uint64_t> g_trailMaxNs{0};
        std::atomic<uint64_t> g_trailCount{0};
        std::atomic<uint64_t> g_trailTotalNs{0}, g_trailTotalCount{0}; // never reset
        std::atomic<int> g_lagDepth{0}; // setLagDepth(); 0: PS2X_VU1_ASYNC_LAG_DEPTH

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
                            t_stage1->pushCall(fn);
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

    void takePictureTrail(double &averageMs, double &maxMs)
    {
        const uint64_t count = g_trailCount.exchange(0u, std::memory_order_relaxed);
        const uint64_t ns = g_trailNs.exchange(0u, std::memory_order_relaxed);
        maxMs = static_cast<double>(g_trailMaxNs.exchange(0u, std::memory_order_relaxed)) * 1e-6;
        averageMs = count != 0u ? static_cast<double>(ns) * 1e-6 / static_cast<double>(count) : 0.0;
    }

    void pictureTrailTotals(uint64_t &ns, uint64_t &count)
    {
        ns = g_trailTotalNs.load(std::memory_order_relaxed);
        count = g_trailTotalCount.load(std::memory_order_relaxed);
    }

    void setLagDepth(int vblanks)
    {
        g_lagDepth.store(vblanks < 1 ? 0 : (vblanks > 8 ? 8 : vblanks), std::memory_order_relaxed);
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

    namespace
    {
        std::atomic<int> g_pollDepth{-1}; // setPollDepth(); -1: PS2X_VU1_ASYNC_POLL_DEPTH

        int pollDepth()
        {
            const int chosen = g_pollDepth.load(std::memory_order_relaxed);
            if (chosen >= 0)
                return chosen;
            static const int env = []()
            {
                const char *v = std::getenv("PS2X_VU1_ASYNC_POLL_DEPTH");
                // Las Venturas at night: 0 (wait for all of it) 47 fps, 1 53 to 57, 2 a steady 60. A heavy frame is made up for by the next
                // ones instead of stopping the game, and the picture is no further behind than before (1 to 2 ms on average).
                const long n = v ? std::strtol(v, nullptr, 10) : 2;
                return static_cast<int>(n < 0 ? 0 : (n > 4 ? 4 : n));
            }();
            return env;
        }
    }

    void setPollDepth(int polls)
    {
        g_pollDepth.store(polls < 0 ? -1 : (polls > 4 ? 4 : polls), std::memory_order_relaxed);
    }

    bool relaxedPolls()
    {
        return pollDepth() > 0 && displayLag();
    }

    void syncPoll(const void *owner, Reason reason)
    {
        if (t_onWorker)
            return;
        Entry *e = relaxedPolls() ? findEntry(owner) : nullptr;
        if (!e || !e->worker)
        {
            sync(owner, reason);
            return;
        }
        const bool stat = statsEnabled();
        const uint32_t r = static_cast<uint32_t>(reason);
        if (stat)
            stats().syncs[r].fetch_add(1u, std::memory_order_relaxed);
        if ((!e->worker->busy() && !(e->gsWorker && e->gsWorker->busy())) || e->worker->submitted() == e->pollJobs)
        {
            if (stat)
                countSite(0u);
            return; // idle, or nothing new since the last poll
        }
        ++e->pollsIssued;
        enqueueOrdered(owner, [e]()
                       {
                           {
                               std::lock_guard<std::mutex> lock(g_vblankMutex);
                               e->pollsDone.fetch_add(1u, std::memory_order_acq_rel);
                           }
                           g_vblankDone.notify_all(); });
        e->pollJobs = e->worker->submitted();
        const uint64_t depth = static_cast<uint64_t>(pollDepth());
        const uint64_t start = stat ? nowNs() : 0u;
        const uint64_t target = e->pollsIssued > depth ? e->pollsIssued - depth : 0u;
        bool waited = false;
        if (e->pollsDone.load(std::memory_order_acquire) < target)
        {
            std::unique_lock<std::mutex> lock(g_vblankMutex);
            g_vblankDone.wait(lock, [e, target]() { return e->pollsDone.load(std::memory_order_acquire) >= target; });
            waited = true;
        }
        if (stat)
        {
            const uint64_t ns = nowNs() - start;
            countSite(ns);
            if (waited)
            {
                stats().waits[r].fetch_add(1u, std::memory_order_relaxed);
                stats().waitNs[r].fetch_add(ns, std::memory_order_relaxed);
            }
        }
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

    namespace
    {
        void queueDisplayMarker(const void *owner, Entry *e, uint64_t tick);
    }

    void onVBlank(const void *owner, uint64_t tick)
    {
        Entry *e = findEntry(owner);
        if (e)
            e->lastTick = tick;
        if (!displayLag() || !e || !e->shadow)
        {
            sync(owner, Reason::VBlank);
            // Lag switched off at run time (setVBlankLagOverride(0), e.g. while a movie plays): the GS backend
            // still reads the shadow made while lag was on, so its tick must keep moving or no frame is captured
            // (magenta screen). After the full drain the shadow is at the same stream point as the real registers.
            if (e && e->shadow)
                e->shadow->vsyncTick.store(tick + e->flipTicks, std::memory_order_release);
            return;
        }
        if (e->flipsShown)
        {
            if (++e->vblanksSinceFlip <= 3u)
                return;
            e->flipsShown = false;
        }
        queueDisplayMarker(owner, e, tick + e->flipTicks);
    }

    bool onFlip(const void *owner)
    {
        Entry *e = findEntry(owner);
        if (!displayLag() || !e || !e->shadow)
            return false;
        e->flipsShown = true;
        e->vblanksSinceFlip = 0u;
        ++e->flipTicks;
        queueDisplayMarker(owner, e, e->lastTick + e->flipTicks);
        return true;
    }

    namespace
    {
    void queueDisplayMarker(const void *owner, Entry *e, uint64_t tick)
    {
        const uint64_t issuedNs = nowNs();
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
        const int chosen = g_lagDepth.load(std::memory_order_relaxed);
        const uint64_t depth = chosen > 0 ? static_cast<uint64_t>(chosen) : s_depth;
        if (e->vblanksDone.load(std::memory_order_acquire) + depth <= e->vblanksIssued)
        {
            const uint64_t start = stat ? nowNs() : 0u;
            std::unique_lock<std::mutex> lock(g_vblankMutex);
            const uint64_t target = e->vblanksIssued + 1u - depth;
            g_vblankDone.wait(lock, [e, target]() { return e->vblanksDone.load(std::memory_order_acquire) >= target; });
            if (stat)
            {
                stats().waits[r].fetch_add(1u, std::memory_order_relaxed);
                stats().waitNs[r].fetch_add(nowNs() - start, std::memory_order_relaxed);
            }
        }
        ++e->vblanksIssued;
        GSRegisters *shadow = e->shadow.get();
        enqueueOrdered(owner, [e, shadow, tick, issuedNs]()
                       {
                           // The GS backend captures the frame at its first command after this tick change,
                           // i.e. at the same point of the GS stream as with a full drain at VBlank.
                           shadow->vsyncTick.store(tick, std::memory_order_release);
                           const uint64_t trail = nowNs() - issuedNs;
                           g_trailNs.fetch_add(trail, std::memory_order_relaxed);
                           g_trailCount.fetch_add(1u, std::memory_order_relaxed);
                           g_trailTotalNs.fetch_add(trail, std::memory_order_relaxed);
                           g_trailTotalCount.fetch_add(1u, std::memory_order_relaxed);
                           if (trail > g_trailMaxNs.load(std::memory_order_relaxed)) // one writer: the last stage
                               g_trailMaxNs.store(trail, std::memory_order_relaxed);
                           {
                               std::lock_guard<std::mutex> lock(g_vblankMutex);
                               e->vblanksDone.fetch_add(1u, std::memory_order_acq_rel);
                           }
                           g_vblankDone.notify_all(); });
    }
    }
}
