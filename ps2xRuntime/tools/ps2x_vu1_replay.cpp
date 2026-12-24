// ps2x_vu1_replay: replays VU1 microprogram runs captured with PS2X_VU1_CAPTURE=<dir> through the
// reference, fast and/or trace VU1 engines, reports microseconds per program and checks that the engines
// (and the game run that produced the capture) agree bit for bit on VU data memory, VU registers and
// PATH1 (XGKICK) output.
//
//   ps2x_vu1_replay <captureDir> [--iters N] [--engine all|both|<list of ref,fast,trace,aot,hle>] [--limit N] [--instant-kick] [--verbose]
//
// PATH1 packets are collected instead of being sent to a GS, so the times are interpreter-only.

#include "ps2_runtime.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "vu/ps2_vu0_native.h"
#include "vu/ps2_vu1_aot.h"
#include "vu/ps2_vu1_capture.h"
#include "vu/ps2_vu1_fast.h"
#include "vu/ps2_vu1_hle.h"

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
        VU1State state{};              // final registers (ref and hle engines)
        std::vector<uint8_t> data;     // final VU data memory (ref and hle engines)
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
        bool hle = false; // the engine plus PS2X_VU1_HLE
        bool vu0Native = false; // native VU0 programs (ps2_vu0_native.h)
        double totalNs = 0.0;
        std::vector<double> recordNs; // per record, summed over the timed passes (--profile)
        ps2vu::AotStats aot{}; // aot engine: counters of the first (warm-up) pass
        ps2vu::hle::Stats hleStats{}; // hle engine: first pass
        std::vector<Result> results;
    };

    void runPass(Engine &engine, const std::vector<Record> &records, const std::map<uint64_t, std::vector<uint8_t>> &code,
                 PS2Memory &mem, GS &gs, bool keepResults)
    {
        ps2vu::setEngineOverride(engine.kind);
        ps2vu::hle::setOverride(engine.hle ? 1 : 0);
        if (engine.hle)
            ps2vu::hle::resetStats();
        if (engine.kind == ps2vu::Engine::Aot)
            ps2vu::aotResetStats();
        auto vu1 = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
        auto vu0 = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU0);
        uint64_t loadedHash = ~0ull;
        std::vector<uint8_t> gifOut;
        if (keepResults)
            engine.results.assign(records.size(), {});
        for (size_t idx = 0; idx < records.size(); ++idx)
        {
            const Record &r = records[idx];
            const bool isVu0 = r.header.codeSize == PS2_VU0_CODE_SIZE; // PS2X_VU0_CAPTURE
            VU1Interpreter *const vu = isVu0 ? vu0.get() : vu1.get();
            uint8_t *const vuCode = isVu0 ? mem.getVU0Code() : mem.getVU1Code();
            uint8_t *const vuData = isVu0 ? mem.getVU0Data() : mem.getVU1Data();
            if (r.header.codeHash != loadedHash)
            {
                const auto it = code.find(r.header.codeHash);
                if (it != code.end())
                {
                    std::memcpy(vuCode, it->second.data(), std::min<size_t>(it->second.size(), r.header.codeSize));
                    isVu0 ? mem.markVU0CodeModified() : mem.markVU1CodeModified();
                }
                loadedHash = r.header.codeHash;
            }
            // Records need not follow each other (PS2X_VU1_CAPTURE_EVERY): drop what the last one left in the pipelines.
            vu->reset();
            std::memcpy(vuData, r.data.data(), std::min<size_t>(r.data.size(), PS2_VU1_DATA_SIZE));
            std::memcpy(&vu->state(), r.state.data(), sizeof(VU1State));
            gifOut.clear();
            ps2vu::setGifSinkOverride(gifSink, &gifOut);
            const uint64_t before = vu->state().cycles;
            const auto t0 = std::chrono::steady_clock::now();
            uint64_t nativeCycles = 0u;
            if (engine.vu0Native && isVu0 && ps2vu::runVu0Native(vu->state(), vuCode, r.header.codeSize, r.header.startPC, &nativeCycles))
                vu->state().cycles += nativeCycles;
            else if (r.header.kind == 0u)
                vu->execute(vuCode, r.header.codeSize, vuData, r.header.dataSize, gs, &mem,
                            r.header.startPC, r.header.top, r.header.itop, r.header.maxCycles);
            else
                vu->resume(vuCode, r.header.codeSize, vuData, r.header.dataSize, gs, &mem,
                           r.header.top, r.header.itop, r.header.maxCycles);
            const auto t1 = std::chrono::steady_clock::now();
            ps2vu::setGifSinkOverride(nullptr, nullptr);
            const double ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
            engine.totalNs += ns;
            if (!keepResults && !engine.recordNs.empty())
                engine.recordNs[idx] += ns;
            if (keepResults)
            {
                Result &res = engine.results[idx];
                res.dataHash = ps2vu::hash64(vuData, r.header.dataSize);
                res.regsHash = ps2vu::hashVuRegs(vu->state());
                res.cycles = vu->state().cycles - before;
                res.gif = gifOut;
                if (engine.hle || engine.kind == ps2vu::Engine::Reference)
                {
                    res.state = vu->state();
                    res.data.assign(vuData, vuData + r.header.dataSize);
                }
            }
        }
        if (engine.kind == ps2vu::Engine::Aot && keepResults)
            engine.aot = ps2vu::aotStats();
        if (engine.hle && keepResults)
            engine.hleStats = ps2vu::hle::stats();
        ps2vu::hle::setOverride(-1);
        ps2vu::setEngineOverride(ps2vu::Engine::Default);
    }
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: ps2x_vu1_replay <captureDir> [--iters N] [--engine all|both|<list of ref,fast,trace,aot,hle>] [--limit N] "
                             "[--instant-kick] [--verbose]\n");
        return 2;
    }
    const std::filesystem::path dir = argv[1];
    int iters = 5;
    std::string engineArg = "all";
    size_t limit = ~size_t(0);
    bool verbose = false;
    bool profile = false; // time per microprogram (code hash, entry pc, MSCAL/MSCNT) for every engine
    std::string pcTraceHash; // --pctrace <code hash prefix|any> <entry pc hex>
    uint32_t pcTraceEntry = 0;
    uint32_t maxCyclesOverride = 0;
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
        else if (a == "--max-cycles" && i + 1 < argc) // replay with a different per-run VU budget than captured
            maxCyclesOverride = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 0));
        else if (a == "--verbose")
            verbose = true;
        else if (a == "--profile")
            profile = true;
        else if (a == "--pctrace" && i + 2 < argc)
        {
            pcTraceHash = argv[++i];
            pcTraceEntry = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 16));
        }
    }

    std::vector<Record> records;
    if (!loadRecords(dir, records, limit) || records.empty())
    {
        std::fprintf(stderr, "no records\n");
        return 1;
    }
    if (maxCyclesOverride)
        for (Record &r : records)
            r.header.maxCycles = maxCyclesOverride;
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

    if (!pcTraceHash.empty())
    {
        // Executed-pair histogram (pc -> times issued) over the records of one microprogram, stepping the fast
        // engine one cycle at a time. Also prints the end pc of every run (which E-bit it left through).
        ps2vu::setEngineOverride(ps2vu::Engine::Fast);
        std::map<uint32_t, uint64_t> hist;
        std::map<uint32_t, uint64_t> cyc; // cycles (issue + stall) per pc
        std::map<uint32_t, uint64_t> ends;
        std::vector<uint8_t> gifOut;
        const char *seqEnv = std::getenv("PS2X_PCTRACE_SEQ"); // per-cycle issue log of the Nth matching run (1 = first)
        const size_t seqRun = seqEnv ? static_cast<size_t>(std::strtoul(seqEnv, nullptr, 0)) : 0u;
        const bool seqDump = seqRun != 0u;
        size_t matched = 0;
        for (const Record &r : records)
        {
            char h[32];
            std::snprintf(h, sizeof(h), "%016llx", static_cast<unsigned long long>(r.header.codeHash));
            VU1State st;
            std::memcpy(&st, r.state.data(), sizeof(st));
            const uint32_t entry = r.header.kind == 0u ? r.header.startPC : st.pc;
            if ((pcTraceHash != "any" && std::string(h).rfind(pcTraceHash, 0) != 0) || entry != pcTraceEntry)
                continue;
            ++matched;
            const auto &bytes = code[r.header.codeHash];
            std::memcpy(mem.getVU1Code(), bytes.data(), std::min<size_t>(bytes.size(), PS2_VU1_CODE_SIZE));
            mem.markVU1CodeModified();
            std::memcpy(mem.getVU1Data(), r.data.data(), std::min<size_t>(r.data.size(), PS2_VU1_DATA_SIZE));
            ps2vu::FastVu fv(true);
            fv.resetPipelines(st);
            if (r.header.kind == 0u)
            {
                st.pc = r.header.startPC;
                st.ebit = st.haltAfterDelaySlot = st.stoppedByD = st.stoppedByT = st.branchPending = false;
                st.branchTarget = st.branchDelay = 0;
                st.vf[0][0] = st.vf[0][1] = st.vf[0][2] = 0.0f;
                st.vf[0][3] = 1.0f;
            }
            st.top = r.header.top;
            st.itop = r.header.itop;
            gifOut.clear();
            ps2vu::setGifSinkOverride(gifSink, &gifOut);
            for (uint32_t step = 0; step < 70000u; ++step)
            {
                const uint32_t pc = st.pc;
                ps2vu::RunCounters rc;
                fv.run(st, mem.getVU1Code(), r.header.codeSize, mem.getVU1Data(), r.header.dataSize, gs, &mem, 1u, false, rc);
                if (rc.pairs)
                    ++hist[pc];
                ++cyc[pc];
                if (seqDump && matched == seqRun)
                    std::printf("seq %5u %s %04x mac %04x vi05 %d vi06 %d vi01 %d vi02 %d\n", step, rc.pairs ? "issue" : "stall", pc, st.mac & 0xFFFFu, st.vi[5], st.vi[6], st.vi[1], st.vi[2]);
                if (rc.programEnded)
                {
                    ++ends[pc];
                    break;
                }
            }
            ps2vu::setGifSinkOverride(nullptr, nullptr);
        }
        std::printf("pctrace %s entry %04x: %zu runs\n", pcTraceHash.c_str(), pcTraceEntry, matched);
        for (const auto &[pc, n] : ends)
            std::printf("end %04x %llu\n", pc, static_cast<unsigned long long>(n));
        for (const auto &[pc, n] : hist)
            std::printf("%04x %llu cyc %llu\n", pc, static_cast<unsigned long long>(n), static_cast<unsigned long long>(cyc[pc]));
        return 0;
    }

    std::vector<Engine> engines;
    // --engine: all, both (ref,fast), or a comma list of ref, fast, trace, aot, hle (aot engine + PS2X_VU1_HLE).
    // The first engine is the reference the others are checked against.
    const std::string list = engineArg == "all" ? "ref,fast,trace,aot,hle" : engineArg == "both" ? "ref,fast" : engineArg;
    auto has = [&](const char *name) { return ("," + list + ",").find(std::string(",") + name + ",") != std::string::npos; };
    if (has("ref"))
        engines.push_back({"ref", ps2vu::Engine::Reference});
    if (has("fast"))
        engines.push_back({"fast", ps2vu::Engine::Fast});
    if (has("trace"))
        engines.push_back({"trace", ps2vu::Engine::Trace});
    if (has("aot"))
        engines.push_back({"aot", ps2vu::Engine::Aot});
    if (has("hle"))
        engines.push_back({"hle", ps2vu::Engine::Aot, true});
    if (has("vu0")) // native VU0 programs (PS2X_VU0_CAPTURE records), the rest on the trace engine
    {
        engines.push_back({"vu0", ps2vu::Engine::Trace});
        engines.back().vu0Native = true;
    }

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
    if (profile)
        for (Engine &e : engines)
            e.recordNs.assign(records.size(), 0.0);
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

    if (profile)
    {
        struct Prog
        {
            double ns = 0.0;
            uint64_t runs = 0, cycles = 0, gifBytes = 0;
        };
        for (const Engine &e : engines)
        {
            std::map<std::pair<uint64_t, uint32_t>, Prog> progs;
            double total = 0.0;
            for (size_t i = 0; i < records.size(); ++i)
            {
                const Record &r = records[i];
                VU1State st;
                std::memcpy(&st, r.state.data(), sizeof(st));
                const uint32_t pc = r.header.kind == 0u ? r.header.startPC : st.pc;
                Prog &p = progs[{r.header.codeHash, pc | (r.header.kind << 31)}];
                p.ns += e.recordNs[i];
                p.runs += 1u;
                p.cycles += r.trailer.cyclesRun;
                p.gifBytes += r.trailer.gifBytes;
                total += e.recordNs[i];
            }
            std::vector<std::pair<std::pair<uint64_t, uint32_t>, Prog>> sorted(progs.begin(), progs.end());
            std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second.ns > b.second.ns; });
            std::printf("profile %s: code hash, entry pc, MSCAL/MSCNT, runs, %% of time, cumulative %%, us/run, cycles/run, PATH1 bytes/run\n",
                        e.name);
            double cum = 0.0;
            for (const auto &[key, p] : sorted)
            {
                cum += p.ns;
                std::printf("  %016llx pc=%04x %s runs=%6llu %5.1f%% cum %5.1f%% %8.2f us %8.0f cyc %7.0f B\n",
                            static_cast<unsigned long long>(key.first), key.second & 0x7FFFFFFFu, (key.second >> 31) ? "cnt" : "cal",
                            static_cast<unsigned long long>(p.runs), 100.0 * p.ns / std::max(1.0, total),
                            100.0 * cum / std::max(1.0, total), p.ns / iters / p.runs / 1000.0, double(p.cycles) / p.runs,
                            double(p.gifBytes) / p.runs);
            }
        }
    }

    // Verification: every engine against the first one, and against the game capture.
    int status = 0;
    std::map<std::pair<uint64_t, uint32_t>, ps2vu::hle::Liveness> liveness; // per microcode and end pc
    for (size_t e = 1; e < engines.size(); ++e)
    {
        size_t mismatches = 0;
        if (engines[e].hle)
        {
            // HLE: data memory, PATH1, end pc and the registers/flags the microcode can observe afterwards must match;
            // cycles are an estimate (reported, not compared).
            uint64_t cyclesDiffer = 0, deadRegsDiffer = 0;
            for (size_t i = 0; i < records.size(); ++i)
            {
                const Result &a = engines[0].results[i], &b = engines[e].results[i];
                // What the next run can read: an MSCAL at pc 0 or an MSCNT where this run ended (reference end pc;
                // a different HLE end pc is a mismatch by itself).
                const std::pair<uint64_t, uint32_t> key{records[i].header.codeHash, a.state.pc};
                auto it = liveness.find(key);
                if (it == liveness.end())
                {
                    const auto &c = code[records[i].header.codeHash];
                    it = liveness.emplace(key, ps2vu::hle::exitLivenessAt(c.data(), static_cast<uint32_t>(c.size()), a.state.pc)).first;
                }
                const std::string regs = ps2vu::hle::compareLive(a.state, b.state, it->second);
                cyclesDiffer += a.cycles != b.cycles;
                deadRegsDiffer += a.regsHash != b.regsHash && regs.empty();
                if (a.dataHash != b.dataHash || !regs.empty() || a.gif != b.gif)
                {
                    if (mismatches < 10u || verbose)
                    {
                        size_t firstData = 0;
                        while (firstData < a.data.size() && a.data[firstData] == b.data[firstData])
                            ++firstData;
                        std::printf("  %s/%s mismatch #%zu (kind %u pc %04x code %016llx): data %s regs %s gif %zu/%zu bytes%s\n",
                                    engines[0].name, engines[e].name, i, records[i].header.kind,
                                    records[i].header.kind ? reinterpret_cast<const VU1State *>(records[i].state.data())->pc : records[i].header.startPC,
                                    static_cast<unsigned long long>(records[i].header.codeHash),
                                    a.dataHash != b.dataHash ? ("qword " + std::to_string(firstData / 16u)).c_str() : "ok",
                                    regs.empty() ? "ok" : regs.c_str(), a.gif.size(), b.gif.size(), a.gif == b.gif ? "" : " (differ)");
                        // The first few differing qwords (input, reference, other engine).
                        int shown = 0;
                        for (size_t q = firstData / 16u; q * 16u < a.data.size() && shown < 4; ++q)
                        {
                            if (std::memcmp(a.data.data() + q * 16u, b.data.data() + q * 16u, 16) == 0)
                                continue;
                            ++shown;
                            uint32_t in[4], ra[4], rb[4];
                            std::memcpy(in, records[i].data.data() + q * 16u, 16);
                            std::memcpy(ra, a.data.data() + q * 16u, 16);
                            std::memcpy(rb, b.data.data() + q * 16u, 16);
                            std::printf("    qword %4zu in %08x %08x %08x %08x | %s %08x %08x %08x %08x | %s %08x %08x %08x %08x\n", q,
                                        in[0], in[1], in[2], in[3], engines[0].name, ra[0], ra[1], ra[2], ra[3], engines[e].name,
                                        rb[0], rb[1], rb[2], rb[3]);
                        }
                    }
                    ++mismatches;
                }
            }
            const ps2vu::hle::Stats &hs = engines[e].hleStats;
            std::printf("%s vs %s: %zu/%zu records identical (data, PATH1, end pc, live registers/flags); HLE ran %llu, partial %llu, declined %llu, rolled back %llu; "
                        "cycles differ in %llu, dead registers differ in %llu\n",
                        engines[0].name, engines[e].name, records.size() - mismatches, records.size(),
                        static_cast<unsigned long long>(hs.runs), static_cast<unsigned long long>(hs.partial), static_cast<unsigned long long>(hs.declined),
                        static_cast<unsigned long long>(hs.rolledBack), static_cast<unsigned long long>(cyclesDiffer),
                        static_cast<unsigned long long>(deadRegsDiffer));
            if (mismatches)
                status = 3;
            continue;
        }
        for (size_t i = 0; i < records.size(); ++i)
        {
            const Result &a = engines[0].results[i], &b = engines[e].results[i];
            if (a.dataHash != b.dataHash || a.regsHash != b.regsHash || a.cycles != b.cycles || a.gif != b.gif)
            {
                if (mismatches < 10u || verbose)
                    std::printf("  %s/%s mismatch #%zu (pc %04x to %04x): data %d regs %d cycles %llu/%llu gif %zu/%zu bytes%s\n",
                                engines[0].name, engines[e].name, i, records[i].header.startPC, a.state.pc, a.dataHash != b.dataHash, a.regsHash != b.regsHash,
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
        if (e.hle)
            continue; // dead registers are not reproduced: checked against the reference above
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
