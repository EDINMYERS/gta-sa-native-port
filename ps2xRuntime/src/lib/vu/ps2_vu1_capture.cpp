#include "ps2_vu1_capture.h"
#include "runtime/ps2_vu1.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

uint64_t ps2vu::hash64(const void *data, size_t bytes, uint64_t seed)
{
    // Word-wise multiply/rotate mix; fast enough to hash 16 KiB per VU1 run while capturing.
    const uint8_t *p = static_cast<const uint8_t *>(data);
    uint64_t h = seed ^ (bytes * 0xC2B2AE3D27D4EB4Full);
    size_t i = 0;
    for (; i + 8u <= bytes; i += 8u)
    {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        w *= 0x87C37B91114253D5ull;
        w = (w << 31) | (w >> 33);
        h ^= w * 0x4CF5AD432745937Full;
        h = ((h << 27) | (h >> 37)) * 5u + 0x52DCE729u;
    }
    for (; i < bytes; ++i)
        h = (h ^ p[i]) * 0x100000001B3ull;
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 33;
    return h;
}

uint64_t ps2vu::hashVuRegs(const VU1State &s)
{
    uint8_t buf[sizeof(s.vf) + sizeof(s.vi) + sizeof(s.acc) + 7u * 4u + 4u];
    size_t o = 0;
    auto put = [&](const void *v, size_t n)
    {
        std::memcpy(buf + o, v, n);
        o += n;
    };
    put(s.vf, sizeof(s.vf));
    put(s.vi, sizeof(s.vi));
    put(s.acc, sizeof(s.acc));
    put(&s.q, 4);
    put(&s.p, 4);
    put(&s.i, 4);
    put(&s.r, 4);
    put(&s.mac, 4);
    put(&s.clip, 4);
    put(&s.status, 4);
    put(&s.pc, 4);
    return hash64(buf, o);
}

namespace
{
    struct CaptureState
    {
        std::mutex mutex;
        bool initialized = false;
        bool enabled = false;
        std::filesystem::path dir;
        std::FILE *file = nullptr;
        uint32_t maxRecords = 2000u;
        uint32_t skip = 0u;
        uint32_t every = 1; // PS2X_VU1_CAPTURE_EVERY=N: record one run in N, so a capture spans a whole play session
        uint64_t seen = 0u;
        uint32_t written = 0u;
        std::unordered_set<uint64_t> codeHashes;
        const PS2Memory *hashMemory = nullptr;
        uint64_t hashGeneration = ~0ull;
        uint64_t lastCodeHash = 0u;
        // current record
        bool active = false;
        uint32_t sequence = 0u;
        uint32_t gifPackets = 0u;
        uint64_t gifBytes = 0u;
        uint64_t gifHash = 0u;
        std::vector<uint8_t> gif;
    };

    CaptureState &cs()
    {
        static CaptureState state;
        return state;
    }

    uint32_t envU32(const char *name, uint32_t fallback)
    {
        const char *v = std::getenv(name);
        if (!v || !*v)
            return fallback;
        return static_cast<uint32_t>(std::strtoul(v, nullptr, 0));
    }

    void initOnce(CaptureState &c)
    {
        if (c.initialized)
            return;
        c.initialized = true;
        const char *dir = std::getenv("PS2X_VU1_CAPTURE");
        if (!dir || !*dir)
            return;
        c.dir = dir;
        std::error_code ec;
        std::filesystem::create_directories(c.dir, ec);
        c.file = std::fopen((c.dir / "vu1_capture.bin").string().c_str(), "wb");
        if (!c.file)
        {
            std::fprintf(stderr, "[vu1capture] cannot open %s\n", (c.dir / "vu1_capture.bin").string().c_str());
            return;
        }
        c.maxRecords = envU32("PS2X_VU1_CAPTURE_MAX", 2000u);
        c.skip = envU32("PS2X_VU1_CAPTURE_SKIP", 0u);
        c.every = std::max(1u, envU32("PS2X_VU1_CAPTURE_EVERY", 1u));
        c.enabled = true;
        std::fprintf(stderr, "[vu1capture] writing up to %u VU1 runs (skipping %u) to %s\n", c.maxRecords, c.skip,
                     c.dir.string().c_str());
    }
}

bool ps2vu::capture::enabled()
{
    static const bool on = []()
    {
        const char *v = std::getenv("PS2X_VU1_CAPTURE");
        return v && *v;
    }();
    return on;
}

bool ps2vu::capture::ofVu0()
{
    static const bool on = []()
    {
        const char *v = std::getenv("PS2X_VU0_CAPTURE");
        return v && *v == '1';
    }();
    return on;
}

