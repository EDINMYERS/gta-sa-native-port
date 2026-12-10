// VU1 AOT: generated-code lookup, statistics and the source emitter (see ps2_vu1_aot.h).

#include "ps2_vu1_aot.h"
#include "ps2_vu1_fast_impl.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

#if defined(PS2X_VU1_AOT_LINKED)
namespace ps2vu
{
    // Defined by the generated vu1aot_table.cpp (sorted by fingerprint).
    extern const AotEntry g_vu1AotTable[];
    extern const uint32_t g_vu1AotCount;
}
#endif

namespace ps2vu
{
    namespace
    {
        std::atomic<uint64_t> s_pairs{0}, s_aotPairs{0}, s_tracePairs{0}, s_bound{0}, s_missed{0}, s_runs{0};
        std::mutex s_engineMutex;
        std::vector<FastVu::Impl *> s_engines;

        bool envAotStats()
        {
            static const bool on = []()
            {
                const char *v = std::getenv("PS2X_VU1_AOT_STATS");
                return v && *v && v[0] != '0';
            }();
            return on;
        }
    }

    AotFn aotLookup(uint64_t fingerprint)
    {
#if defined(PS2X_VU1_AOT_LINKED)
        const AotEntry *b = g_vu1AotTable, *e = g_vu1AotTable + g_vu1AotCount;
        const AotEntry *it = std::lower_bound(b, e, fingerprint, [](const AotEntry &a, uint64_t f) { return a.fingerprint < f; });
        if (it != e && it->fingerprint == fingerprint)
            return it->fn;
#endif
        (void)fingerprint;
        return nullptr;
    }

    size_t aotTableSize()
    {
#if defined(PS2X_VU1_AOT_LINKED)
        return g_vu1AotCount;
#else
        return 0u;
#endif
    }

    void aotAddStats(uint64_t pairs, uint64_t aotPairs, uint64_t tracePairs, uint32_t bound, uint32_t missed)
    {
        s_pairs.fetch_add(pairs, std::memory_order_relaxed);
        if (aotPairs)
            s_aotPairs.fetch_add(aotPairs, std::memory_order_relaxed);
        if (tracePairs)
            s_tracePairs.fetch_add(tracePairs, std::memory_order_relaxed);
        if (bound)
            s_bound.fetch_add(bound, std::memory_order_relaxed);
        if (missed)
            s_missed.fetch_add(missed, std::memory_order_relaxed);
        const uint64_t runs = s_runs.fetch_add(1u, std::memory_order_relaxed) + 1u;
        if (envAotStats() && runs % 30000u == 0u)
        {
            const AotStats s = aotStats();
            std::fprintf(stderr, "[vu1aot] runs=%" PRIu64 " pairs: aot %.1f%% trace %.1f%% interp %.1f%%; variants bound %" PRIu64
                                 " missed %" PRIu64 " (table %zu)\n",
                         runs, 100.0 * s.aotPairs / std::max<uint64_t>(1u, s.pairs), 100.0 * s.tracePairs / std::max<uint64_t>(1u, s.pairs),
                         100.0 * (s.pairs - std::min(s.pairs, s.aotPairs + s.tracePairs)) / std::max<uint64_t>(1u, s.pairs), s.bound,
                         s.missed, aotTableSize());
        }
    }

    AotStats aotStats()
    {
        AotStats s;
        s.pairs = s_pairs.load(std::memory_order_relaxed);
        s.aotPairs = s_aotPairs.load(std::memory_order_relaxed);
        s.tracePairs = s_tracePairs.load(std::memory_order_relaxed);
        s.bound = s_bound.load(std::memory_order_relaxed);
        s.missed = s_missed.load(std::memory_order_relaxed);
        return s;
    }

    void aotResetStats()
    {
        s_pairs = s_aotPairs = s_tracePairs = s_bound = s_missed = 0u;
    }

    void aotTrackEngine(FastVu::Impl *impl, bool alive)
    {
        std::lock_guard<std::mutex> lock(s_engineMutex);
        if (alive)
            s_engines.push_back(impl);
        else
            s_engines.erase(std::remove(s_engines.begin(), s_engines.end(), impl), s_engines.end());
    }
}

// ---- emitter ---------------------------------------------------------------------------------------

