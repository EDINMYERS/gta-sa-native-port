#include "runtime/gs/ps2_gif_arbiter.h"
#include "ps2_gif_path3.h"
#include "../ps2_vif1_async.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

// GIF path of the packet being handed to the GS (0 = unknown), read by the GS dump recorder (gs_frontend.cpp).
extern uint8_t g_ps2GifCurrentPath;

namespace
{
    // PATH3 goes into the GS stage's batch with one copy, and the buffers of held packets go round. An allocation, a cleared
    // buffer and a free on the other thread for each packet took more than a quarter of the VU1 thread in streets full of
    // textures. PS2X_GIF_PATH3_DIRECT=0: as before.
    bool path3Direct()
    {
        static const bool on = [] { const char *v = std::getenv("PS2X_GIF_PATH3_DIRECT"); return !(v && v[0] == '0'); }();
        return on;
    }

    // A held PATH3 packet has a buffer of its own already: the GS stage gets that, not a second copy, and gives it back
    // when it has run the batch. PS2X_GIF_PATH3_HANDOVER=0: copied into the batch.
    bool path3Handover()
    {
        static const bool on = [] { const char *v = std::getenv("PS2X_GIF_PATH3_HANDOVER"); return !(v && v[0] == '0'); }();
        return on && path3Direct();
    }
    constexpr size_t kHandoverBytes = 512u; // a smaller packet is cheaper to copy
    thread_local std::vector<uint8_t> *t_heldPacket = nullptr; // the packet grantPackets is submitting

    class PacketBuffers
    {
    public:
        std::vector<uint8_t> copyOf(const uint8_t *first, const uint8_t *last)
        {
            std::vector<uint8_t> buffer;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (!m_spare.empty())
                {
                    buffer = std::move(m_spare.back());
                    m_spare.pop_back();
                    m_bytes -= buffer.capacity();
                }
            }
            buffer.assign(first, last);
            return buffer;
        }

        void give(std::vector<uint8_t> &&buffer)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            giveLocked(std::move(buffer));
        }

        void giveAll(std::vector<std::vector<uint8_t>> &buffers)
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (std::vector<uint8_t> &buffer : buffers)
                giveLocked(std::move(buffer));
        }

    private:
        void giveLocked(std::vector<uint8_t> &&buffer)
        {
            const size_t bytes = buffer.capacity();
            if (bytes == 0u || m_bytes + bytes > kMaxBytes || m_spare.size() >= kMaxBuffers)
                return; // the caller's vector frees it
            m_bytes += bytes;
            m_spare.push_back(std::move(buffer));
        }

        static constexpr size_t kMaxBytes = size_t(32u) << 20u;
        static constexpr size_t kMaxBuffers = 4096u;
        std::mutex m_mutex;
        std::vector<std::vector<uint8_t>> m_spare;
        size_t m_bytes = 0u;
    };

    PacketBuffers &packetBuffers()
    {
        static PacketBuffers *buffers = new PacketBuffers; // never destroyed: a worker may still give one back at exit
        return *buffers;
    }
}

GifArbiter::GifArbiter(ProcessPacketFn processFn)
    : m_processFn(std::move(processFn))
{
}

bool GifArbiter::isImagePacket(const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes < 16u)
        return false;

    uint64_t tagLo = 0;
    std::memcpy(&tagLo, data, sizeof(tagLo));
    const uint8_t flg = static_cast<uint8_t>((tagLo >> 58) & 0x3u);
    // FLG=3 ("disabled" in the GS manual) behaves exactly like IMAGE: NLOOP qwords of image data.
    return flg == 2u || flg == 3u;
}

void GifArbiter::submit(GifPathId pathId, const uint8_t *data, uint32_t sizeBytes, bool path2DirectHl)
{
    if (!data || sizeBytes < 16 || !m_processFn)
        return;

    // On the VIF1/VU1 stage (PS2X_VU1_ASYNC=2) a packet with nothing queued before it goes straight into the GS stage's
    // batch: the next drain() on this thread would put it there, in this order, by way of a buffer of its own.
    if ((pathId != GifPathId::Path3 || path3Direct()) && m_queue.empty() && !ps2gif::legacyArbiter())
    {
        if (t_heldPacket && t_heldPacket->data() == data && t_heldPacket->size() == sizeBytes && sizeBytes >= kHandoverBytes && path3Handover() &&
            ps2vif1async::forwardGifPacket(&m_processFn, static_cast<uint8_t>(pathId), std::move(*t_heldPacket)))
            return;
        if (ps2vif1async::forwardGifBytes(&m_processFn, static_cast<uint8_t>(pathId), data, sizeBytes))
            return;
    }

    GifArbiterPacket pkt;
    pkt.pathId = pathId;
    pkt.path2DirectHl = (pathId == GifPathId::Path2) && path2DirectHl;
    pkt.path3Image = (pathId == GifPathId::Path3) && isImagePacket(data, sizeBytes);
    pkt.data.assign(data, data + sizeBytes);
    m_queue.push_back(std::move(pkt));
}

