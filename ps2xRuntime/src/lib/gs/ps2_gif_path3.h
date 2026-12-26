#pragma once
// Runtime-private GIF PATH3 helpers (not included by generated code).
//
// PATH3 model (default): PATH3 data that cannot go to the GS yet (MSKPATH3 set) waits in PS2Memory's PATH3
// FIFO split into GIF packets (EOP boundaries). Packets are granted to the arbiter, which forwards in
// submission order, the way the GIF would start them:
//   - unmask (MSKPATH3 0, VIF1 reset): PATH3 starts the next packet at once; later VIF1 commands come
//     before it ends, so exactly one packet is granted ("MSKPATH3 0; MSKPATH3 1" lets one packet through);
//   - after each PATH1/PATH2 packet that ends at EOP while PATH3 is unmasked: one more packet;
//   - FLUSHA while unmasked, the end of a VIF1 transfer while unmasked (time passes), and a GIF DMA kick
//     while unmasked: all pending packets.
// A granted packet is never overtaken (masking takes effect at the next packet boundary).
// PS2X_GIF_ARBITER_LEGACY=1 restores the old behaviour (priority sort in drain, all masked packets released
// on unmask).
#include <cstdint>
#include <functional>
#include <vector>

class GifArbiter;

namespace ps2gif
{
    bool legacyArbiter();
    // Tests: 1 = legacy, 0 = new model, -1 = environment.
    void setLegacyOverride(int value);

    // Splits a PATH3 byte stream into GIF packets ending at EOP (an incomplete tail is kept as the last entry).
    void splitPackets(const uint8_t *data, uint32_t sizeBytes, std::vector<std::vector<uint8_t>> &out);
    // True when the data is whole GIF packets: every tag's data is present and the last tag has EOP.
    bool endsAtPacketBoundary(const uint8_t *data, uint32_t sizeBytes);

    // Moves up to maxPackets packets from the front of fifo to the arbiter (or the callback without one) and
    // returns how many moved. Does not drain the arbiter.
    uint32_t grantPackets(std::vector<std::vector<uint8_t>> &fifo, GifArbiter *arbiter,
                          const std::function<void(const uint8_t *, uint32_t)> &callback, uint32_t maxPackets,
                          uint32_t reason);

    // Buffers of PATH3 packets that went to the GS stage as they were: back into the pool splitPackets takes them from.
    void recyclePackets(std::vector<std::vector<uint8_t>> &packets);

    // PS2X_GIF_PATH3_STATS=1 counters.
    void noteGrant(uint32_t packets, uint32_t reason);
    enum GrantReason : uint32_t
    {
        kGrantUnmask = 0,
        kGrantAfterPath12 = 1,
        kGrantFlusha = 2,
        kGrantVifIdle = 3,
        kGrantKick = 4,
        kGrantReasonCount = 5,
    };
}
