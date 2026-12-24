#ifndef PS2_VU1_CAPTURE_H
#define PS2_VU1_CAPTURE_H

// VU1 workload capture (PS2X_VU1_CAPTURE=<dir>) and the on-disk format the replay tool reads.
// Internal to the runtime; not reachable from ps2_runtime.h.
//
// <dir>/vu1_capture.bin : records, each
//     Vu1CaptureRunHeader, VU1State bytes (stateBytes), VU data memory (dataSize bytes),
//     Vu1CaptureRunTrailer, then gifStoredBytes of PATH1 packets as [u32 size][bytes]...
// <dir>/code_<16 hex>.bin : VU1 micro memory (codeSize bytes), written once per distinct hash.
//
// PS2X_VU1_CAPTURE_MAX=N   records to write (default 2000)
// PS2X_VU1_CAPTURE_SKIP=N  VU1 runs to skip before the first record (default 0)
// PS2X_VU0_CAPTURE=1       records VU0 programs instead of VU1 programs

#include <cstddef>
#include <cstdint>

struct VU1State;
class PS2Memory;

namespace ps2vu
{
#pragma pack(push, 1)
    struct Vu1CaptureRunHeader
    {
        char magic[8]; // "PS2XVU1R"
        uint32_t version;
        uint32_t headerBytes;
        uint32_t sequence;
        uint32_t kind; // 0 = MSCAL (execute), 1 = MSCNT (resume)
        uint32_t startPC;
        uint32_t top;
        uint32_t itop;
        uint32_t maxCycles;
        uint32_t codeSize;
        uint32_t dataSize;
        uint64_t codeHash;
        uint32_t stateBytes;
        uint32_t engine; // engine used in the game: 0 reference, 1 fast
        uint64_t cycleAtStart;
    };

    struct Vu1CaptureRunTrailer
    {
        char magic[8]; // "PS2XVU1E"
        uint32_t sequence;
        uint32_t gifPackets;
        uint64_t gifBytes;
        uint64_t cyclesRun;
        uint64_t wallNs;
        uint64_t finalDataHash;
        uint64_t finalRegsHash;
        uint64_t gifHash;
        uint32_t gifStoredBytes;
        uint32_t reserved;
    };
#pragma pack(pop)

    constexpr uint32_t kVu1CaptureVersion = 1u;

    uint64_t hash64(const void *data, size_t bytes, uint64_t seed = 0x9E3779B97F4A7C15ull);
    // Architectural registers only (vf, vi, acc, q, p, i, r, mac, clip, status, pc).
    uint64_t hashVuRegs(const VU1State &state);

    namespace capture
    {
        bool enabled();
        bool ofVu0(); // PS2X_VU0_CAPTURE=1: record the VU0 programs (VCALLMS) instead; same files, 4 KB of code and of data
        // True when this run is recorded; then end() must follow.
        bool begin(uint32_t kind, const VU1State &state, const uint8_t *code, uint32_t codeSize, const uint8_t *data,
                   uint32_t dataSize, const PS2Memory *memory, uint32_t startPC, uint32_t maxCycles, uint64_t cycleAtStart,
                   uint32_t engine);
        void onPath1(const uint8_t *data, uint32_t sizeBytes);
        void end(const VU1State &state, const uint8_t *data, uint32_t dataSize, uint64_t cyclesRun, uint64_t wallNs);
    }
}

#endif