void GifArbiter::drain()
{
    if (!m_processFn || m_queue.empty())
        return;

    // Packets reach this queue in the order the GIF grants them: PS2Memory holds PATH3 packets back while
    // PATH3 is masked and grants them packet by packet (ps2_gif_path3.h), so the queue is forwarded in
    // submission order. Only the legacy model (PS2X_GIF_ARBITER_LEGACY=1) sorts by path priority, which
    // moves later PATH1/PATH2 packets ahead of earlier queued PATH3 ones. Diagnostics / A-B:
    //   PS2X_GIF_ARBITER_FIFO=1   legacy model without the priority sort
    //   PS2X_GIF_ARBITER_STATS=1  print how many drains reordered packets
    static const bool fifoEnv = [] { const char *v = std::getenv("PS2X_GIF_ARBITER_FIFO"); return v && v[0] == '1'; }();
    const bool fifo = fifoEnv || !ps2gif::legacyArbiter();
    static const bool stats = std::getenv("PS2X_GIF_ARBITER_STATS") != nullptr;
    static uint64_t drains = 0u, reorderedDrains = 0u, movedPackets = 0u;
    std::vector<uint32_t> before;
    if (stats)
    {
        before.reserve(m_queue.size());
        for (size_t i = 0; i < m_queue.size(); ++i)
            before.push_back(static_cast<uint32_t>(m_queue[i].pathId) | (static_cast<uint32_t>(i) << 8));
    }
    if (!fifo)
    std::stable_sort(m_queue.begin(), m_queue.end(),
                     [](const GifArbiterPacket &a, const GifArbiterPacket &b)
                     {
                         // DIRECTHL cannot preempt PATH3 IMAGE transfers.
                         if (a.path2DirectHl != b.path2DirectHl || a.path3Image != b.path3Image)
                         {
                             if (a.path3Image && b.path2DirectHl)
                                 return true;
                             if (a.path2DirectHl && b.path3Image)
                                 return false;
                         }
                         return pathPriority(a.pathId) < pathPriority(b.pathId);
                     });
    if (stats)
    {
        ++drains;
        // Path order before vs after: a changed sequence means a later packet overtook an earlier one.
        size_t moved = 0u;
        std::vector<uint32_t> sortedPaths;
        for (const GifArbiterPacket &pkt : m_queue)
            sortedPaths.push_back(static_cast<uint32_t>(pkt.pathId));
        for (size_t i = 0; i < before.size(); ++i)
            moved += (before[i] & 0xFFu) != sortedPaths[i] ? 1u : 0u;
        if (moved != 0u)
        {
            ++reorderedDrains;
            movedPackets += moved;
        }
        if ((drains % 20000u) == 0u)
            std::fprintf(stderr, "[gif:arbiter] drains=%llu reordered=%llu moved packets=%llu (fifo=%d)\n",
                         (unsigned long long)drains, (unsigned long long)reorderedDrains,
                         (unsigned long long)movedPackets, fifo ? 1 : 0);
    }

    for (size_t i = 0; i < m_queue.size(); ++i)
    {
        auto &pkt = m_queue[i];
        if (!pkt.data.empty())
        {
            // PS2X_VU1_ASYNC=2: on the VIF1/VU1 stage the GS work goes to the GS stage, in this order.
            if (ps2vif1async::forwardGifPacket(&m_processFn, static_cast<uint8_t>(pkt.pathId), std::move(pkt.data)))
                continue;
            g_ps2GifCurrentPath = static_cast<uint8_t>(pkt.pathId);
            m_processFn(pkt.data.data(), static_cast<uint32_t>(pkt.data.size()));
            g_ps2GifCurrentPath = 0u;
        }
    }
    m_queue.clear();
}

uint8_t GifArbiter::pathPriority(GifPathId id)
{
    return static_cast<uint8_t>(id);
}

namespace
{
    std::atomic<int> g_legacyOverride{-1};

    // Bytes taken by the GIFtag at data plus its data; *complete is false when the data runs past remaining.
    uint32_t gifTagSpan(const uint8_t *data, uint32_t remaining, bool *eop, bool *complete)
    {
        uint64_t tagLo = 0;
        std::memcpy(&tagLo, data, sizeof(tagLo));
        const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
        const uint32_t flg = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
        uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
        if (nreg == 0u)
            nreg = 16u;
        uint64_t dataQw = 0u;
        if (flg == 0u)
            dataQw = static_cast<uint64_t>(nloop) * nreg;
        else if (flg == 1u)
            dataQw = (static_cast<uint64_t>(nloop) * nreg + 1u) / 2u;
        else
            dataQw = nloop;
        *eop = ((tagLo >> 15) & 1u) != 0u;
        const uint64_t span = 16u + dataQw * 16u;
        *complete = span <= remaining;
        return *complete ? static_cast<uint32_t>(span) : remaining;
    }
}