bool ps2vu::capture::begin(uint32_t kind, const VU1State &state, const uint8_t *code, uint32_t codeSize,
                           const uint8_t *data, uint32_t dataSize, const PS2Memory *memory, uint32_t startPC,
                           uint32_t maxCycles, uint64_t cycleAtStart, uint32_t engine)
{
    CaptureState &c = cs();
    std::lock_guard<std::mutex> lock(c.mutex);
    initOnce(c);
    if (!c.enabled || c.active)
        return false;
    const uint64_t index = c.seen++;
    if (index < c.skip || (index - c.skip) % c.every != 0u)
        return false;
    if (c.written >= c.maxRecords)
    {
        if (c.written == c.maxRecords)
        {
            std::fprintf(stderr, "[vu1capture] done: %u records in %s\n", c.written, c.dir.string().c_str());
            std::fflush(c.file);
            ++c.written;
        }
        return false;
    }

    // Code hash: recomputed only when the tracked code generation changes (or for untracked code).
    uint64_t codeHash;
    const bool tracked = memory && code == memory->getVU1Code();
    if (tracked && memory == c.hashMemory && memory->getVU1CodeGeneration() == c.hashGeneration)
        codeHash = c.lastCodeHash;
    else
    {
        codeHash = hash64(code, codeSize);
        if (tracked)
        {
            c.hashMemory = memory;
            c.hashGeneration = memory->getVU1CodeGeneration();
            c.lastCodeHash = codeHash;
        }
    }
    if (c.codeHashes.insert(codeHash).second)
    {
        char name[64];
        std::snprintf(name, sizeof(name), "code_%016llx.bin", static_cast<unsigned long long>(codeHash));
        if (std::FILE *f = std::fopen((c.dir / name).string().c_str(), "wb"))
        {
            std::fwrite(code, 1, codeSize, f);
            std::fclose(f);
        }
    }

    Vu1CaptureRunHeader h{};
    std::memcpy(h.magic, "PS2XVU1R", 8);
    h.version = kVu1CaptureVersion;
    h.headerBytes = sizeof(h);
    h.sequence = c.written;
    h.kind = kind;
    h.startPC = startPC;
    h.top = state.top;
    h.itop = state.itop;
    h.maxCycles = maxCycles;
    h.codeSize = codeSize;
    h.dataSize = dataSize;
    h.codeHash = codeHash;
    h.stateBytes = sizeof(VU1State);
    h.engine = engine;
    h.cycleAtStart = cycleAtStart;
    std::fwrite(&h, sizeof(h), 1, c.file);
    std::fwrite(&state, sizeof(VU1State), 1, c.file);
    std::fwrite(data, 1, dataSize, c.file);

    c.active = true;
    c.sequence = h.sequence;
    c.gifPackets = 0u;
    c.gifBytes = 0u;
    c.gifHash = 0u;
    c.gif.clear();
    return true;
}

void ps2vu::capture::onPath1(const uint8_t *data, uint32_t sizeBytes)
{
    CaptureState &c = cs();
    if (!c.active || ofVu0()) // these packets are VU1's, from another thread
        return;
    ++c.gifPackets;
    c.gifBytes += sizeBytes;
    c.gifHash = hash64(data, sizeBytes, c.gifHash ^ 0xA5A5A5A5u);
    const size_t o = c.gif.size();
    c.gif.resize(o + 4u + sizeBytes);
    std::memcpy(c.gif.data() + o, &sizeBytes, 4);
    std::memcpy(c.gif.data() + o + 4u, data, sizeBytes);
}

void ps2vu::capture::end(const VU1State &state, const uint8_t *data, uint32_t dataSize, uint64_t cyclesRun, uint64_t wallNs)
{
    CaptureState &c = cs();
    std::lock_guard<std::mutex> lock(c.mutex);
    if (!c.active)
        return;
    Vu1CaptureRunTrailer t{};
    std::memcpy(t.magic, "PS2XVU1E", 8);
    t.sequence = c.sequence;
    t.gifPackets = c.gifPackets;
    t.gifBytes = c.gifBytes;
    t.cyclesRun = cyclesRun;
    t.wallNs = wallNs;
    t.finalDataHash = hash64(data, dataSize);
    t.finalRegsHash = hashVuRegs(state);
    t.gifHash = c.gifHash;
    t.gifStoredBytes = static_cast<uint32_t>(c.gif.size());
    std::fwrite(&t, sizeof(t), 1, c.file);
    if (!c.gif.empty())
        std::fwrite(c.gif.data(), 1, c.gif.size(), c.file);
    c.active = false;
    ++c.written;
    std::fflush(c.file); // the game may be closed at any point; keep every finished record on disk
}
