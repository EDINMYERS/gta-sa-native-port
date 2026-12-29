// VU1 HLE dispatcher, liveness analysis and verification helpers. See ps2_vu1_hle.h.

#include "ps2_vu1_hle_impl.h"
#include "ps2_vu1_capture.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>

namespace ps2vu
{
namespace hle
{
    namespace
    {
        std::atomic<int> g_override{-1};
        std::atomic<uint64_t> g_runs{0}, g_partial{0}, g_declined{0}, g_rolledBack{0}, g_retried{0};

        bool envEnabled()
        {
            static const bool on = []()
            {
                const char *v = std::getenv("PS2X_VU1_HLE");
                return v && *v && v[0] != '0';
            }();
            return on;
        }

        using RunFn = Result (*)(Ctx &, uint32_t entryPc, bool mscal);

        // A program is the microcode in [0, regionBytes) (hash64 of those bytes) entered at one of `entries`.
        struct Program
        {
            const char *name;
            uint32_t regionBytes;
            uint64_t regionHash;
            std::array<uint32_t, 4> entries; // MSCAL start pcs / MSCNT resume pcs it handles (~0u: unused)
            RunFn run;
        };

        // Hashes of microcode regions, not the microcode: the code itself is game data and stays out of the
        // repository (tools: ps2x_vu1_dis <code.bin> hash <bytes>).
        const Program kPrograms[] = {
            // RenderWare PS2 world pipeline (GTA SA buildings: compressed vertices, day/night prelight, backface
            // cull, frustum clipper). pc 0: MSCAL (setup + batch), 0x2468: MSCNT (next batch).
            {"worldA", 0x2648u, 0x429670de61cf32f1ull, {0x0000u, 0x2468u, ~0u, ~0u}, &runWorldA},
            // RenderWare PS2 skinned pipeline (GTA SA peds/characters: 4-bone matrix blend, lights, cull/clip,
            // projection). Two variants loaded by the game share [0, 0x3110). pc 0: MSCAL, 0x2f38: MSCNT.
            {"skin", 0x3110u, 0x0be158e9500054e5ull, {0x0000u, 0x2f38u, ~0u, ~0u}, &runSkin},
            // RenderWare PS2 day/night building pipeline (GTA SA buildings with two prelight colours blended by
            // 974: decompression, strip cull, projection). Several variants share [0, 0x27c8) (they differ in the
            // clipper's output routine). pc 0: MSCAL, 0x25e8: MSCNT.
            {"buildingDN", 0x27c8u, 0xea80a4f8dc5e4b4cull, {0x0000u, 0x25e8u, ~0u, ~0u}, &runBuildingDN},
            // RenderWare PS2 lit pipeline with a per-material extra pass chosen from 969.w (GTA SA gameplay, probably
            // vehicles: decompression, light list, projection). pc 0: MSCAL, 0x2c98: MSCNT.
            // The first entry also knows the extra passes (0x2f18 - 0x38d0); it must come before the shorter region.
            {"litFX+passes", 0x38d0u, 0xd175396864fab3b5ull, {0x0000u, 0x2c98u, ~0u, ~0u}, &runLitFXPasses},
            {"litFX", 0x2f18u, 0xe58bc1a9f982740cull, {0x0000u, 0x2c98u, ~0u, ~0u}, &runLitFX},
            // The same lit pipeline without extra passes (other buffers, one output). pc 0: MSCAL, 0x29d0: MSCNT.
            {"lit", 0x29e0u, 0x83dec4adf9ea31d1ull, {0x0000u, 0x29d0u, ~0u, ~0u}, &runLitPlain},
            // Points to rotated quads (GTA SA gameplay, 2D-projected sprites). pc 0: MSCAL, 0x3c8: MSCNT.
            {"sprites", 0x3d8u, 0x46007d73c954ff2eull, {0x0000u, 0x03c8u, ~0u, ~0u}, &runSprites},
            // Grass (GTA SA gameplay: random blades on ground triangles). Several variants share [0, 0x1240). pc 0: MSCAL,
            // 0x858: MSCNT.
            {"grass", 0x1240u, 0x3026291a39b85b8aull, {0x0000u, 0x0858u, ~0u, ~0u}, &runGrass},
            // The sea near the camera (GTA SA gameplay: patches of waves). pc 0: MSCAL, 0x390: MSCNT.
            {"sea", 0x1a50u, 0xa9ca8be7e070b93eull, {0x0000u, 0x0390u, ~0u, ~0u}, &runSea},
            // RenderWare PS2 lit pipeline for uncompressed models (GTA SA interiors: furniture). Several variants share [0, 0x3978).
            // pc 0: MSCAL, 0x3968: MSCNT. Path without clipping only.
            {"litRW", 0x3978u, 0xad2db4a4be13b0c9ull, {0x0000u, 0x3968u, ~0u, ~0u}, &runLitRW},
            // Day/night pipeline for models with normals and a reflection pass (GTA SA interiors). Two variants share [0, 0x1910).
            // pc 0: MSCAL, 0x1468: MSCNT. Path without clipping only.
            {"prelitEnv", 0x1910u, 0xcef7cc790ce74167ull, {0x0000u, 0x1468u, ~0u, ~0u}, &runPrelitEnv},
        };