namespace
{
    using namespace ps2vu;
    using namespace ps2vu::fastimpl;
    using Impl = FastVu::Impl;

    std::string fmt(const char *f, ...)
    {
        char buf[512];
        va_list ap;
        va_start(ap, f);
        std::vsnprintf(buf, sizeof(buf), f, ap);
        va_end(ap);
        return buf;
    }

    struct Item
    {
        const Impl *im;
        const Impl::TBlock *b;
        const Impl::TVariant *v;
        uint64_t fp;
        uint64_t pairsRun;
    };

    // The same specialisation choice as upperFnFor / lowerFnFor (any choice is the same code; this one
    // keeps the generated code identical to what the trace engine runs).
    int op2Arg(uint8_t op2) { return op2 == OP2_BC ? OP2_BC : op2 == OP2_Q ? OP2_Q : op2 == OP2_I ? OP2_I : OP2_VEC; }

    std::string upperCall(const DPair &d, const std::string &dn)
    {
        int uk = -1, ar = -1, o2 = -1;
        switch (d.uKind)
        {
        case UK_FMAC:
            if (d.uArith <= AR_OPMULA)
            {
                uk = UK_FMAC;
                ar = d.uArith;
                o2 = op2Arg(d.uOp2);
            }
            break;
        case UK_MAXMIN:
            uk = UK_MAXMIN;
            ar = d.uArith == AR_MAX ? AR_MAX : AR_MIN;
            o2 = op2Arg(d.uOp2);
            break;
        case UK_ITOF:
        case UK_FTOI:
        case UK_ABS:
        case UK_CLIP:
            uk = d.uKind;
            break;
        default:
            break;
        }
        if (uk == UK_FMAC) // execUpper's FMAC case, with the inline part forced inline
            return fmt("im.execFmacBody<%d, %d>(%s);", ar, o2, dn.c_str());
        return fmt("im.execUpper<%d, %d, %d>(%s);", uk, ar, o2, dn.c_str());
    }

    void emitGroup(std::string &o, const Impl::TVariant &v, const Impl::TGroup &g, const char *ind)
    {
        for (uint32_t i = 0; i < g.fN; ++i)
            o += fmt("%sim.applyFlag(im.tf[%u]);\n", ind, g.fBegin + i);
        if (g.qSlot != Impl::kNoSlot)
            o += fmt("%scommitQ(im, %u);\n", ind, g.qSlot);
        const Impl::TCommit *c = v.commits.data() + g.cBegin;
        for (uint32_t i = 0; i < g.pN; ++i, ++c)
            o += fmt("%sim.p = im.ts[%u].value;\n", ind, c->slot);
        for (uint32_t i = 0; i < g.stN; ++i, ++c)
            o += fmt("%scommitStore(im, %u, base + %uu - 1u);\n", ind, c->slot, c->aux);
        for (uint32_t i = 0; i < g.vfN; ++i, ++c)
            o += c->mask == 0xFu ? fmt("%scopyV(im.vf[%u], im.tv[%u]);\n", ind, c->reg, c->slot)
                                 : fmt("%sblendC(im.vf[%u], im.tv[%u], %uu);\n", ind, c->reg, c->slot, c->mask);
        for (uint32_t i = 0; i < g.viN; ++i, ++c)
            o += fmt("%sim.vi[%u] = static_cast<int16_t>(im.ti[%u]);\n", ind, c->reg, c->slot);
        for (uint32_t i = 0; i < g.accN; ++i, ++c)
            o += fmt("%sblendC(im.acc, im.tv[%u], %uu);\n", ind, c->slot, c->mask);
    }

    void emitDPair(std::string &o, const DPair &d, const std::string &name)
    {
        std::vector<uint64_t> defaults;
        const DPair def{};
        visitDPair(def, [&defaults](const char *, auto x) { defaults.push_back(static_cast<uint64_t>(x)); });
        o += "static constexpr DPair " + name + " = [] {\n    DPair d{};\n";
        size_t i = 0;
        visitDPair(d, [&](const char *field, auto x)
        {
            const uint64_t u = static_cast<uint64_t>(x);
            if (u != defaults[i++])
            {
                if constexpr (std::is_same_v<decltype(x), int32_t>)
                    o += fmt("    d.%s = %d;\n", field, static_cast<int>(x));
                else if constexpr (std::is_same_v<decltype(x), bool>)
                    o += fmt("    d.%s = true;\n", field);
                else
                    o += fmt("    d.%s = 0x%" PRIx64 "u;\n", field, u);
            }
        });
        o += "    return d;\n}();\n";
    }