bool ps2gif::legacyArbiter()
{
    const int ov = g_legacyOverride.load(std::memory_order_relaxed);
    if (ov >= 0)
        return ov != 0;
    static const bool env = [] { const char *v = std::getenv("PS2X_GIF_ARBITER_LEGACY"); return v && v[0] == '1'; }();
    return env;
}

void ps2gif::setLegacyOverride(int value)
{
    g_legacyOverride.store(value < 0 ? -1 : (value != 0 ? 1 : 0), std::memory_order_relaxed);
}

void ps2gif::recyclePackets(std::vector<std::vector<uint8_t>> &packets)
{
    if (path3Direct() && !packets.empty())
        packetBuffers().giveAll(packets);
}

void ps2gif::splitPackets(const uint8_t *data, uint32_t sizeBytes, std::vector<std::vector<uint8_t>> &out)
{
    if (!data)
        return;
    const auto add = [&out](const uint8_t *first, const uint8_t *last)
    {
        if (path3Direct())
            out.push_back(packetBuffers().copyOf(first, last));
        else
            out.emplace_back(first, last);
    };
    sizeBytes &= ~15u;
    uint32_t start = 0u;
    uint32_t pos = 0u;
    while (pos + 16u <= sizeBytes)
    {
        bool eop = false;
        bool complete = false;
        pos += gifTagSpan(data + pos, sizeBytes - pos, &eop, &complete);
        if (!complete)
            break;
        if (eop)
        {
            add(data + start, data + pos);
            start = pos;
        }
    }
    if (start < sizeBytes)
        add(data + start, data + sizeBytes);
}

bool ps2gif::endsAtPacketBoundary(const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes < 16u)
        return false;
    sizeBytes &= ~15u;
    uint32_t pos = 0u;
    bool lastEop = false;
    while (pos + 16u <= sizeBytes)
    {
        bool complete = false;
        pos += gifTagSpan(data + pos, sizeBytes - pos, &lastEop, &complete);
        if (!complete)
            return false;
    }
    return lastEop;
}

void ps2gif::noteGrant(uint32_t packets, uint32_t reason)
{
    static const bool stats = [] { const char *v = std::getenv("PS2X_GIF_PATH3_STATS"); return v && v[0] == '1'; }();
    if (!stats || reason >= kGrantReasonCount || packets == 0u)
        return;
    static uint64_t grants[kGrantReasonCount] = {};
    static uint64_t packetCounts[kGrantReasonCount] = {};
    static uint64_t events = 0u;
    ++grants[reason];
    packetCounts[reason] += packets;
    if ((++events % 5000u) == 0u)
        std::fprintf(stderr,
                     "[gif:path3] grants/packets unmask=%llu/%llu afterP12=%llu/%llu flusha=%llu/%llu vifIdle=%llu/%llu kick=%llu/%llu\n",
                     (unsigned long long)grants[0], (unsigned long long)packetCounts[0],
                     (unsigned long long)grants[1], (unsigned long long)packetCounts[1],
                     (unsigned long long)grants[2], (unsigned long long)packetCounts[2],
                     (unsigned long long)grants[3], (unsigned long long)packetCounts[3],
                     (unsigned long long)grants[4], (unsigned long long)packetCounts[4]);
}

uint32_t ps2gif::grantPackets(std::vector<std::vector<uint8_t>> &fifo, GifArbiter *arbiter,
                              const std::function<void(const uint8_t *, uint32_t)> &callback, uint32_t maxPackets,
                              uint32_t reason)
{
    const size_t count = std::min<size_t>(fifo.size(), maxPackets);
    for (size_t i = 0; i < count; ++i)
    {
        std::vector<uint8_t> &packet = fifo[i];
        if (packet.size() < 16u)
            continue;
        if (arbiter)
        {
            t_heldPacket = &packet;
            arbiter->submit(GifPathId::Path3, packet.data(), static_cast<uint32_t>(packet.size()), false);
            t_heldPacket = nullptr;
        }
        else if (callback)
            callback(packet.data(), static_cast<uint32_t>(packet.size()));
        if (path3Direct() && packet.capacity() != 0u) // 0: it went to the GS stage
            packetBuffers().give(std::move(packet));
    }
    fifo.erase(fifo.begin(), fifo.begin() + static_cast<std::ptrdiff_t>(count));
    noteGrant(static_cast<uint32_t>(count), reason);
    return static_cast<uint32_t>(count);
}