        struct CacheEntry
        {
            const uint8_t *code = nullptr;
            uint64_t generation = 0;
            uint32_t codeSize = 0;
            int programMask = 0; // bit i: kPrograms[i] matches the code
        };
        thread_local CacheEntry t_cache;

        int matchPrograms(const uint8_t *code, uint32_t codeSize)
        {
            int mask = 0;
            for (size_t i = 0; i < std::size(kPrograms); ++i)
            {
                const Program &p = kPrograms[i];
                if (p.regionBytes <= codeSize && hash64(code, p.regionBytes) == p.regionHash)
                    mask |= 1 << i;
            }
            return mask;
        }

        // Hash of the whole micro memory, four independent lanes: about 0.6 us for 16 KiB. hash64 over every program's
        // region takes about 5 us, and the game uploads microcode many times a frame.
        uint64_t codeKey(const uint8_t *code, uint32_t codeSize)
        {
            constexpr uint64_t kMul = 0x9E3779B97F4A7C15ull;
            uint64_t h[4] = {codeSize, 0x87C37B91114253D5ull, 0x4CF5AD432745937Full, 0xC2B2AE3D27D4EB4Full};
            const auto mix = [](uint64_t v, uint64_t w)
            {
                v = (v ^ w) * kMul;
                return (v << 29) | (v >> 35);
            };
            uint32_t i = 0;
            // PS2X_VU1_FAST_KEY=0: without the wide sums. 64 bytes at a time: a product of the halves of (data ^ key) per
            // 8 bytes, the key changing with the position, plus the data itself in the neighbouring lane; mixed below
            // every 1 KiB and at the end.
            static const bool wide = []() { const char *v = std::getenv("PS2X_VU1_FAST_KEY"); return !(v && v[0] == '0'); }();
            if (wide && codeSize >= 64u)
            {
                __m128i a[4], k[4];
                for (uint32_t l = 0; l < 4u; ++l)
                {
                    a[l] = _mm_set_epi64x(static_cast<int64_t>(h[l]), static_cast<int64_t>(h[l] * kMul));
                    k[l] = _mm_set_epi64x(static_cast<int64_t>(0xBE4BA423396CFEB8ull * (2u * l + 1u)), static_cast<int64_t>(0x1CAD21F72C81017Cull * (2u * l + 3u)));
                }
                const __m128i step = _mm_set_epi64x(static_cast<int64_t>(0xDB979083E96DD4DEull), static_cast<int64_t>(0x1F67B3B7A4A44072ull));
                const __m128i odd = _mm_set1_epi64x(0x9E3779B1);
                for (; i + 64u <= codeSize; i += 64u)
                {
                    for (uint32_t l = 0; l < 4u; ++l)
                    {
                        const __m128i w = _mm_loadu_si128(reinterpret_cast<const __m128i *>(code + i + l * 16u));
                        const __m128i x = _mm_xor_si128(w, k[l]);
                        a[l] = _mm_add_epi64(a[l], _mm_add_epi64(_mm_mul_epu32(x, _mm_srli_epi64(x, 32)), _mm_shuffle_epi32(w, _MM_SHUFFLE(1, 0, 3, 2))));
                        k[l] = _mm_add_epi64(k[l], step);
                    }
                    if ((i & 0x3C0u) == 0x3C0u)
                        for (uint32_t l = 0; l < 4u; ++l)
                        {
                            const __m128i x = _mm_xor_si128(_mm_xor_si128(a[l], _mm_srli_epi64(a[l], 47)), k[l]);
                            a[l] = _mm_add_epi64(_mm_mul_epu32(x, odd), _mm_slli_epi64(_mm_mul_epu32(_mm_srli_epi64(x, 32), odd), 32));
                        }
                }
                for (uint32_t l = 0; l < 4u; ++l)
                {
                    alignas(16) uint64_t s[2];
                    _mm_store_si128(reinterpret_cast<__m128i *>(s), a[l]);
                    h[l] = mix(mix(h[l], s[0]), s[1]);
                }
            }
            for (; i + 32u <= codeSize; i += 32u)
            {
                uint64_t w[4];
                std::memcpy(w, code + i, 32);
                h[0] = mix(h[0], w[0]);
                h[1] = mix(h[1], w[1]);
                h[2] = mix(h[2], w[2]);
                h[3] = mix(h[3], w[3]);
            }
            for (; i < codeSize; ++i)
                h[0] = mix(h[0], code[i]);
            return mix(mix(mix(h[0], h[1]), h[2]), h[3]);
        }

