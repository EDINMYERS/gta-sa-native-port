// ps2x_vu1_aot: VU1 ahead-of-time compiler. Replays VU1 runs captured with PS2X_VU1_CAPTURE=<dir> through
// the trace engine, which compiles every block per entry timing state, then emits the most executed
// compiled blocks as C++ (see src/lib/vu/ps2_vu1_aot.h):
//
//   ps2x_vu1_aot <outDir> <captureDir> [<captureDir>...] [--coverage F] [--files N] [--min-pairs N] [--max-block-pairs N] [--limit N]
//
// --coverage: fraction of the traced pairs the emitted blocks must cover (default 1.0: every block that ran).
// Configure the runtime with -DPS2X_VU1_AOT_DIR=<outDir> to compile the output in, and run with
// PS2X_VU1_ENGINE=aot. The output is derived from the game's microcode: keep it out of public repositories.

#include "ps2_runtime.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "vu/ps2_vu1_aot.h"
#include "vu/ps2_vu1_capture.h"
#include "vu/ps2_vu1_fast.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

// ps2_runtime expects the generated function table; the tool has none.
extern const uint32_t g_ps2RecompiledFunctionTableBase = 0x00000000u;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = PS2_RAM_SIZE;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = (g_ps2RecompiledFunctionTableEnd - g_ps2RecompiledFunctionTableBase) >> 2;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[g_ps2RecompiledFunctionTableSlotCount] = {};

namespace
{
    void gifDrop(void *, const uint8_t *, uint32_t) {}

    // Replays one capture directory (same record format as ps2x_vu1_replay) on `vu`.
    size_t replayDir(const std::filesystem::path &dir, VU1Interpreter &vu, PS2Memory &mem, GS &gs, size_t limit)
    {
        std::ifstream in(dir / "vu1_capture.bin", std::ios::binary);
        if (!in)
        {
            std::fprintf(stderr, "cannot open %s\n", (dir / "vu1_capture.bin").string().c_str());
            return 0;
        }
        std::map<uint64_t, std::vector<uint8_t>> code;
        uint64_t loadedHash = ~0ull;
        size_t n = 0;
        std::vector<uint8_t> state, data, gif;
        while (n < limit)
        {
            ps2vu::Vu1CaptureRunHeader h{};
            ps2vu::Vu1CaptureRunTrailer t{};
            if (!in.read(reinterpret_cast<char *>(&h), sizeof(h)))
                break;
            if (std::memcmp(h.magic, "PS2XVU1R", 8) != 0 || h.version != ps2vu::kVu1CaptureVersion || h.stateBytes != sizeof(VU1State))
            {
                std::fprintf(stderr, "%s: bad or incompatible record #%zu\n", dir.string().c_str(), n);
                break;
            }
            state.resize(h.stateBytes);
            data.resize(h.dataSize);
            if (!in.read(reinterpret_cast<char *>(state.data()), state.size()) ||
                !in.read(reinterpret_cast<char *>(data.data()), data.size()) || !in.read(reinterpret_cast<char *>(&t), sizeof(t)))
                break;
            gif.resize(t.gifStoredBytes);
            if (!gif.empty() && !in.read(reinterpret_cast<char *>(gif.data()), gif.size()))
                break;
            if (h.codeHash != loadedHash)
            {
                auto it = code.find(h.codeHash);
                if (it == code.end())
                {
                    char name[64];
                    std::snprintf(name, sizeof(name), "code_%016llx.bin", static_cast<unsigned long long>(h.codeHash));
                    std::ifstream cin(dir / name, std::ios::binary);
                    it = code.emplace(h.codeHash, std::vector<uint8_t>((std::istreambuf_iterator<char>(cin)), std::istreambuf_iterator<char>())).first;
                    if (it->second.empty())
                        std::fprintf(stderr, "warning: missing %s\n", name);
                }
                std::memcpy(mem.getVU1Code(), it->second.data(), std::min<size_t>(it->second.size(), PS2_VU1_CODE_SIZE));
                mem.markVU1CodeModified();
                loadedHash = h.codeHash;
            }
            std::memcpy(mem.getVU1Data(), data.data(), std::min<size_t>(data.size(), PS2_VU1_DATA_SIZE));
            std::memcpy(&vu.state(), state.data(), sizeof(VU1State));
            ps2vu::setGifSinkOverride(gifDrop, nullptr);
            if (h.kind == 0u)
                vu.execute(mem.getVU1Code(), h.codeSize, mem.getVU1Data(), h.dataSize, gs, &mem, h.startPC, h.top, h.itop, h.maxCycles);
            else
                vu.resume(mem.getVU1Code(), h.codeSize, mem.getVU1Data(), h.dataSize, gs, &mem, h.top, h.itop, h.maxCycles);
            ps2vu::setGifSinkOverride(nullptr, nullptr);
            ++n;
        }
        return n;
    }
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: ps2x_vu1_aot <outDir> <captureDir> [<captureDir>...] [--coverage F] [--files N] "
                             "[--min-pairs N] [--max-block-pairs N] [--limit N]\n");
        return 2;
    }
    const std::string outDir = argv[1];
    std::vector<std::filesystem::path> dirs;
    ps2vu::AotEmitOptions options;
    size_t limit = ~size_t(0);
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--coverage" && i + 1 < argc)
            options.coverage = std::atof(argv[++i]);
        else if (a == "--files" && i + 1 < argc)
            options.files = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        else if (a == "--max-block-pairs" && i + 1 < argc)
            options.maxBlockPairs = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 0));
        else if (a == "--min-pairs" && i + 1 < argc)
            options.minPairs = std::strtoull(argv[++i], nullptr, 0);
        else if (a == "--limit" && i + 1 < argc)
            limit = static_cast<size_t>(std::strtoull(argv[++i], nullptr, 0));
        else
            dirs.emplace_back(a);
    }

    PS2Memory mem;
    if (!mem.initialize())
    {
        std::fprintf(stderr, "PS2Memory init failed\n");
        return 1;
    }
    GS gs; // never reached: PATH1 goes to the sink
    // One interpreter for every capture, so its trace cache (the blocks to emit) holds them all.
    ps2vu::setEngineOverride(ps2vu::Engine::Trace);
    auto vu = std::make_unique<VU1Interpreter>(VU1Interpreter::Unit::VU1);
    size_t runs = 0;
    for (const auto &dir : dirs)
    {
        const size_t n = replayDir(dir, *vu, mem, gs, limit);
        std::printf("%s: %zu runs\n", dir.string().c_str(), n);
        runs += n;
    }
    if (!runs)
    {
        std::fprintf(stderr, "no runs replayed\n");
        return 1;
    }
    std::string summary;
    const bool ok = ps2vu::aotEmit(outDir, options, summary);
    ps2vu::setEngineOverride(ps2vu::Engine::Default);
    std::printf("%s -> %s%s\n", summary.c_str(), outDir.c_str(), ok ? "" : " (write failed)");
    return ok ? 0 : 1;
}
