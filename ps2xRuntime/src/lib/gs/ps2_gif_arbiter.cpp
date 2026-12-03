#include "runtime/gs/ps2_gif_arbiter.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// GIF path of the packet being handed to the GS (0 = unknown), read by the GS dump recorder (gs_frontend.cpp).
extern uint8_t g_ps2GifCurrentPath;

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

    GifArbiterPacket pkt;
    pkt.pathId = pathId;
    pkt.path2DirectHl = (pathId == GifPathId::Path2) && path2DirectHl;
    pkt.path3Image = (pathId == GifPathId::Path3) && isImagePacket(data, sizeBytes);
    pkt.data.resize(sizeBytes);
    std::memcpy(pkt.data.data(), data, sizeBytes);
    m_queue.push_back(std::move(pkt));
}

void GifArbiter::drain()
{
    if (!m_processFn)
        return;

    // Packets reach this queue in the order the emulated DMA/VIF/VU produced them; the sort below moves later
    // PATH1/PATH2 packets ahead of earlier queued PATH3 ones (e.g. GIF DMA queued by processPendingTransfers
    // with drain=false, then the first VIF1 XGKICK/DIRECT drains the queue). A draw can then run before the
    // texture upload that preceded it. Diagnostics / A-B:
    //   PS2X_GIF_ARBITER_FIFO=1   keep submission order (no priority sort)
    //   PS2X_GIF_ARBITER_STATS=1  print how many drains reordered packets
    static const bool fifo = [] { const char *v = std::getenv("PS2X_GIF_ARBITER_FIFO"); return v && v[0] == '1'; }();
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