    // One generated function: runVariant's op loop for this variant, unrolled.
    std::string emitFunction(const Item &it, const std::string &fn)
    {
        const Impl::TBlock &b = *it.b;
        const Impl::TVariant &v = *it.v;
        std::string o;
        o += fmt("// pc=0x%x pairs=%zu ops=%zu pairsRun=%" PRIu64 "\n", b.pc, v.pairs.size(), v.ops.size(), it.pairsRun);
        for (size_t k = 0; k < v.pairs.size(); ++k)
            emitDPair(o, *v.pairs[k].d, fmt("%s_d%zu", fn.c_str(), k));
        o += "uint32_t " + fn + "(Impl &im, const void *variant, VU1State &state, uint64_t base)\n{\n";
        o += "    const TVariant &v = *static_cast<const TVariant *>(variant);\n    (void)v; (void)state; (void)base;\n";
        for (const Impl::TOp &op : v.ops)
        {
            switch (op.kind)
            {
            case Impl::TO_FLAG: o += fmt("    im.applyFlag(im.tf[%u]);\n", op.slot); break;
            case Impl::TO_Q: o += fmt("    commitQ(im, %u);\n", op.slot); break;
            case Impl::TO_P: o += fmt("    im.p = im.ts[%u].value;\n", op.slot); break;
            case Impl::TO_STORE: o += fmt("    commitStore(im, %u, base + %uu - 1u);\n", op.slot, op.aux); break;
            case Impl::TO_VF: o += fmt("    blendC(im.vf[%u], im.tv[%u], %uu);\n", op.reg, op.slot, op.mask); break;
            case Impl::TO_VF_ALL: o += fmt("    copyV(im.vf[%u], im.tv[%u]);\n", op.reg, op.slot); break;
            case Impl::TO_VI: o += fmt("    im.vi[%u] = static_cast<int16_t>(im.ti[%u]);\n", op.reg, op.slot); break;
            case Impl::TO_ACC: o += fmt("    blendC(im.acc, im.tv[%u], %uu);\n", op.slot, op.mask); break;
            case Impl::TO_KICKCHECK:
                o += fmt("    im.catchUpKick(base + %uu);\n    if (im.kickActive)\n        return %uu;\n", v.exits[op.aux].cycle, op.aux);
                break;
            case Impl::TO_KICKFAIL: o += fmt("    if (im.kickFailAt != kNever)\n        return %uu;\n", op.aux); break;
            case Impl::TO_PAIR:
            {
                const uint32_t k = op.slot;
                const Impl::TPair &tp = v.pairs[k];
                const DPair &d = *tp.d;
                const std::string dn = fmt("%s_d%u", fn.c_str(), k);
                const std::string up = tp.upSlot != Impl::kNoSlot ? fmt("im.tv[%u]", tp.upSlot) : std::string("im.upRes");
                const std::string lo = tp.loSlot != Impl::kNoSlot ? fmt("im.tv[%u]", tp.loSlot) : std::string("im.loRes");
                o += fmt("    // pair %u pc=0x%x t=%u %08x %08x\n", k, tp.pc, tp.t, d.upper, d.lower);
                if (tp.fl & Impl::TF_PRE)
                    emitGroup(o, v, tp.pre, "    ");
                o += "    {\n";
                o += fmt("        im.cp = &v.pairs[%u];\n", k);
                if (tp.fl & Impl::TF_CYC)
                    o += fmt("        im.cyc = base + %uu;\n", tp.t);
                if (tp.fl & Impl::TF_PC)
                    o += fmt("        state.pc = 0x%xu;\n", tp.pc);
                if (d.viWReg)
                    o += fmt("        const int32_t oldVi = im.vi[%u];\n        im.viNew = oldVi;\n", d.viWReg);
                else
                    o += "        im.viNew = 0;\n";
                o += "        im.upOut = " + up + ";\n        im.loOut = " + lo + ";\n";
                if (d.loWReg)
                    o += fmt("        std::memcpy(im.loOut, im.vf[%u], 16);\n", d.loWReg);
                if (tp.stSlot != Impl::kNoSlot)
                    o += fmt("        im.tst[%u].ready = 0u;\n", tp.stSlot);
                if (tp.up)
                    o += "        " + upperCall(d, dn) + "\n";
                if (tp.lo)
                {
                    if (d.iBit)
                        o += "        Impl::loImm(im, " + dn + ");\n";
                    else
                        o += fmt("        im.execLower<%d>(%s);\n", d.lKind <= LK_EEXP ? static_cast<int>(d.lKind) : -1, dn.c_str());
                }
                if (tp.fl & Impl::TF_UPF_NOW)
                    o += fmt("        im.applyFlag(im.tf[%u]);\n", tp.upFlag);
                if (tp.fl & Impl::TF_LOF_NOW)
                    o += fmt("        im.applyFlag(im.tf[%u]);\n", tp.loFlag);
                if (tp.fl & Impl::TF_UPV_NOW)
                    o += fmt("        blendC(im.vf[%u], %s, %uu);\n", d.upWReg, up.c_str(), kRev4[d.upWLanes]);
                if (tp.fl & Impl::TF_LOV_NOW)
                    o += fmt("        blendC(im.vf[%u], %s, %uu);\n", d.loWReg, lo.c_str(), kRev4[d.loWLanes]);
                if (tp.fl & Impl::TF_ACC_NOW)
                    o += fmt("        blendC(im.acc, im.upOut, %uu);\n", kRev4[d.accWLanes]);
                o += "        im.viBackupValid = false;\n";
                if (d.viWReg)
                {
                    if (tp.fl & Impl::TF_VI_NOW)
                        o += fmt("        im.vi[%u] = static_cast<int16_t>(im.viNew);\n", d.viWReg);
                    else
                        o += fmt("        im.ti[%u] = im.viNew;\n", tp.viSlot);
                    if (d.delaysBranch)
                        o += fmt("        im.viBackupValue = oldVi;\n        im.viBackupReg = %u;\n        im.viBackupValid = true;\n", d.viWReg);
                }
                o += "        resetZero(im);\n";
                if (tp.fl & Impl::TF_EBIT)
                    o += "        state.ebit = true;\n";
                o += "    }\n";
                break;
            }
            default: // TO_END
                emitGroup(o, v, v.endPre, "    ");
                o += fmt("    return %uu | Impl::kAotEnd;\n", op.aux);
                break;
            }
        }
        o += "}\n\n";
        return o;
    }

