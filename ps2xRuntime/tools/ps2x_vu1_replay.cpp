// ps2x_vu1_replay: replays VU1 microprogram runs captured with PS2X_VU1_CAPTURE=<dir> through the
// reference, fast and/or trace VU1 engines, reports microseconds per program and checks that the engines
// (and the game run that produced the capture) agree bit for bit on VU data memory, VU registers and
// PATH1 (XGKICK) output.
//
//   ps2x_vu1_replay <captureDir> [--iters N] [--engine all|both|ref|fast|trace|aot] [--limit N] [--instant-kick] [--verbose]
//
// PATH1 packets are collected instead of being sent to a GS, so the times are interpreter-only.

#include "ps2_runtime.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "vu/ps2_vu1_aot.h"
#include "vu/ps2_vu1_capture.h"
#include "vu/ps2_vu1_fast.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

// ps2_runtime expects the generated function table; the replay tool has none.
extern const uint32_t g_ps2RecompiledFunctionTableBase = 0x00000000u;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = PS2_RAM_SIZE;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = (g_ps2RecompiledFunctionTableEnd - g_ps2RecompiledFunctionTableBase) >> 2;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[g_ps2RecompiledFunctionTableSlotCount] = {};

namespace
{
    struct Record
    {
        ps2vu::Vu1CaptureRunHeader header{};
        std::vector<uint8_t> state;
        std::vector<uint8_t> data;
        ps2vu::Vu1CaptureRunTrailer trailer{};
        std::vector<uint8_t> gif;
    };

    struct Result
    {
        uint64_t dataHash = 0;
        uint64_t regsHash = 0;
        uint64_t cycles = 0;
        std::vector<uint8_t> gif; // [u32 size][bytes]...
    };

    void gifSink(void *context, const uint8_t *data, uint32_t size)
    {
        auto *out = static_cast<std::vector<uint8_t> *>(context);
        const size_t o = out->size();
        out->resize(o + 4u + size);
        std::memcpy(out->data() + o, &size, 4);
        std::memcpy(out->data() + o + 4u, data, size);
    }

    bool loadRecords(const std::filesystem::path &dir, std::vector<Record> &records, size_t limit)
    {
        std::ifstream in(dir / "vu1_capture.bin", std::ios::binary);
        if (!in)
        {
            std::fprintf(stderr, "cannot open %s\n", (dir / "vu1_capture.bin").string().c_str());
            return false;
        }
        while (records.size() < limit)
        {
            Record r;
            if (!in.read(reinterpret_cast<char *>(&r.header), sizeof(r.header)))
                break;
            if (std::memcmp(r.header.magic, "PS2XVU1R", 8) != 0 || r.header.version != ps2vu::kVu1CaptureVersion)
            {
                std::fprintf(stderr, "bad record header at #%zu\n", records.size());
                return false;
            }
            if (r.header.stateBytes != sizeof(VU1State))
            {
                std::fprintf(stderr, "VU1State size differs (capture %u, tool %zu): rebuild the tool from the same branch\n",
                             r.header.stateBytes, sizeof(VU1State));
                return false;
            }
            r.state.resize(r.header.stateBytes);
            r.data.resize(r.header.dataSize);
            if (!in.read(reinterpret_cast<char *>(r.state.data()), r.state.size()) ||
                !in.read(reinterpret_cast<char *>(r.data.data()), r.data.size()) ||
                !in.read(reinterpret_cast<char *>(&r.trailer), sizeof(r.trailer)))
                break; // truncated last record (game closed mid-run)
            if (std::memcmp(r.trailer.magic, "PS2XVU1E", 8) != 0)
            {
                std::fprintf(stderr, "bad record trailer at #%zu\n", records.size());
                return false;
            }
            r.gif.resize(r.trailer.gifStoredBytes);
            if (!r.gif.empty() && !in.read(reinterpret_cast<char *>(r.gif.data()), r.gif.size()))
                break;
            records.push_back(std::move(r));
        }
        return true;
    }

    struct Engine
    {
        const char *name;
        ps2vu::Engine kind;
        double totalNs = 0.0;
        ps2vu::AotStats aot{}; // aot engine: counters of the first (warm-up) pass
        std::vector<Result> results;
    };