        // Programs of a microcode seen before on this thread, by codeKey.
        int knownPrograms(const uint8_t *code, uint32_t codeSize)
        {
            struct Known
            {
                uint64_t key;
                int mask;
            };
            thread_local std::vector<Known> known;
            const uint64_t key = codeKey(code, codeSize);
            for (const Known &k : known)
                if (k.key == key)
                    return k.mask;
            const int mask = matchPrograms(code, codeSize);
            if (known.size() >= 512u)
                known.clear();
            known.push_back({key, mask});
            return mask;
        }
    }

    void setOverride(int value) { g_override.store(value, std::memory_order_relaxed); }

    bool enabled()
    {
        const int o = g_override.load(std::memory_order_relaxed);
        if (o >= 0)
            return o != 0;
        return envEnabled();
    }

    Stats stats()
    {
        Stats s;
        s.runs = g_runs.load(std::memory_order_relaxed);
        s.partial = g_partial.load(std::memory_order_relaxed);
        s.declined = g_declined.load(std::memory_order_relaxed);
        s.rolledBack = g_rolledBack.load(std::memory_order_relaxed);
        s.retried = g_retried.load(std::memory_order_relaxed);
        return s;
    }

    void resetStats()
    {
        g_runs.store(0);
        g_partial.store(0);
        g_declined.store(0);
        g_rolledBack.store(0);
        g_retried.store(0);
    }