    bool writeIfChanged(const std::filesystem::path &p, const std::string &text)
    {
        {
            std::ifstream in(p, std::ios::binary);
            if (in)
            {
                const std::string old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (old == text)
                    return true;
            }
        }
        std::ofstream out(p, std::ios::binary);
        out << text;
        return static_cast<bool>(out);
    }

    std::string crlf(const std::string &s)
    {
        std::string o;
        o.reserve(s.size() + s.size() / 32u);
        for (char ch : s)
        {
            if (ch == '\n')
                o += '\r';
            o += ch;
        }
        return o;
    }
}

bool ps2vu::aotEmit(const std::string &dirName, const AotEmitOptions &options, std::string &summary)
{
    std::vector<Item> items;
    uint64_t totalRun = 0;
    {
        std::lock_guard<std::mutex> lock(s_engineMutex);
        std::set<uint64_t> seen;
        for (const Impl *im : s_engines)
        {
            for (const Impl::TPcSlot &slot : im->tcache)
            {
                for (const auto &b : slot.all)
                {
                    for (const auto &v : b->variants)
                    {
                        totalRun += v->pairsRun;
                        if (v->ops.empty() || v->pairsRun < options.minPairs || v->pairs.size() > options.maxBlockPairs)
                            continue;
                        const uint64_t fp = im->aotFingerprint(*b, *v);
                        if (!seen.insert(fp).second)
                            continue;
                        items.push_back({im, b.get(), v.get(), fp, v->pairsRun});
                    }
                }
            }
        }
    }
    std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.pairsRun > b.pairsRun; });
    uint64_t covered = 0;
    size_t keep = 0;
    while (keep < items.size() && static_cast<double>(covered) < options.coverage * static_cast<double>(totalRun))
        covered += items[keep++].pairsRun;
    items.resize(keep);

    const std::filesystem::path dir(dirName);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const uint32_t nFiles = std::max<uint32_t>(1u, std::min<uint32_t>(options.files, static_cast<uint32_t>(std::max<size_t>(1u, items.size()))));

    // Balance files by pair count (largest first into the lightest file).
    std::vector<std::vector<size_t>> files(nFiles);
    std::vector<size_t> load(nFiles, 0u);
    std::vector<size_t> order(items.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return items[a].v->pairs.size() > items[b].v->pairs.size(); });
    size_t totalPairs = 0;
    for (size_t i : order)
    {
        const size_t f = static_cast<size_t>(std::min_element(load.begin(), load.end()) - load.begin());
        files[f].push_back(i);
        load[f] += items[i].v->pairs.size() + 1u;
        totalPairs += items[i].v->pairs.size();
    }

    const char *header =
        "// Generated by ps2x_vu1_aot from VU1 captures (game-derived: do not commit to public repositories).\n"
        "// Each function is one trace-engine variant (block + entry timing state), see ps2_vu1_aot.h.\n"
        "#include \"ps2_vu1_aot_gen.h\"\n\n";
    auto fnName = [](uint64_t fp) { return fmt("vu1aot_%016" PRIx64, fp); };
    bool ok = true;
    for (uint32_t f = 0; f < nFiles; ++f)
    {
        std::string o = header;
        o += "namespace ps2vu\n{\nnamespace aotgen\n{\n";
        std::sort(files[f].begin(), files[f].end(), [&](size_t a, size_t b) { return items[a].fp < items[b].fp; });
        for (size_t i : files[f])
            o += emitFunction(items[i], fnName(items[i].fp));
        o += "}\n}\n";
        ok &= writeIfChanged(dir / fmt("vu1aot_%02u.cpp", f), crlf(o));
    }
    // Stale files from an earlier run with more files.
    for (uint32_t f = nFiles; f < 1000u; ++f)
    {
        const std::filesystem::path p = dir / fmt("vu1aot_%02u.cpp", f);
        if (!std::filesystem::exists(p))
            break;
        std::filesystem::remove(p, ec);
    }

    std::vector<size_t> byFp(items.size());
    for (size_t i = 0; i < byFp.size(); ++i)
        byFp[i] = i;
    std::sort(byFp.begin(), byFp.end(), [&](size_t a, size_t b) { return items[a].fp < items[b].fp; });
    std::string t = header;
    t += "namespace ps2vu\n{\nnamespace aotgen\n{\n";
    for (size_t i : byFp)
        t += "    uint32_t " + fnName(items[i].fp) + "(Impl &, const void *, VU1State &, uint64_t);\n";
    t += "}\n\n    extern const AotEntry g_vu1AotTable[];\n    extern const uint32_t g_vu1AotCount;\n";
    t += fmt("    static_assert(kAotAbi == %" PRIu64 "u, \"generated for another AOT ABI: rerun ps2x_vu1_aot\");\n", kAotAbi);
    t += "    const AotEntry g_vu1AotTable[] = {\n";
    for (size_t i : byFp)
        t += fmt("        {0x%016" PRIx64 "ull, &aotgen::%s},\n", items[i].fp, fnName(items[i].fp).c_str());
    if (items.empty())
        t += "        {0ull, nullptr},\n";
    t += fmt("    };\n    const uint32_t g_vu1AotCount = %zuu;\n}\n", items.size());
    ok &= writeIfChanged(dir / "vu1aot_table.cpp", crlf(t));

    std::string m = fmt("# fingerprint pc pairs pairsRun (coverage %.4f of %" PRIu64 " traced pairs)\n",
                        totalRun ? static_cast<double>(covered) / static_cast<double>(totalRun) : 0.0, totalRun);
    for (const Item &it : items)
        m += fmt("%016" PRIx64 " %04x %zu %" PRIu64 "\n", it.fp, it.b->pc, it.v->pairs.size(), it.pairsRun);
    ok &= writeIfChanged(dir / "vu1aot_manifest.txt", crlf(m));

    summary = fmt("%zu variants, %zu pairs in %u files; they ran %.2f%% of the %" PRIu64 " traced pairs", items.size(),
                  totalPairs, nFiles, totalRun ? 100.0 * static_cast<double>(covered) / static_cast<double>(totalRun) : 0.0,
                  totalRun);
    return ok;
}
