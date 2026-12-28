// Fast VU micro-mode engine. See ps2_vu1_fast.h for what it keeps from the reference interpreter
// (ps2_vu1_core.cpp / _upper.cpp / _lower.cpp) and what it does differently. Every behaviour here is
// a transcription of the reference; comments name the reference function when the rule is subtle.

#include "ps2_vu1_fast.h"
#include "ps2_vu1_detail.h"
#include "ps2_vu1_aot.h"
#include "runtime/ps2_vu1.h"
#include "runtime/ps2_memory.h"
#include "runtime/gs/gs_frontend.h"

#include <ps2_log.h>

#include <algorithm>
#include <atomic>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>
#include <utility>

#if defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h>
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#if defined(_MSC_VER)
#define VU_INLINE __forceinline
#else
#define VU_INLINE inline __attribute__((always_inline))
#endif
#define VU_INLINE_FMAC inline

namespace ps2vu
{
    namespace
    {
        std::atomic<int> g_engineOverride{static_cast<int>(Engine::Default)};
        std::atomic<int> g_instantOverride{-1};

        Engine envEngine()
        {
            static const Engine engine = []()
            {
                const char *v = std::getenv("PS2X_VU1_ENGINE");
                if (!v || !*v)
                    return aotTableSize() > 0u ? Engine::Aot : Engine::Trace; // 12-09: AOT when a generated table is linked (bit-identical on vu1cap_airport, 1.6x vs trace; misses fall back to trace)
                if (v[0] == 'r' || v[0] == 'R' || v[0] == '0')
                    return Engine::Reference;
                if (v[0] == 't' || v[0] == 'T' || v[0] == '2')
                    return Engine::Trace;
                if (v[0] == 'f' || v[0] == 'F' || v[0] == '1')
                    return Engine::Fast;
                if (v[0] == 'a' || v[0] == 'A' || v[0] == '3')
                    return Engine::Aot;
                return Engine::Trace;
            }();
            return engine;
        }

        Engine selectedEngine()
        {
            const int o = g_engineOverride.load(std::memory_order_relaxed);
            if (o >= 0)
                return static_cast<Engine>(o);
            return envEngine();
        }

        bool envInstantXgkick()
        {
            static const bool instant = []()
            {
                const char *v = std::getenv("PS2X_VU1_FAST");
                return v && *v && v[0] != '0';
            }();
            return instant;
        }
    }

    void setEngineOverride(Engine engine) { g_engineOverride.store(static_cast<int>(engine), std::memory_order_relaxed); }

    bool fastEngineSelected() { return selectedEngine() != Engine::Reference; }

    bool traceEngineSelected()
    {
        const Engine e = selectedEngine();
        return e == Engine::Trace || e == Engine::Aot;
    }

    bool aotEngineSelected() { return selectedEngine() == Engine::Aot; }

    void setInstantXgkickOverride(int value) { g_instantOverride.store(value, std::memory_order_relaxed); }

    bool instantXgkickSelected()
    {
        const int o = g_instantOverride.load(std::memory_order_relaxed);
        if (o >= 0)
            return o != 0;
        return envInstantXgkick();
    }
}

#include "ps2_vu1_fast_impl.h"
#include "ps2_vu1_hle.h"


ps2vu::FastVu::FastVu(bool vu1) : m_impl(std::make_unique<Impl>(vu1)) { aotTrackEngine(m_impl.get(), true); }
ps2vu::FastVu::~FastVu() { aotTrackEngine(m_impl.get(), false); }

void ps2vu::FastVu::resetAll(const VU1State &state)
{
    m_impl->cyc = 0;
    m_impl->resetPipelines(state.clip);
}

void ps2vu::FastVu::resetPipelines(const VU1State &state) { m_impl->resetPipelines(state.clip); }

void ps2vu::FastVu::clearStop() { m_impl->stopRequested = false; }

uint64_t ps2vu::FastVu::cycle() const { return m_impl->cyc; }

void ps2vu::FastVu::run(VU1State &state, uint8_t *code, uint32_t codeSize, uint8_t *data, uint32_t dataSize, GS &gs,
                        PS2Memory *memory, uint32_t maxCycles, bool collectStats, RunCounters &out)
{
    // VU1 HLE (PS2X_VU1_HLE=1): a whole run of a known microprogram, natively. Only from a clean state: empty
    // pipelines (after MSCAL or a completed program), nothing stopped.
    if (m_impl->vu1 && hle::enabled() && !m_impl->stopRequested && !m_impl->pending() && maxCycles > 0u)
    {
        uint64_t cycles = 0;
        bool ended = false;
        const bool handled = hle::tryRun(state, code, codeSize, data, dataSize, &gs, memory,
                                         memory ? memory->getVU1CodeGeneration() : 0u, maxCycles, cycles, ended);
        {
            static std::atomic<uint64_t> s_calls{0};
            if (((s_calls.fetch_add(1, std::memory_order_relaxed) + 1u) & 0xFFFFu) == 0u)
            {
                const hle::Stats s = hle::stats();
                std::fprintf(stderr, "[vu1 hle] calls=%llu runs=%llu partial=%llu declined=%llu rolledBack=%llu\n",
                             static_cast<unsigned long long>(s_calls.load()), static_cast<unsigned long long>(s.runs),
                             static_cast<unsigned long long>(s.partial), static_cast<unsigned long long>(s.declined),
                             static_cast<unsigned long long>(s.rolledBack));
                char lit[256];
                if (hle::litRwCounts(lit, sizeof(lit)))
                    std::fprintf(stderr, "[vu1 hle] litRW %s\n", lit);
            }
        }
        if (handled)
        {
            m_impl->cyc += cycles;
            m_impl->workingClip = state.clip;
            state.cycles = m_impl->cyc;
            if (ended || cycles >= maxCycles)
            {
                out = RunCounters{};
                out.cycles = cycles;
                out.programEnded = ended;
                return;
            }
            // The rest of the run on the engine, from state.pc with empty pipelines.
            m_impl->run(state, code, codeSize, data, dataSize, gs, memory, maxCycles - static_cast<uint32_t>(cycles),
                        collectStats, out);
            out.cycles += cycles;
            return;
        }
    }
    m_impl->run(state, code, codeSize, data, dataSize, gs, memory, maxCycles, collectStats, out);
}