    void runPass(Engine &engine, const std::vector<Record> &records, const std::map<uint64_t, std::vector<uint8_t>> &code,
                 PS2Memory &mem, GS &gs, bool keepResults)
    {
        ps2vu::setEngineOverride(engine.kind);
        if (engine.kind == ps2vu::Engine::Aot)
            ps2vu::aotResetStats();
        auto vu = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
        uint64_t loadedHash = ~0ull;
        std::vector<uint8_t> gifOut;
        if (keepResults)
            engine.results.assign(records.size(), {});
        for (size_t idx = 0; idx < records.size(); ++idx)
        {
            const Record &r = records[idx];
            if (r.header.codeHash != loadedHash)
            {
                const auto it = code.find(r.header.codeHash);
                if (it != code.end())
                {
                    std::memcpy(mem.getVU1Code(), it->second.data(), std::min<size_t>(it->second.size(), PS2_VU1_CODE_SIZE));
                    mem.markVU1CodeModified();
                }
                loadedHash = r.header.codeHash;
            }
            std::memcpy(mem.getVU1Data(), r.data.data(), std::min<size_t>(r.data.size(), PS2_VU1_DATA_SIZE));
            std::memcpy(&vu->state(), r.state.data(), sizeof(VU1State));
            gifOut.clear();
            ps2vu::setGifSinkOverride(gifSink, &gifOut);
            const uint64_t before = vu->state().cycles;
            const auto t0 = std::chrono::steady_clock::now();
            if (r.header.kind == 0u)
                vu->execute(mem.getVU1Code(), r.header.codeSize, mem.getVU1Data(), r.header.dataSize, gs, &mem,
                            r.header.startPC, r.header.top, r.header.itop, r.header.maxCycles);
            else
                vu->resume(mem.getVU1Code(), r.header.codeSize, mem.getVU1Data(), r.header.dataSize, gs, &mem,
                           r.header.top, r.header.itop, r.header.maxCycles);
            const auto t1 = std::chrono::steady_clock::now();
            ps2vu::setGifSinkOverride(nullptr, nullptr);
            engine.totalNs += static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
            if (keepResults)
            {
                Result &res = engine.results[idx];
                res.dataHash = ps2vu::hash64(mem.getVU1Data(), r.header.dataSize);
                res.regsHash = ps2vu::hashVuRegs(vu->state());
                res.cycles = vu->state().cycles - before;
                res.gif = gifOut;
            }
        }
        if (engine.kind == ps2vu::Engine::Aot && keepResults)
            engine.aot = ps2vu::aotStats();
        ps2vu::setEngineOverride(ps2vu::Engine::Default);
    }
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: ps2x_vu1_replay <captureDir> [--iters N] [--engine all|both|ref|fast|trace|aot] [--limit N] "
                             "[--instant-kick] [--verbose]\n");
        return 2;
    }
    const std::filesystem::path dir = argv[1];
    int iters = 5;
    std::string engineArg = "all";
    size_t limit = ~size_t(0);
    bool verbose = false;
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--iters" && i + 1 < argc)
            iters = std::max(1, std::atoi(argv[++i]));
        else if (a == "--engine" && i + 1 < argc)
            engineArg = argv[++i];
        else if (a == "--limit" && i + 1 < argc)
            limit = static_cast<size_t>(std::strtoull(argv[++i], nullptr, 0));
        else if (a == "--instant-kick")
            ps2vu::setInstantXgkickOverride(1);
        else if (a == "--verbose")
            verbose = true;
    }

    std::vector<Record> records;
    if (!loadRecords(dir, records, limit) || records.empty())
    {
        std::fprintf(stderr, "no records\n");
        return 1;
    }
    std::map<uint64_t, std::vector<uint8_t>> code;
    for (const Record &r : records)
    {
        if (code.count(r.header.codeHash))
            continue;
        char name[64];
        std::snprintf(name, sizeof(name), "code_%016llx.bin", static_cast<unsigned long long>(r.header.codeHash));
        std::ifstream in(dir / name, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (bytes.empty())
            std::fprintf(stderr, "warning: missing %s\n", name);
        code[r.header.codeHash] = std::move(bytes);
    }

    PS2Memory mem;
    if (!mem.initialize())
    {
        std::fprintf(stderr, "PS2Memory init failed\n");
        return 1;
    }
    GS gs; // never reached: PATH1 goes to the sink

    std::vector<Engine> engines;
    const bool all = engineArg == "all";
    if (all || engineArg == "both" || engineArg == "ref")
        engines.push_back({"ref", ps2vu::Engine::Reference});
    if (all || engineArg == "both" || engineArg == "fast")
        engines.push_back({"fast", ps2vu::Engine::Fast});
    if (all || engineArg == "trace")
        engines.push_back({"trace", ps2vu::Engine::Trace});
    if (all || engineArg == "aot")
        engines.push_back({"aot", ps2vu::Engine::Aot});

    uint64_t captureGifBytes = 0, resumes = 0;
    for (const Record &r : records)
    {
        captureGifBytes += r.trailer.gifBytes;
        resumes += r.header.kind == 1u;
    }
    std::printf("records=%zu (mscnt=%llu) microcode=%zu gifKB=%.1f iters=%d\n", records.size(),
                static_cast<unsigned long long>(resumes), code.size(), captureGifBytes / 1024.0, iters);

    // Warm-up + results, then timed passes interleaved across engines (the machine may be shared);
    // the median pass is reported.
    for (Engine &e : engines)
        runPass(e, records, code, mem, gs, true);
    std::vector<std::vector<double>> passNs(engines.size());
    for (int it = 0; it < iters; ++it)
    {
        for (size_t i = 0; i < engines.size(); ++i)
        {
            engines[i].totalNs = 0.0;
            runPass(engines[i], records, code, mem, gs, false);
            passNs[i].push_back(engines[i].totalNs);
        }
    }
    std::vector<double> median(engines.size());
    for (size_t i = 0; i < engines.size(); ++i)
    {
        std::vector<double> v = passNs[i];
        std::sort(v.begin(), v.end());
        median[i] = v[v.size() / 2u];
        std::printf("%-5s %.2f us/program median (min %.2f max %.2f; %.1f ms per pass)\n", engines[i].name,
                    median[i] / records.size() / 1000.0, v.front() / records.size() / 1000.0,
                    v.back() / records.size() / 1000.0, median[i] / 1e6);
    }
    for (size_t i = 1; i < engines.size(); ++i)
        std::printf("speedup %s vs %s: %.2fx\n", engines[i].name, engines[0].name, median[0] / std::max(1.0, median[i]));
    for (size_t i = 2; i < engines.size(); ++i)
        std::printf("speedup %s vs %s: %.2fx\n", engines[i].name, engines[i - 1].name, median[i - 1] / std::max(1.0, median[i]));
    for (const Engine &e : engines)
    {
        if (e.kind != ps2vu::Engine::Aot)
            continue;
        const ps2vu::AotStats &s = e.aot; // first pass (includes compiling the variants)
        std::printf("aot: table %zu functions; pairs by AOT code %.2f%%, by trace %.2f%%, interpreted %.2f%%; "
                    "variants bound %llu, missed %llu\n",
                    ps2vu::aotTableSize(), 100.0 * s.aotPairs / std::max<uint64_t>(1u, s.pairs),
                    100.0 * s.tracePairs / std::max<uint64_t>(1u, s.pairs),
                    100.0 * (s.pairs - std::min(s.pairs, s.aotPairs + s.tracePairs)) / std::max<uint64_t>(1u, s.pairs),
                    static_cast<unsigned long long>(s.bound), static_cast<unsigned long long>(s.missed));
    }

    // Verification: every engine against the first one, and against the game capture.
    int status = 0;
    for (size_t e = 1; e < engines.size(); ++e)
    {
        size_t mismatches = 0;
        for (size_t i = 0; i < records.size(); ++i)
        {
            const Result &a = engines[0].results[i], &b = engines[e].results[i];
            if (a.dataHash != b.dataHash || a.regsHash != b.regsHash || a.cycles != b.cycles || a.gif != b.gif)
            {
                if (mismatches < 10u || verbose)
                    std::printf("  %s/%s mismatch #%zu: data %d regs %d cycles %llu/%llu gif %zu/%zu bytes%s\n",
                                engines[0].name, engines[e].name, i, a.dataHash != b.dataHash, a.regsHash != b.regsHash,
                                static_cast<unsigned long long>(a.cycles), static_cast<unsigned long long>(b.cycles),
                                a.gif.size(), b.gif.size(), a.gif == b.gif ? "" : " (differ)");
                ++mismatches;
            }
        }
        std::printf("%s vs %s: %zu/%zu records bit-identical (data, regs, cycles, PATH1)\n", engines[0].name,
                    engines[e].name, records.size() - mismatches, records.size());
        if (mismatches)
            status = 3;
    }
    for (const Engine &e : engines)
    {
        size_t same = 0;
        for (size_t i = 0; i < records.size(); ++i)
        {
            const Result &a = e.results[i];
            const Record &r = records[i];
            if (a.dataHash == r.trailer.finalDataHash && a.regsHash == r.trailer.finalRegsHash && a.gif == r.gif)
                ++same;
            else if (verbose)
                std::printf("  %s vs capture mismatch #%zu (kind %u)\n", e.name, i, r.header.kind);
        }
        std::printf("%s vs game capture: %zu/%zu records identical\n", e.name, same, records.size());
    }
    return status;
}