    std::vector<std::string> programNames()
    {
        std::vector<std::string> out;
        for (const Program &p : kPrograms)
        {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%s (code [0,%#x) hash %016llx)", p.name, p.regionBytes,
                          static_cast<unsigned long long>(p.regionHash));
            out.push_back(buf);
        }
        return out;
    }

    bool tryRun(VU1State &state, const uint8_t *code, uint32_t codeSize, uint8_t *data, uint32_t dataSize, GS *gs,
                PS2Memory *memory, uint64_t generation, uint32_t maxCycles, uint64_t &cyclesOut, bool &programEnded)
    {
        if (state.branchPending || state.ebit || state.haltAfterDelaySlot || (state.pc & 7u) != 0u || !data ||
            dataSize != 0x4000u || state.dBitEnabled || state.tBitEnabled)
            return false;
        int mask;
        if (generation != 0u && t_cache.code == code && t_cache.generation == generation && t_cache.codeSize == codeSize)
            mask = t_cache.programMask;
        else
        {
            mask = knownPrograms(code, codeSize);
            if (generation != 0u)
                t_cache = {code, generation, codeSize, mask};
        }
        if (!mask)
            return false;
        // MSCAL leaves pc = start pc; MSCNT resumes at the pc after the last E-bit. Both arrive here with empty
        // pipelines (FastVu checks that).
        for (size_t i = 0; i < std::size(kPrograms); ++i)
        {
            if (!(mask & (1 << i)))
                continue;
            const Program &p = kPrograms[i];
            bool entryOk = false;
            for (uint32_t e : p.entries)
                entryOk |= e == state.pc;
            if (!entryOk)
                continue;

            thread_local KickBuffer kicks;
            thread_local DataUndo undo;
            kicks.begin();
            const VU1State saved = state;
            undo.begin();
            // PS2X_VU1_HLE_UNDO_CHECK=1: compare with a whole copy that no write got past the undo blocks.
            static const bool check = []() { const char *v = std::getenv("PS2X_VU1_HLE_UNDO_CHECK"); return v && v[0] == '1'; }();
            thread_local std::vector<uint8_t> before;
            if (check)
                before.assign(data, data + dataSize);
            static const bool bulk = kHostVuMode && []() { const char *v = std::getenv("PS2X_VU1_HLE_BULK"); return !(v && v[0] == '0'); }();
            Ctx ctx{state, data, dataSize, kicks, undo};
            Result r;
            {
                const RunMode mode;
                ctx.bulk = bulk;
                r = p.run(ctx, state.pc, false);
                if (ctx.bulkFailed)
                {
                    g_retried.fetch_add(1u, std::memory_order_relaxed);
                    state = saved;
                    undo.restore(data);
                    kicks.clear();
                    ctx.bulk = ctx.bulkFailed = false;
                    ctx.cycles = 0;
                    ctx.stickyOr = 0;
                    r = p.run(ctx, state.pc, false);
                }
            }
            if (check && !undo.complete(data, before.data()))
            {
                static std::atomic<uint32_t> reports{0u};
                if (reports.fetch_add(1u) < 20u)
                    std::fprintf(stderr, "[vu1 hle] %s: a write to data memory was not announced (pc %#x)\n", p.name, saved.pc);
            }
            if ((r == Result::Done || r == Result::Continue) && ctx.cycles <= maxCycles)
            {
                size_t o = 0;
                while (o + KickBuffer::kHead <= kicks.size())
                {
                    uint32_t size;
                    std::memcpy(&size, kicks.data() + o, 4);
                    submitPath1Packet(gs, memory, kicks.data() + o + KickBuffer::kHead, size);
                    o += KickBuffer::kHead + size;
                }
                kicks.submitted();
                cyclesOut = ctx.cycles;
                programEnded = r == Result::Done;
                (programEnded ? g_runs : g_partial).fetch_add(1u, std::memory_order_relaxed);
                return true;
            }
            state = saved;
            undo.restore(data);
            (r == Result::Decline ? g_declined : g_rolledBack).fetch_add(1u, std::memory_order_relaxed);
            return false;
        }
        return false;
    }

    // ---- liveness -------------------------------------------------------------------------------------

    namespace
    {
        // vf lanes as 128 bits (reg * 4 + component), then vi (16), acc (4), q p i r mac status clip.
        struct LiveSet
        {
            uint64_t vf[2]{};
            uint32_t misc = 0; // bits 0-15 vi, 16-19 acc, 20 q, 21 p, 22 i, 23 r, 24 mac, 25 status, 26 clip
            bool operator==(const LiveSet &o) const { return vf[0] == o.vf[0] && vf[1] == o.vf[1] && misc == o.misc; }
            void orWith(const LiveSet &o)
            {
                vf[0] |= o.vf[0];
                vf[1] |= o.vf[1];
                misc |= o.misc;
            }
            void setVf(uint32_t reg, uint32_t laneBits) // laneBits: x=8..w=1
            {
                for (uint32_t c = 0; c < 4u; ++c)
                    if (laneBits & laneBit(c))
                    {
                        const uint32_t b = reg * 4u + c;
                        vf[b >> 6] |= 1ull << (b & 63u);
                    }
            }
            void clrVf(uint32_t reg, uint32_t laneBits)
            {
                for (uint32_t c = 0; c < 4u; ++c)
                    if (laneBits & laneBit(c))
                    {
                        const uint32_t b = reg * 4u + c;
                        vf[b >> 6] &= ~(1ull << (b & 63u));
                    }
            }
        };
        enum : uint32_t
        {
            kQ = 1u << 20,
            kP = 1u << 21,
            kI = 1u << 22,
            kR = 1u << 23,
            kMac = 1u << 24,
            kStatus = 1u << 25,
            kClip = 1u << 26,
        };

        bool isBranch(uint8_t k)
        {
            return k == LK_B || k == LK_BAL || k == LK_JR || k == LK_JALR || (k >= LK_IBEQ && k <= LK_IBGEZ);
        }
    }

    enum class LiveMode
    {
        AnyExit, // after a run, whichever E-bit it ended at: live-in of pc 0 and of every resume pc
        At,      // live-in at pc
        Exit,    // after a run that ended with the engine at pc (the resume pc): live-in of pc 0 and of pc
    };

    static Liveness computeLiveness(const uint8_t *code, uint32_t codeSize, uint32_t atPc, LiveMode mode)
    {
        const uint32_t n = codeSize / 8u;
        std::vector<DPair> pairs(n);
        for (uint32_t i = 0; i < n; ++i)
        {
            uint64_t raw;
            std::memcpy(&raw, code + i * 8u, 8);
            decodePair(pairs[i], raw, true);
        }
        // Use/def per pair. Writes whose effect is timing dependent (flags, Q, P) never kill: a later read may
        // still see the old value. VI writes kill (a branch right after one reads the old value: still a use
        // of the old register, so the old value is live too - handled by also keeping the reg in `use`).
        std::vector<LiveSet> use(n), def(n);
        // JR/JALR targets per register: constants loaded into it (IADDIU vi, vi00, imm: RW jump tables, also via
        // ISW/ILW of the same register) and BAL/JALR return addresses written to it.
        std::vector<uint32_t> jumpTargets[16];
        std::vector<uint32_t> entries{0u};
        for (uint32_t i = 0; i < n; ++i)
        {
            const DPair &d = pairs[i];
            LiveSet &u = use[i], &df = def[i];
            for (uint32_t k = 0; k < d.nReads; ++k)
                u.setVf(d.readReg[k], d.readLanes[k]);
            u.misc |= d.viRead & 0xFFFEu;
            u.misc |= static_cast<uint32_t>(kRev4[d.accRead & 0xFu]) << 16;
            if (d.uKind == UK_FMAC || d.uKind == UK_MAXMIN)
            {
                if (d.uOp2 == OP2_Q)
                    u.misc |= kQ;
                if (d.uOp2 == OP2_I)
                    u.misc |= kI;
            }
            if (d.iBit)
                df.misc |= kI;
            switch (d.lKind)
            {
            case LK_FMAND: case LK_FMEQ: case LK_FMOR: u.misc |= kMac; break;
            case LK_FSAND: case LK_FSEQ: case LK_FSOR: u.misc |= kStatus; break;
            case LK_FCAND: case LK_FCEQ: case LK_FCOR: case LK_FCGET: u.misc |= kClip; break;
            case LK_MFP: u.misc |= kP; break;
            case LK_RNEXT: case LK_RGET: case LK_RXOR: u.misc |= kR; break;
            case LK_RINIT: df.misc |= kR; break;
            default: break;
            }
            if (d.uKind == UK_CLIP)
                u.misc |= kClip; // shifts the history: older results stay visible
            if (d.upWReg)
                df.setVf(d.upWReg, d.upWLanes);
            if (d.loWReg)
                df.setVf(d.loWReg, d.loWLanes);
            if (d.viWReg)
                df.misc |= 1u << d.viWReg;
            df.misc |= static_cast<uint32_t>(kRev4[d.accWLanes & 0xFu]) << 16;
            if (d.lKind == LK_IADDIU && d.lIs == 0u && static_cast<uint32_t>(d.lImm) * 8u < codeSize)
                jumpTargets[d.lIt].push_back(static_cast<uint32_t>(d.lImm) * 8u);
            if (d.lKind == LK_BAL || d.lKind == LK_JALR)
                jumpTargets[d.lIt].push_back((i + 2u) * 8u % codeSize);
            // A branch reads the VI value from before a write in the pair right before it (viBackup).
            if (isBranch(d.lKind) && !d.iBit && i > 0u && pairs[i - 1u].delaysBranch && pairs[i - 1u].viWReg &&
                (d.viRead & (1u << pairs[i - 1u].viWReg)))
                use[i - 1u].misc |= 1u << pairs[i - 1u].viWReg;
            if (d.eBit)
                entries.push_back((i + 2u) * 8u % codeSize);
        }
        // Pairs some branch jumps to (a jump right after a constant load can also be reached without it).
        std::vector<bool> isTarget(n, false);
        for (uint32_t i = 0; i < n; ++i)
        {
            const DPair &b = pairs[i];
            if (isBranch(b.lKind) && b.lKind != LK_JR && b.lKind != LK_JALR && !b.iBit)
                isTarget[((static_cast<uint32_t>(static_cast<int32_t>(i * 8u) + 8 + b.lImm * 8) & 0x3FFFu) % codeSize) / 8u] = true;
        }
        // Successors.
        std::vector<std::vector<uint32_t>> succ(n);
        constexpr uint32_t kEnd = ~0u;
        for (uint32_t i = 0; i < n; ++i)
        {
            const DPair &d = pairs[i];
            const uint32_t next = (i + 1u) % n;
            // E-bit: the pair after it (delay slot) ends the run.
            if (i > 0u && pairs[i - 1u].eBit)
            {
                succ[i].push_back(kEnd);
                continue;
            }
            if (i > 0u && isBranch(pairs[i - 1u].lKind) && !pairs[i - 1u].iBit)
            {
                const DPair &b = pairs[i - 1u];
                const uint32_t bpc = (i - 1u) * 8u;
                if (b.lKind == LK_JR || b.lKind == LK_JALR)
                {
                    // A constant loaded into the register just before (IADDIU vi, vi00, imm within the 3 pairs before
                    // the jump, not overwritten in between) is the only target: RW's "iaddiu vi15, 0x28 (E-bit) ...
                    // jr vi15" at an MSCNT entry, where the register still holds what the E-bit pair set.
                    std::vector<uint32_t> local;
                    for (uint32_t back = 1; back <= 3u && back <= i - 1u; ++back)
                    {
                        const DPair &w = pairs[i - 1u - back];
                        if (w.iBit || w.viWReg != b.lIs)
                            continue;
                        if (w.lKind == LK_IADDIU && w.lIs == 0u && static_cast<uint32_t>(w.lImm) * 8u < codeSize)
                        {
                            local.push_back(static_cast<uint32_t>(w.lImm) * 8u);
                            // A branch into the pairs after the load reaches the jump with another value.
                            for (uint32_t k = i - back; k <= i - 1u; ++k)
                                if (isTarget[k])
                                {
                                    local.insert(local.end(), jumpTargets[b.lIs].begin(), jumpTargets[b.lIs].end());
                                    if (jumpTargets[b.lIs].empty())
                                        for (uint32_t t = 0; t < n; ++t)
                                            local.push_back(t * 8u);
                                    break;
                                }
                        }
                        break;
                    }
                    const auto &targets = local.empty() ? jumpTargets[b.lIs] : local;
                    if (targets.empty())
                        for (uint32_t t = 0; t < n; ++t)
                            succ[i].push_back(t);
                    for (uint32_t t : targets)
                        succ[i].push_back(t / 8u);
                }
                else
                {
                    const uint32_t target = static_cast<uint32_t>(static_cast<int32_t>(bpc) + 8 + b.lImm * 8) & 0x3FFFu;
                    succ[i].push_back((target % codeSize) / 8u);
                    if (b.lKind != LK_B && b.lKind != LK_BAL)
                        succ[i].push_back(next);
                }
                continue;
            }
            (void)d;
            succ[i].push_back(next);
        }
        // Delayed kills: a MAC write (FMAC with dest), FCSET or DIV/SQRT/RSQRT is committed after its latency, so
        // it hides the old value from reads at least that many pairs later (each pair takes >= 1 cycle, and a run
        // ends with all pipelines flushed). It kills when no pair closer than that reads the old value.
        auto readsWithin = [&](uint32_t from, uint32_t depth, uint32_t bit, auto &&self) -> bool
        {
            if (depth == 0u)
                return false;
            for (uint32_t s : succ[from])
            {
                if (s == kEnd)
                    continue; // flushed at the end of the run
                if ((use[s].misc & bit) || self(s, depth - 1u, bit, self))
                    return true;
            }
            return false;
        };
        for (uint32_t i = 0; i < n; ++i)
        {
            const DPair &d = pairs[i];
            if (d.uKind == UK_FMAC && d.uDest != 0u && !readsWithin(i, 3u, kMac, readsWithin))
                def[i].misc |= kMac;
            if (d.lKind == LK_FCSET && !readsWithin(i, 3u, kClip, readsWithin))
                def[i].misc |= kClip;
            const uint32_t qLat = d.lKind == LK_RSQRT ? 12u : (d.lKind == LK_DIV || d.lKind == LK_SQRT) ? 6u : 0u;
            if (qLat && !readsWithin(i, qLat, kQ, readsWithin))
                def[i].misc |= kQ;
        }
        // Backward fixpoint. The end of a run (the delay slot of an E-bit pair) is followed by the next run: an MSCAL
        // at pc 0 or an MSCNT at the pc after that delay slot, so END -> live-in of pc 0 and of that resume pc.
        std::vector<LiveSet> in(n);
        for (bool changed = true; changed;)
        {
            changed = false;
            for (uint32_t k = n; k-- > 0u;)
            {
                LiveSet out;
                for (uint32_t s : succ[k])
                {
                    if (s == kEnd)
                    {
                        out.orWith(in[0]);
                        out.orWith(in[(k + 1u) % n]);
                    }
                    else
                        out.orWith(in[s]);
                }
                LiveSet li = out;
                li.vf[0] &= ~def[k].vf[0];
                li.vf[1] &= ~def[k].vf[1];
                li.misc &= ~(def[k].misc & 0x000FFFFFu); // vi, acc kill; flags/q/p never
                li.misc &= ~(def[k].misc & (kI | kR | kMac | kClip | kQ));
                li.orWith(use[k]);
                if (!(li == in[k]))
                {
                    in[k] = li;
                    changed = true;
                }
            }
        }
        LiveSet endLive;
        if (mode == LiveMode::AnyExit)
            for (uint32_t pc : entries)
                endLive.orWith(in[(pc % codeSize) / 8u]);
        else
        {
            endLive = in[(atPc % codeSize) / 8u];
            if (mode == LiveMode::Exit)
                endLive.orWith(in[0]);
        }
        Liveness l;
        for (uint32_t reg = 0; reg < 32u; ++reg)
            for (uint32_t c = 0; c < 4u; ++c)
            {
                const uint32_t b = reg * 4u + c;
                if (endLive.vf[b >> 6] & (1ull << (b & 63u)))
                    l.vf[reg] = static_cast<uint8_t>(l.vf[reg] | (1u << c));
            }
        l.vi = static_cast<uint16_t>(endLive.misc & 0xFFFEu);
        l.acc = static_cast<uint8_t>((endLive.misc >> 16) & 0xFu); // component bits (x = 1)
        l.q = endLive.misc & kQ;
        l.p = endLive.misc & kP;
        l.i = endLive.misc & kI;
        l.r = endLive.misc & kR;
        l.mac = endLive.misc & kMac;
        l.status = endLive.misc & kStatus;
        l.clip = endLive.misc & kClip;
        return l;
    }

    Liveness exitLiveness(const uint8_t *code, uint32_t codeSize) { return computeLiveness(code, codeSize, 0u, LiveMode::AnyExit); }
    Liveness exitLivenessAt(const uint8_t *code, uint32_t codeSize, uint32_t endPc)
    {
        return computeLiveness(code, codeSize, endPc, LiveMode::Exit);
    }
    Liveness livenessAt(const uint8_t *code, uint32_t codeSize, uint32_t pc) { return computeLiveness(code, codeSize, pc, LiveMode::At); }

    std::string compareLive(const VU1State &a, const VU1State &b, const Liveness &live)
    {
        char buf[160];
        if (a.pc != b.pc)
        {
            std::snprintf(buf, sizeof(buf), "pc %04x/%04x", a.pc, b.pc);
            return buf;
        }
        for (uint32_t reg = 1; reg < 32u; ++reg)
            for (uint32_t c = 0; c < 4u; ++c)
                if ((live.vf[reg] & (1u << c)) && std::memcmp(&a.vf[reg][c], &b.vf[reg][c], 4) != 0)
                {
                    uint32_t x, y;
                    std::memcpy(&x, &a.vf[reg][c], 4);
                    std::memcpy(&y, &b.vf[reg][c], 4);
                    std::snprintf(buf, sizeof(buf), "vf%02u.%c %08x/%08x", reg, "xyzw"[c], x, y);
                    return buf;
                }
        for (uint32_t reg = 1; reg < 16u; ++reg)
            if ((live.vi & (1u << reg)) && a.vi[reg] != b.vi[reg])
            {
                std::snprintf(buf, sizeof(buf), "vi%02u %d/%d", reg, a.vi[reg], b.vi[reg]);
                return buf;
            }
        for (uint32_t c = 0; c < 4u; ++c)
            if ((live.acc & (1u << c)) && std::memcmp(&a.acc[c], &b.acc[c], 4) != 0)
                return std::string("acc.") + "xyzw"[c];
        auto f32 = [](float f)
        {
            uint32_t u;
            std::memcpy(&u, &f, 4);
            return u;
        };
        if (live.q && f32(a.q) != f32(b.q))
            return "q";
        if (live.p && f32(a.p) != f32(b.p))
            return "p";
        if (live.i && f32(a.i) != f32(b.i))
            return "i";
        if (live.r && a.r != b.r)
            return "r";
        if (live.mac && a.mac != b.mac)
        {
            std::snprintf(buf, sizeof(buf), "mac %04x/%04x", a.mac, b.mac);
            return buf;
        }
        if (live.status && a.status != b.status)
        {
            std::snprintf(buf, sizeof(buf), "status %03x/%03x", a.status, b.status);
            return buf;
        }
        if (live.clip && a.clip != b.clip)
        {
            std::snprintf(buf, sizeof(buf), "clip %06x/%06x", a.clip, b.clip);
            return buf;
        }
        return {};
    }
}
}
