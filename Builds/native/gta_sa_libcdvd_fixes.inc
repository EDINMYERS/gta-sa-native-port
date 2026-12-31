// Hand-written (not generated): GTA San Andreas (SLUS-20946 v3.00) libcdvd EE-side fixes.
// Included by generated/gta_sa_override.cpp.
//
// The PS2Recomp runtime replaces EE libcdvd entry points with host handlers because a
// BIOS-free IOP never registers CDVDFSV (see ps2xRuntime/src/lib/Kernel/Stubs/CD.cpp:670).
// These libcdvd functions have no runtime handler, so their guest code would reach
// _sceCd_scmd_prechk / _sceCd_ncmd_prechk, which loop forever on
// sceSifBindRpc(SID 0x80000593 / 0x80000592) waiting for client.server != 0.
// Addresses were identified by ps2_analyzer (Analysis\PS2Recomp\analyzer\analyzer_config.toml).
#include <cstring>
#include <iostream>
#include <vector>
#include <map>
#include <cstdlib>
#include <array>
#include <chrono>
#include <sstream>
#include <utility>
#include <algorithm>

namespace ps2vif1async { void setVBlankLagOverride(int value); } // runtime: 1 lag, 0 drain, -1 PS2X_VU1_ASYNC_VBLANK
#include <cctype>
#include <cstdio>
#include <filesystem>
#include "runtime/ee_checkpoint_hold.h"
#include "runtime/ee_scheduler.h"
#if __has_include("runtime/ee_catchup_gate.h") // the runtime can hold back the VSync catch-up (gta_sa_movies)
#include "runtime/ee_catchup_gate.h"
#define GTA_SA_CATCHUP_GATE 1
#endif
#include "gta_sa_txdguard.inc" // texture dictionaries: user count of the parents (turned on in apply() below)

// Same convention as setReturnU32 in ps2_runtime.h: 32-bit values are sign-extended into the GPR.
inline void gtaSetReg32(R5900Context *ctx, int reg, uint32_t value)
{
    if (reg > 0 && reg < 32)
        ctx->r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(value)));
}

extern const PS2Runtime::OverlayFunctionEntry g_ovl_CLOTHES[];
extern const std::size_t g_ovl_CLOTHES_count;

// Diagnostic for the CLOTHES overlay crash (run 22-27-07): the palette octree lives in scratchpad
// (pool of 384 x 40-byte nodes at 0x70000400, set up by OVL FUN_00895000) and a virtual call through a
// child node's vtable (expected 0x663780) jumped to heap garbage. Wraps the octree insert method
// 0x88E9B0 (reached by jalr through the overlay table) and logs the first nodes whose vtable is wrong.
namespace gta_sa_clothes_diag
{
    static PS2Runtime::RecompiledFunction s_orig = nullptr;
    static std::vector<PS2Runtime::OverlayFunctionEntry> s_table;
    constexpr uint32_t kVtbl = 0x00663780u, kPool = 0x00895300u;
    void poolCheck(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, const char *tag);
    void trap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt);

    // Saved-$ra watch: FUN_0088e9b0 / FUN_0088f520 save ra as 64-bit at (entry sp - frame + 0x90/0x10).
    struct Frame { uint32_t slot; uint32_t ra; uint32_t fn; };
    static std::vector<Frame> s_frames;
    inline void raCheck(uint8_t *rdram, R5900Context *ctx, const char *tag)
    {
        static int logged = 0;
        if (logged >= 3) return;
        for (size_t i = 0; i < s_frames.size(); ++i)
        {
            uint32_t v; std::memcpy(&v, rdram + (s_frames[i].slot & 0x01FFFFFFu), 4);
            if (v != s_frames[i].ra)
            {
                ++logged;
                std::cerr << std::hex << "[gta_sa:clothes] saved ra clobbered at " << tag << ": frame " << std::dec << i << "/" << s_frames.size()
                          << std::hex << " fn=0x" << s_frames[i].fn << " slot=0x" << s_frames[i].slot << " expected=0x" << s_frames[i].ra
                          << " now=0x" << v << " cur sp=0x" << getRegU32(ctx, 29) << " pc=0x" << ctx->pc << " stack:";
                for (uint32_t a = (s_frames[i].slot & ~0xFu) - 0x40u; a < (s_frames[i].slot & ~0xFu) + 0x40u; a += 4)
                {
                    uint32_t w; std::memcpy(&w, rdram + (a & 0x01FFFFFFu), 4); std::cerr << " " << w;
                }
                std::cerr << std::dec << std::endl;
                return;
            }
        }
    }

    inline uint32_t rd32(PS2Runtime *rt, uint8_t *rdram, uint32_t a)
    {
        uint32_t v = 0;
        if (a >= 0x70000000u && a + 4u <= 0x70004000u)
            std::memcpy(&v, rt->memory().getScratchpad() + (a - 0x70000000u), 4);
        else
            std::memcpy(&v, rdram + (a & 0x01FFFFFCu), 4);
        return v;
    }

    void wrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        static int logged = 0;
        static uint64_t calls = 0;
        ++calls;
        const uint32_t node = getRegU32(ctx, 4);
        if (logged < 6)
        {
            const uint32_t base = rd32(rt, rdram, kPool), flags = rd32(rt, rdram, kPool + 4u);
            const uint32_t vt = rd32(rt, rdram, node);
            std::string why;
            if (vt != kVtbl && vt != 0x00663770u)
                why = "self";
            for (int i = 0; i < 8 && why.empty(); ++i)
            {
                const uint32_t pair = rd32(rt, rdram, (node + 10u + 2u * i) & ~3u);
                const int16_t child = static_cast<int16_t>(((node + 10u + 2u * i) & 2u) ? (pair >> 16) : (pair & 0xFFFFu));
                if (child >= 0 && rd32(rt, rdram, base + 40u * static_cast<uint32_t>(child)) != kVtbl)
                    why = "child" + std::to_string(i) + "=" + std::to_string(child);
            }
            if (!why.empty())
            {
                ++logged;
                uint32_t used = 0, usedBad = 0;
                for (uint32_t i = 0; i < 374u; ++i)
                {
                    const uint8_t f = static_cast<uint8_t>(rd32(rt, rdram, (flags + i) & ~3u) >> (8u * ((flags + i) & 3u)));
                    if ((f & 0x80u) == 0u)
                    {
                        ++used;
                        if (rd32(rt, rdram, base + 40u * i) != kVtbl)
                            ++usedBad;
                    }
                }
                std::cerr << std::hex << "[gta_sa:clothes] bad octree node (" << why << ") call#" << std::dec << calls << std::hex
                          << " node=0x" << node << " vt=0x" << vt << " poolBase=0x" << base << " flags=0x" << flags
                          << " ra=0x" << getRegU32(ctx, 31) << std::dec << " used=" << used << " usedBadVtbl=" << usedBad << " node words:";
                for (uint32_t w = 0; w < 10u; ++w)
                    std::cerr << " " << std::hex << rd32(rt, rdram, node + 4u * w);
                std::cerr << std::dec << std::endl;
            }
        }
        {
            static bool shown = false;
            if (!shown)
            {
                shown = true;
                auto &s = rt->eeScheduler();
                std::cerr << std::hex << "[gta_sa:clothes] octree runs on thread " << std::dec << s.currentThreadId() << std::hex
                          << " sp=0x" << getRegU32(ctx, 29) << " invocation=" << (s.currentThread() && !s.currentThread()->invocations.empty()) << std::endl;
                for (int id = -8; id < 32; ++id)
                    if (const GuestThread *t = s.thread(id))
                        std::cerr << "  thread " << std::dec << id << std::hex << " entry=0x" << t->entry << " stack=0x" << t->stack
                                  << " size=0x" << t->stackSize << " sp=0x" << getRegU32(&t->context, 29) << " pc=0x" << t->context.pc
                                  << " status=" << std::dec << static_cast<int>(t->status) << " prio=" << t->currentPriority
                                  << " invocations=" << t->invocations.size() << std::endl;
                std::cerr << std::dec;
            }
        }
        poolCheck(rdram, ctx, rt, "insert-entry");
        raCheck(rdram, ctx, "insert-entry");
        s_frames.push_back({getRegU32(ctx, 29) - 176u + 144u, getRegU32(ctx, 31), 0x88E9B0u});
        s_orig(rdram, ctx, rt);
        if (ctx->pc == 0x0101F5F4u) { std::cerr << "[gta_sa:clothes] bad pc seen after insert (frame top fn 0x88E9B0 entry sp=0x" << std::hex << (s_frames.empty() ? 0u : s_frames.back().slot + 32u) << std::dec << ")" << std::endl; trap(rdram, ctx, rt); }
        if (!s_frames.empty()) s_frames.pop_back();
        raCheck(rdram, ctx, "insert-exit");
        poolCheck(rdram, ctx, rt, "insert-exit");
    }

    // Root insert (0x88F520, reached through the root vtable): before each call, verify every allocated
    // pool node; keep a copy of the scratchpad while all are good, and on the first bad node print which
    // scratchpad bytes changed since the last good copy (identifies the clobbering writer by its data).
    static PS2Runtime::RecompiledFunction s_rootOrig = nullptr;
    void poolCheck(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, const char *tag)
    {
        {
            static int mlog = 0;
            static uint64_t vchecks = 0;
            ++vchecks;
            const uint32_t addrs[3] = {0x70000400u, 0x70000428u, 0x70000450u};
            for (uint32_t a : addrs)
            {
                const uint32_t viaRuntime = rt->Load32(rdram, ctx, a);
                const uint32_t direct = rd32(rt, rdram, a);
                if (mlog < 4 && (viaRuntime != direct || vchecks == 1))
                {
                    ++mlog;
                    uint32_t low; std::memcpy(&low, rdram + (a & 0xFFFFu), 4);
                    std::cerr << std::hex << "[gta_sa:clothes] SPR read check#" << std::dec << vchecks << std::hex << " at " << tag << ": Load32(0x" << a << ")=0x" << viaRuntime
                              << " scratchpad=0x" << direct << " rdram[0x" << (a & 0xFFFFu) << "]=0x" << low
                              << " isSpecial=" << PS2Runtime::isSpecialAddress(a) << std::dec << std::endl;
                }
            }
            uint32_t e2; std::memcpy(&e2, rdram + 0x663788u, 4);
            if (mlog < 6 && e2 != 0x0088E9B0u)
            {
                mlog = 6;
                std::cerr << std::hex << "[gta_sa:clothes] vtable entry 0x663788 changed to 0x" << e2 << " at " << tag << std::dec << std::endl;
            }
        }
        static std::vector<uint8_t> good(0x4000u);
        static bool haveGood = false, reported = false;
        static uint64_t calls = 0, goodAt = 0;
        ++calls;
        const uint32_t base = rd32(rt, rdram, kPool), flags = rd32(rt, rdram, kPool + 4u);
        if (!reported && base == 0x70000400u)
        {
            const uint8_t *spr = rt->memory().getScratchpad();
            int bad = -1;
            for (uint32_t i = 0; i < 374u && bad < 0; ++i)
                if ((spr[flags - 0x70000000u + i] & 0x80u) == 0u && rd32(rt, rdram, base + 40u * i) != kVtbl)
                    bad = static_cast<int>(i);
            if (bad < 0)
            {
                std::memcpy(good.data(), spr, 0x4000u);
                haveGood = true;
                goodAt = calls;
            }
            else
            {
                reported = true;
                std::cerr << "[gta_sa:clothes] node " << bad << " bad at " << tag << " a0=0x" << std::hex << getRegU32(ctx, 4) << " ra=0x" << getRegU32(ctx, 31) << std::dec << " check#" << calls << " (last good call#" << goodAt
                          << ") vt=0x" << std::hex << rd32(rt, rdram, base + 40u * bad) << std::dec << "; scratchpad changes since:" << std::endl;
                if (haveGood)
                {
                    int ranges = 0;
                    for (uint32_t o = 0; o < 0x4000u && ranges < 48;)
                    {
                        if (spr[o] == good[o]) { ++o; continue; }
                        uint32_t e = o;
                        while (e < 0x4000u && (spr[e] != good[e] || (e + 1 < 0x4000u && spr[e + 1] != good[e + 1]))) ++e;
                        std::cerr << std::hex << "  0x" << (0x70000000u + o) << "-0x" << (0x70000000u + e) << " now:";
                        for (uint32_t k = o & ~3u; k < e && k < (o & ~3u) + 32u; k += 4)
                        {
                            uint32_t v; std::memcpy(&v, spr + k, 4); std::cerr << " " << v;
                        }
                        std::cerr << " was:";
                        for (uint32_t k = o & ~3u; k < e && k < (o & ~3u) + 32u; k += 4)
                        {
                            uint32_t v; std::memcpy(&v, good.data() + k, 4); std::cerr << " " << v;
                        }
                        std::cerr << std::dec << std::endl;
                        ++ranges;
                        o = e;
                    }
                }
            }
        }
    }
    void rootWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        poolCheck(rdram, ctx, rt, "root-entry");
        raCheck(rdram, ctx, "root-entry");
        s_frames.push_back({getRegU32(ctx, 29) - 32u + 16u, getRegU32(ctx, 31), 0x88F520u});
        s_rootOrig(rdram, ctx, rt);
        if (ctx->pc == 0x0101F5F4u) { std::cerr << "[gta_sa:clothes] bad pc seen after root" << std::endl; trap(rdram, ctx, rt); }
        if (!s_frames.empty()) s_frames.pop_back();
        raCheck(rdram, ctx, "root-exit");
        poolCheck(rdram, ctx, rt, "root-exit");
    }

    // Trap at the bad return target seen in every run: dump the state that led here.
    void trap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t sp = getRegU32(ctx, 29);
        std::cerr << std::hex << "[gta_sa:clothes] TRAP at 0x" << ctx->pc << " sp=0x" << sp << " ra=0x" << getRegU32(ctx, 31)
                  << " a0=0x" << getRegU32(ctx, 4) << " s0..s7:";
        for (int r = 16; r <= 23; ++r) std::cerr << " " << getRegU32(ctx, r);
        std::cerr << " fp=0x" << getRegU32(ctx, 30) << " thread=" << std::dec << rt->eeScheduler().currentThreadId() << " frames=" << s_frames.size() << std::hex;
        for (auto &f : s_frames) std::cerr << " [fn " << f.fn << " slot " << f.slot << " ra " << f.ra << "]";
        std::cerr << "\n  stack sp-0x40..sp+0x200:";
        for (uint32_t a = sp - 0x40u; a < sp + 0x200u; a += 4)
        {
            uint32_t w; std::memcpy(&w, rdram + (a & 0x01FFFFFFu), 4);
            std::cerr << ((a & 0x1Fu) == 0 ? "\n  " : " ") << w;
        }
        std::cerr << std::dec << std::endl;
        std::cerr.flush();
    }

    void apply(PS2Runtime &runtime)
    {
        s_table.assign(g_ovl_CLOTHES, g_ovl_CLOTHES + g_ovl_CLOTHES_count);
        for (auto &e : s_table)
            if (e.pc == 0x0088E9B0u)
            {
                s_orig = e.fn;
                e.fn = &wrap;
            }
            else if (e.pc == 0x0088F520u)
            {
                s_rootOrig = e.fn;
                e.fn = &rootWrap;
            }
        if (s_orig != nullptr || s_rootOrig != nullptr)
            runtime.registerOverlayTable(4u, s_table.data(), s_table.size());
        std::cerr << "[gta_sa:clothes] octree diag insert=" << (s_orig ? "yes" : "no") << " root=" << (s_rootOrig ? "yes" : "no") << std::endl;
    }
}

namespace gta_sa_libcdvd
{
    // Only RDRAM and its kseg0/kseg1/uncached mirrors (0x0/0x2/0x3/0x8/0xA segments) are written;
    // scratchpad (0x70000000) or other regions are refused (QA finding B1), never masked into RDRAM.
    inline void writeGuest32(uint8_t *rdram, uint32_t address, uint32_t value)
    {
        if (address == 0u || (address & 3u) != 0u)
            return;
        const uint32_t segment = address >> 28;
        const uint32_t physical = address & 0x0FFFFFFFu;
        const bool rdramSegment = segment == 0x0u || segment == 0x2u || segment == 0x3u || segment == 0x8u || segment == 0xAu;
        if (!rdramSegment || physical >= 0x02000000u)
        {
            std::cerr << "[gta_sa] refused guest write to non-RDRAM address 0x" << std::hex << address << std::dec << std::endl;
            return;
        }
        std::memcpy(rdram + physical, &value, sizeof(value));
    }

    // sceCdReadDvdDualInfo(int *on_dual, u32 *layer1_start): host image is one continuous layer.
    void readDvdDualInfo(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        writeGuest32(rdram, getRegU32(ctx, 4), 0u);
        writeGuest32(rdram, getRegU32(ctx, 5), 0u);
        setReturnS32(ctx, 1);
    }

    // sceCdDiskReady_old(mode): same answer as the runtime's sceCdDiskReady (2 = ready).
    void diskReadyOld(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        setReturnS32(ctx, 2);
    }

    // sceCdPowerOff(int *result) / _sceCdSetTimeout(...): report success.
    void powerOff(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
    {
        writeGuest32(rdram, getRegU32(ctx, 4), 0u);
        setReturnS32(ctx, 1);
    }
    void setTimeout(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        setReturnS32(ctx, 1);
    }

    // Safety net: any other S/N-command function reaching the pre-checks gets "busy"
    // (0) instead of an endless bind loop, and is logged so it can be handled properly.
    void scmdPrecheck(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        static int logged = 0;
        if (logged < 32)
        {
            ++logged;
            std::cerr << "[gta_sa:libcdvd] _sceCd_scmd_prechk reached, ra=0x" << std::hex << getRegU32(ctx, 31)
                      << std::dec << " -> returning 0" << std::endl;
        }
        setReturnS32(ctx, 0);
    }
    void ncmdPrecheck(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        static int logged = 0;
        if (logged < 32)
        {
            ++logged;
            std::cerr << "[gta_sa:libcdvd] _sceCd_ncmd_prechk reached, ra=0x" << std::hex << getRegU32(ctx, 31)
                      << std::dec << " -> returning 0" << std::endl;
        }
        setReturnS32(ctx, 0);
    }

    // --- libdma: runtime stubs sceDmaPause/Watch/Recv/RecvI are TODO_NAMED (they throw);
    //     see ps2xRuntime/src/lib/Kernel/Stubs/DMA.cpp:75,158,163,232.
    void dmaLogOnce(const char *name, R5900Context *ctx, int &count)
    {
        if (count < 16)
        {
            ++count;
            std::cerr << "[gta_sa:libdma] " << name << " a0=0x" << std::hex << getRegU32(ctx, 4) << " a1=0x"
                      << getRegU32(ctx, 5) << " a2=0x" << getRegU32(ctx, 6) << " ra=0x" << getRegU32(ctx, 31)
                      << std::dec << std::endl;
        }
    }
    void dmaPause(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        static int n = 0;
        dmaLogOnce("sceDmaPause (no-op, returns 0)", ctx, n);
        setReturnS32(ctx, 0);
    }
    void dmaWatch(uint8_t *, R5900Context *ctx, PS2Runtime *)
    {
        static int n = 0;
        dmaLogOnce("sceDmaWatch (no-op, returns 0)", ctx, n);
        setReturnS32(ctx, 0);
    }
}

// --- Jump-only thunks ("j target; nop") that Ghidra treated as padding, e.g. 0x3D7A80: j sceMcInit.
//     They are reached from overlay code but have no recompiled function. One generic handler
//     forwards to the thunk's target exactly like the original jump (no ra change).
#include <unordered_map>
namespace gta_sa_thunks
{
    std::unordered_map<uint32_t, uint32_t> &targets()
    {
        static std::unordered_map<uint32_t, uint32_t> map;
        return map;
    }

    // Diagnostic: the CPad::Update switch table at 0x64D5F0 (12 words, all 0x00247Axx-0x00247Dxx in
    // the ELF) was read back as 0 in the 19-45-30 run. Dump it at load and on each thunk call.
    void dumpPadSwitchTable(const uint8_t *rdram, const char *when)
    {
        static int dumps = 0;
        if (dumps >= 12)
            return;
        ++dumps;
        std::cerr << "[gta_sa:diag] 0x64D5F0 table (" << when << "):" << std::hex;
        for (uint32_t i = 0; i < 12u; ++i)
        {
            uint32_t v = 0u;
            std::memcpy(&v, rdram + 0x0064D5F0u + 4u * i, sizeof(v));
            std::cerr << " " << v;
        }
        std::cerr << std::dec << std::endl;
    }

    void forward(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const auto it = targets().find(ctx->pc);
        if (it == targets().end())
        {
            std::cerr << "[gta_sa:thunk] no target for pc=0x" << std::hex << ctx->pc << std::dec << std::endl;
            return;
        }
        ctx->pc = it->second;
        PS2Runtime::RecompiledFunction fn = runtime->lookupFunction(it->second);
        fn(rdram, ctx, runtime);
    }

    inline uint32_t read32(const uint8_t *rdram, uint32_t address)
    {
        uint32_t v = 0u;
        std::memcpy(&v, rdram + (address & 0x01FFFFFFu), sizeof(v));
        return v;
    }

    // Scans the loaded main ELF code range for unregistered "j target; nop" pairs that start a
    // routine (8-byte aligned, preceded by a function end "jr ra; <delay>" or zero padding).
    void apply(uint8_t *rdram, PS2Runtime &runtime, uint32_t begin, uint32_t end)
    {
        dumpPadSwitchTable(rdram, "after ELF load");
        int found = 0;
        for (uint32_t pc = (begin + 7u) & ~7u; pc + 8u <= end; pc += 8u)
        {
            const uint32_t insn = read32(rdram, pc);
            if ((insn >> 26) != 0x02u || read32(rdram, pc + 4u) != 0u)
                continue;                                   // not "j target; nop"
            const bool afterReturn = pc >= begin + 8u && read32(rdram, pc - 8u) == 0x03E00008u;
            const bool afterPadding = pc >= begin + 4u && read32(rdram, pc - 4u) == 0u;
            if (!afterReturn && !afterPadding)
                continue;
            if (runtime.hasFunction(pc))
                continue;                                   // already a recompiled function
            const uint32_t target = ((pc + 4u) & 0xF0000000u) | ((insn & 0x03FFFFFFu) << 2);
            if (!runtime.hasFunction(target))
                continue;                                   // only forward to known code
            targets()[pc] = target;
            if (runtime.replaceFunction(pc, &forward))
                ++found;
        }
        std::cout << "[gta_sa:thunk] registered " << found << " jump thunks in 0x" << std::hex << begin
                  << "-0x" << end << std::dec << std::endl;
    }
}

// Boot movie playback support (see the comment at its install site in gta_sa_libcdvd::apply).
extern const PS2Runtime::OverlayFunctionEntry g_ovl_MPEG[]; // generated/overlay_tables.cpp
extern const std::size_t g_ovl_MPEG_count;

namespace gta_sa_movies
{
    constexpr uint32_t kPlayBootMovies = 0x00245900u; // FUN_00245900: load mpeg.nm, play, unload
    constexpr uint32_t kAfterMovies = 0x003C6CD0u;    // called by it right after the last movie
    constexpr uint32_t kUpdatePads = 0x002479A0u;     // CPad::UpdatePads, called once per player loop
    constexpr uint32_t kPad0 = 0x007016C0u;           // CPad::Pads[0] (GetPad 0x248ED0)
    constexpr uint32_t kNewStart = 0x18u, kNewCross = 0x20u, kOldStart = 0x40u, kOldCross = 0x48u;

    PS2Runtime::RecompiledFunction s_play = nullptr, s_after = nullptr, s_updatePads = nullptr;
    bool s_playing = false, s_early = false; // s_early: skip pressed before the clip's first picture

    // Runtime branch gta-sa-movies (cheap yields + EeScheduler::setVsyncCatchup) present?
    template <typename S>
    constexpr bool runtimeHasMovieFix() { return requires(S &s) { s.setVsyncCatchup(true); }; }

    // Present only on a runtime with gta-sa-movies; a no-op otherwise.
    template <typename S>
    void setCatchup(S &scheduler, bool on)
    {
        if constexpr (requires { scheduler.setVsyncCatchup(on); })
            scheduler.setVsyncCatchup(on);
    }

    inline int16_t rd16(const uint8_t *m, uint32_t a) { int16_t v; std::memcpy(&v, m + (a & 0x01FFFFFEu), 2); return v; }
    inline void wr16(uint8_t *m, uint32_t a, int16_t v) { std::memcpy(m + (a & 0x01FFFFFEu), &v, 2); }
    inline uint32_t rd32(const uint8_t *m, uint32_t a) { uint32_t v; std::memcpy(&v, m + (a & 0x01FFFFFCu), 4); return v; }

    // PS2X_GTA_MOVIE_DIAG=1: counts calls into the mpeg.nm player (ezmpegstr) and the libs it uses, and once a
    // second (host time) prints the deltas plus player/IPU/DMA state. Diagnostic only; no behaviour change.
    namespace diag
    {
        enum Hook : int
        {
            kVbl,      // 0x89A700 VBlank INTC handler (uploads the decoded picture to the GS)
            kPut,      // 0x89D560 tag queue put: one decoded picture ready
            kGet,      // 0x89D640 tag queue get (VBlank handler takes a picture)
            kNoData,   // 0x895048 libmpeg "no data" callback (IPU waiting for input)
            kRefill,   // 0x89BE00 toIPU ring re-chain
            kRead,     // 0x89B9B0 stream read: CdStreamRead(4) + sync, 1 s delay on failure
            kSync,     // 0x5490B0 sceGsSyncPath (exit: v0 != 0 counted as busy)
            kDmaSend,  // 0x54A650 sceDmaSend
            kCdRead,   // 0x300180 CdStreamRead (exit: v0 == 0 counted as failure)
            kCdSync,   // 0x3002A0 CdStreamSync/GetStatus (exit: v0 != 0 counted as error)
            kDelay,    // 0x53CF18 delay (the read retry path waits 1 s here)
            kDemux,    // 0x898FD0 PSS demux (exit: v0 = bytes consumed)
            kVidCb,    // 0x89B3F0 demux video callback (exit: v0 == 0 = no room)
            kAudCb,    // 0x89B520 demux audio callback (exit: v0 == 0 = no room)
            kPack,     // 0x896B80 pack header parse
            kPes,      // 0x897228 PES header parse
            kTags,     // 0x89A400 builds one field's GIF chain (a0 chain, a1 image, a2 field, a3 width, t0 height)
            kSender,   // 0x89B3D0 main loop audio step (BlockTransStatus query + SIF DMA of PCM to the IOP)
            kSdRemote, // 0x88E8D8 sceSdRemote (SIF RPC to the IOP sound driver)
            kYield,    // 0x89AEE0 RotateThreadReadyQueue(2); main loop and decoder thread hand over here
            kDecPic,   // 0x894EF8 decoder thread: libmpeg picture step
            kRpc,      // 0x53FDE8 sceSifCallRpc (every EE->IOP RPC)
            kSifSend,  // 0x899FF0 audio step: FlushCache + sceSifSetDma + sceSifDmaStat wait for one PCM block
            kSetDma,   // 0x53C260 sceSifSetDma
            kDecGet,   // 0x894DD8 decoder thread: sceMpegGetPicture (one picture)
            kCount
        };
        constexpr uint32_t kAddr[kCount] = {0x89A700u, 0x89D560u, 0x89D640u, 0x895048u, 0x89BE00u, 0x89B9B0u,
                                            0x5490B0u, 0x54A650u, 0x300180u, 0x3002A0u, 0x53CF18u,
                                            0x898FD0u, 0x89B3F0u, 0x89B520u, 0x896B80u, 0x897228u, 0x89A400u,
                                            0x89B3D0u, 0x88E8D8u, 0x89AEE0u, 0x894EF8u, 0x53FDE8u, 0x899FF0u, 0x53C260u, 0x894DD8u};
        constexpr const char *kName[kCount] = {"vbl", "put", "get", "nodata", "refill", "read", "sync", "dmasend",
                                               "cdread", "cdsync", "delay", "demux", "vidcb", "audcb", "pack", "pes", "tags",
                                               "sender", "sdremote", "yield", "decpic", "rpc", "sifsend", "setdma", "decget"};
        bool s_on = false;
        PS2Runtime::RecompiledFunction s_orig[kCount] = {};
        uint64_t s_calls[kCount] = {}, s_bad[kCount] = {}, s_last[kCount] = {}, s_lastBad[kCount] = {};
        // Host wall time inside each hook (inclusive: nested hooks and, for yield, other guest threads count too).
        uint64_t s_us[kCount] = {}, s_lastUs[kCount] = {};
        // Calls that came back with pc != ra: the guest thread blocked or was switched out inside the hook.
        uint64_t s_unw[kCount] = {}, s_lastUnw[kCount] = {};
        uint64_t s_yieldDec = 0, s_lastYieldDec = 0, s_lastYieldAll = 0;
        uint64_t s_readBytes = 0, s_dmaGif = 0, s_dmaOther = 0;
        uint32_t s_lastDmaChan = 0, s_lastDelay = 0, s_lastCdArgs[4] = {}, s_demuxArgs[4] = {};
        uint64_t s_demuxBytes = 0;
        uint32_t s_tagArgs[5] = {};
        int s_chainDumps = 0;

        // Once per field: the A+D register writes of the chain 0x89A400 built (image upload REF payloads skipped).
        void dumpChain(const uint8_t *rdram, uint32_t chain, uint32_t field)
        {
            std::ostringstream o;
            o << std::hex << "[gta_sa:moviediag] chain field=" << field << " @" << chain << ":";
            uint32_t tadr = chain & 0x01FFFFF0u, uploads = 0;
            auto gif = [&](uint32_t a, uint32_t qwc) {
                for (uint32_t q = 0; q < qwc;)
                {
                    uint64_t tag, regs;
                    std::memcpy(&tag, rdram + ((a + q * 16u) & 0x01FFFFF0u), 8);
                    std::memcpy(&regs, rdram + (((a + q * 16u) & 0x01FFFFF0u) + 8u), 8);
                    const uint32_t nloop = static_cast<uint32_t>(tag & 0x7FFFu), flg = static_cast<uint32_t>((tag >> 58) & 3u);
                    uint32_t nreg = static_cast<uint32_t>(tag >> 60);
                    nreg = nreg ? nreg : 16u;
                    ++q;
                    if (flg == 0u && nreg == 1u && (regs & 0xFu) == 0xEu)
                    {
                        for (uint32_t i = 0; i < nloop && q < qwc; ++i, ++q)
                        {
                            uint64_t v; uint8_t r;
                            std::memcpy(&v, rdram + ((a + q * 16u) & 0x01FFFFF0u), 8);
                            r = rdram[(a + q * 16u + 8u) & 0x01FFFFFFu];
                            if (r >= 0x50u && r <= 0x53u) { ++uploads; continue; }
                            o << " r" << static_cast<uint32_t>(r) << '=' << v;
                        }
                    }
                    else
                    {
                        o << " gif(flg=" << flg << " nloop=" << nloop << " nreg=" << nreg << ')';
                        q += flg == 0u ? nloop * nreg : flg == 1u ? (nloop * nreg + 1u) / 2u : nloop;
                    }
                }
            };
            for (int n = 0; n < 4096 && tadr != 0u; ++n)
            {
                uint64_t t;
                std::memcpy(&t, rdram + tadr, 8);
                const uint32_t qwc = static_cast<uint32_t>(t & 0xFFFFu), id = static_cast<uint32_t>((t >> 28) & 7u), addr = static_cast<uint32_t>(t >> 32);
                if (id == 1u || id == 7u) { gif(tadr + 16u, qwc); tadr += 16u + qwc * 16u; }
                else if (id == 2u) { gif(tadr + 16u, qwc); tadr = addr & 0x01FFFFF0u; }
                else if (id == 3u || id == 4u || id == 0u) { if (id == 0u) break; tadr += 16u; }
                else { o << " dmatag id=" << id; break; }
                if (id == 7u) break;
            }
            o << " trx-writes=" << std::dec << uploads;
            std::cerr << o.str() << std::endl;
        }
        uint32_t s_fieldOdd = 0, s_fieldEven = 0;
        std::chrono::steady_clock::time_point s_next{};
        int s_detail = 0;

        void report(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const auto now = std::chrono::steady_clock::now();
            if (now < s_next)
                return;
            s_next = now + std::chrono::seconds(1);
            std::ostringstream o;
            o << "[gta_sa:moviediag]";
            for (int i = 0; i < kCount; ++i)
            {
                o << ' ' << kName[i] << '=' << (s_calls[i] - s_last[i]);
                if (i == kSync || i == kCdRead || i == kCdSync || i >= kDemux)
                    o << '/' << (s_bad[i] - s_lastBad[i]);
                s_last[i] = s_calls[i];
                s_lastBad[i] = s_bad[i];
            }
            o << " readKB=" << (s_readBytes >> 10) << " dmaGif=" << s_dmaGif << " dmaOther=" << s_dmaOther << std::hex
              << " lastChan=0x" << s_lastDmaChan << " lastDelay=0x" << s_lastDelay << " cdArgs=" << s_lastCdArgs[0] << ','
              << s_lastCdArgs[1] << ',' << s_lastCdArgs[2] << ',' << s_lastCdArgs[3] << std::dec << " field odd/even="
              << s_fieldOdd << '/' << s_fieldEven;
            std::cerr << o.str() << std::endl;
            {
                std::ostringstream t;
                t << "[gta_sa:moviediag] host_us/s:";
                for (int i = 0; i < kCount; ++i)
                {
                    if (s_us[i] != s_lastUs[i])
                        t << ' ' << kName[i] << '=' << (s_us[i] - s_lastUs[i]);
                    s_lastUs[i] = s_us[i];
                }
                t << " unwound:";
                for (int i = 0; i < kCount; ++i)
                {
                    if (s_unw[i] != s_lastUnw[i])
                        t << ' ' << kName[i] << '=' << (s_unw[i] - s_lastUnw[i]);
                    s_lastUnw[i] = s_unw[i];
                }
                t << " yield(dec/main)=" << (s_yieldDec - s_lastYieldDec) << '/'
                  << ((s_calls[kYield] - s_lastYieldAll) - (s_yieldDec - s_lastYieldDec));
                s_lastYieldAll = s_calls[kYield];
                s_lastYieldDec = s_yieldDec;
                std::cerr << t.str() << std::endl;
            }

            const uint32_t p = rd32(rdram, 0x0066B870u + 0x1A64u);
            if (p == 0u)
                return;
            auto io = [&](uint32_t a) { return rt->Load32(rdram, ctx, a); };
            std::ostringstream s;
            s << std::hex << "[gta_sa:moviediag] P=0x" << p << " 800..810=" << rd32(rdram, p + 0x800u) << ',' << rd32(rdram, p + 0x804u)
              << ',' << rd32(rdram, p + 0x808u) << ',' << rd32(rdram, p + 0x80Cu) << ',' << rd32(rdram, p + 0x810u)
              << " drops=" << std::dec << rd32(rdram, p + 0x6730A8u) << std::hex << " q=";
            for (uint32_t i = 0; i < 0x20u; i += 4u)
                s << rd32(rdram, p + 0x673094u + i) << (i + 4u < 0x20u ? "," : "");
            s << " ring=";
            for (uint32_t i = 0; i < 0x18u; i += 4u)
                s << rd32(rdram, p + 0x672FC8u + i) << ',';
            s << rd32(rdram, p + 0x672FC8u + 0x44u) << " sector=" << rd32(rdram, 0x0066B870u + 0x1A6Cu)
              << " ipu ctrl=" << io(0x10002010u) << " bp=" << io(0x10002020u) << " cmdhi=" << io(0x10002004u)
              << " d4=" << io(0x1000B400u) << ',' << io(0x1000B410u) << ',' << io(0x1000B420u) << ',' << io(0x1000B430u)
              << " d3=" << io(0x1000B000u) << ',' << io(0x1000B010u) << ',' << io(0x1000B020u)
              << " d2=" << io(0x1000A000u) << ',' << io(0x1000A020u) << " dstat=" << io(0x1000E010u)
              << " denable=" << io(0x1000F520u) << " thr";
            const auto &sch = rt->eeScheduler();
            for (int id = 0; id < 16; ++id)
                if (const GuestThread *t = sch.thread(id))
                    s << ' ' << std::dec << id << ':' << std::hex << t->context.pc << '/' << std::dec << static_cast<int>(t->status);
            std::cerr << s.str() << std::endl;

            // Demux side: read buffer (P+0x58FF00, header at +0x50000: wpos, filled, size), the bytes the last demux
            // call started at, the demux stream table (mp=P+0x672F80, [mp+0x40]+0x60 entries, +0x64 count) and the
            // audio ring (P+0x673038: state, hdr bytes, base, rd, used, size, preload sent).
            std::ostringstream d;
            const uint32_t rb = p + 0x58FF00u, mp = p + 0x672F80u, au = p + 0x673038u;
            auto hex16 = [&](uint32_t a) {
                std::ostringstream h;
                h << std::hex;
                for (uint32_t i = 0; i < 16u; ++i)
                    h << (i ? " " : "") << static_cast<uint32_t>(rdram[(a + i) & 0x01FFFFFFu]);
                return h.str();
            };
            d << std::hex << "[gta_sa:moviediag] demuxKB=" << std::dec << (s_demuxBytes >> 10) << std::hex << " rbuf=" << rd32(rdram, rb + 0x50000u)
              << ',' << rd32(rdram, rb + 0x50004u) << ',' << rd32(rdram, rb + 0x50008u) << " rbuf[0]=" << hex16(rb)
              << " demuxArgs=" << s_demuxArgs[0] << ',' << s_demuxArgs[1] << ',' << s_demuxArgs[2] << ',' << s_demuxArgs[3]
              << " at[a1]=" << hex16(s_demuxArgs[0]);
            const uint32_t st = rd32(rdram, mp + 0x40u);
            if (st != 0u)
            {
                const uint32_t tab = rd32(rdram, st + 0x60u), n = rd32(rdram, st + 0x64u);
                d << " streams=" << n << " @" << tab;
                for (uint32_t i = 0; i < n && i < 4u && tab != 0u; ++i)
                    d << " [" << rd32(rdram, tab + i * 32u + 4u) << ':' << rd32(rdram, tab + i * 32u) << '/' << rd32(rdram, tab + i * 32u + 12u)
                      << ':' << rd32(rdram, tab + i * 32u + 8u) << " cb=" << rd32(rdram, tab + i * 32u + 16u) << ']';
            }
            d << " audio=" << rd32(rdram, au) << ',' << rd32(rdram, au + 0x2Cu) << ',' << rd32(rdram, au + 0x30u) << ','
              << rd32(rdram, au + 0x34u) << ',' << rd32(rdram, au + 0x38u) << ',' << rd32(rdram, au + 0x3Cu) << ',' << rd32(rdram, au + 0x54u)
              << " vring+18/48=" << rd32(rdram, p + 0x672FC8u + 0x18u) << ',' << rd32(rdram, p + 0x672FC8u + 0x48u);
            auto gs64 = [&](uint32_t a) { return (static_cast<uint64_t>(io(a + 4u)) << 32) | io(a); };
            d << " tagArgs=" << s_tagArgs[1] << ',' << s_tagArgs[2] << ',' << std::dec << s_tagArgs[3] << 'x' << s_tagArgs[4] << std::hex
              << " pmode=" << gs64(0x12000000u) << " smode2=" << gs64(0x12000020u) << " dispfb1=" << gs64(0x12000070u)
              << " display1=" << gs64(0x12000080u) << " dispfb2=" << gs64(0x12000090u) << " display2=" << gs64(0x120000A0u);
            std::cerr << d.str() << std::endl;
        }

        void entry(int i, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            ++s_calls[i];
            switch (i)
            {
            case kVbl:
                ((rt->Load32(rdram, ctx, 0x12001000u) >> 13) & 1u) ? ++s_fieldOdd : ++s_fieldEven;
                report(rdram, ctx, rt);
                break;
            case kRead:
                s_readBytes += getRegU32(ctx, 6);
                break;
            case kDmaSend:
                s_lastDmaChan = getRegU32(ctx, 4);
                (s_lastDmaChan == 0x1000A000u) ? ++s_dmaGif : ++s_dmaOther;
                break;
            case kCdRead:
                for (int r = 0; r < 4; ++r)
                    s_lastCdArgs[r] = getRegU32(ctx, 4 + r);
                break;
            case kTags:
                for (int r = 0; r < 4; ++r)
                    s_tagArgs[r] = getRegU32(ctx, 4 + r);
                s_tagArgs[4] = getRegU32(ctx, 8);
                break;
            case kDemux:
                for (int r = 0; r < 4; ++r)
                    s_demuxArgs[r] = getRegU32(ctx, 5 + r);
                break;
            case kDelay:
                s_lastDelay = getRegU32(ctx, 4);
                break;
            default:
                break;
            }
        }

        uint8_t *g_rdram = nullptr;
        void exit(int i, R5900Context *ctx)
        {
            const uint32_t v0 = getRegU32(ctx, 2);
            if (i == kDemux)
                s_demuxBytes += v0;
            if (i == kTags && s_chainDumps < 2)
            {
                ++s_chainDumps;
                dumpChain(g_rdram, s_tagArgs[0], s_tagArgs[2]);
            }
            if ((i == kSync && v0 != 0u) || (i == kCdRead && v0 == 0u) || (i == kCdSync && v0 != 0u) ||
                ((i == kVidCb || i == kAudCb) && v0 == 0u) || (i == kDemux && v0 == 0u))
                ++s_bad[i];
        }

        template <int I>
        void wrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t ra = getRegU32(ctx, 31);
            g_rdram = rdram;
            entry(I, rdram, ctx, rt);
            if (I == kYield && ra == 0x0089CFE0u)
                ++s_yieldDec;
            const auto t0 = std::chrono::steady_clock::now();
            s_orig[I](rdram, ctx, rt);
            s_us[I] += static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
            if (ctx->pc == ra)
                exit(I, ctx);
            else
                ++s_unw[I];
        }

        template <int... I>
        constexpr std::array<PS2Runtime::RecompiledFunction, kCount> wrappers(std::integer_sequence<int, I...>) { return {&wrap<I>...}; }

        // Main-ELF hooks go through replaceFunction; overlay hooks need the MPEG overlay table re-registered with
        // the wrapped entry points (dispatch inside the 0x88E400 window reads the overlay tables, not the main map).
        void install(PS2Runtime &runtime, std::vector<PS2Runtime::OverlayFunctionEntry> &table)
        {
            const auto wraps = wrappers(std::make_integer_sequence<int, kCount>{});
            int ok = 0;
            for (int i = 0; i < kCount; ++i)
            {
                if (kAddr[i] >= 0x0088E400u)
                {
                    for (auto &e : table)
                        if (e.pc == kAddr[i])
                        {
                            s_orig[i] = e.fn;
                            e.fn = wraps[i];
                            ++ok;
                        }
                }
                else if ((s_orig[i] = runtime.lookupFunction(kAddr[i])) != nullptr && runtime.replaceFunction(kAddr[i], wraps[i]))
                    ++ok;
            }
            s_on = true;
            std::cerr << "[gta_sa:moviediag] " << ok << "/" << kCount << " hooks" << std::endl;
        }
    }

    // Movie file reads. The player finds the file with the EE sceCdSearchFile (0x51D070) and streams it with
    // CdStreamRead(4, buf, lsn + cursor, sectors) on the IOP. With an extracted-folder disc the EE HLE search hands
    // out its own pseudo LSNs (0x100000 + ...), which the IOP's virtual ISO maps to other files or gaps, so every
    // read returned zeros and the demuxer never found a pack header (no video, no audio, black frames).
    // open (0x89B900) is wrapped to remember the host file; read (0x89B9B0) then reads it directly. With a CD image
    // (both sides use image LSNs) or if the file is not found on the host, the original code runs unchanged.
    namespace stream
    {
        constexpr uint32_t kOpen = 0x89B900u, kRead = 0x89B9B0u, kCursor = 0x0066B870u + 0x1A6Cu;
        PS2Runtime::RecompiledFunction s_open = nullptr, s_read = nullptr;
        std::FILE *s_file = nullptr;
        uint64_t s_size = 0;
        uint32_t s_reader = 0;

        std::filesystem::path hostPathFor(const std::string &guest)
        {
            const PS2Runtime::IoPaths &io = PS2Runtime::getIoPaths();
            std::filesystem::path dir = !io.cdRoot.empty() ? io.cdRoot : io.elfDirectory;
            if (dir.empty())
                return {};
            std::string rel = guest.substr(guest.find(':') == std::string::npos ? 0u : guest.find(':') + 1u);
            if (const size_t semi = rel.find(';'); semi != std::string::npos)
                rel.resize(semi);
            std::replace(rel.begin(), rel.end(), '\\', '/');
            std::error_code ec;
            for (size_t pos = 0; pos <= rel.size();)
            {
                const size_t next = std::min(rel.find('/', pos), rel.size());
                const std::string part = rel.substr(pos, next - pos);
                pos = next + 1u;
                if (part.empty())
                    continue;
                bool found = false;
                for (const auto &e : std::filesystem::directory_iterator(dir, ec))
                {
                    const std::string name = e.path().filename().string();
                    if (name.size() == part.size() && std::equal(name.begin(), name.end(), part.begin(), [](char a, char b) {
                            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }))
                    {
                        dir = e.path();
                        found = true;
                        break;
                    }
                }
                if (!found)
                    return {};
            }
            return std::filesystem::is_regular_file(dir, ec) ? dir : std::filesystem::path{};
        }

        void open(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t reader = getRegU32(ctx, 4);
            std::string name;
            for (uint32_t a = getRegU32(ctx, 5); name.size() < 256u; ++a)
            {
                const char c = static_cast<char>(rdram[a & 0x01FFFFFFu]);
                if (c == 0)
                    break;
                name.push_back(c);
            }
            // All of it before the original: that one can wait for the disc or leave at a checkpoint, and is then finished
            // without this wrapper. The last movie's file, still open, would be read again.
            if (s_file != nullptr)
            {
                std::fclose(s_file);
                s_file = nullptr;
            }
            const std::filesystem::path host = hostPathFor(name);
            if (!host.empty())
                s_file = _wfopen(host.wstring().c_str(), L"rb");
            std::error_code ec;
            s_size = s_file != nullptr ? std::filesystem::file_size(host, ec) : 0u;
            s_reader = reader;
            std::cout << "[gta_sa] movie stream " << name << " -> " << (s_file != nullptr ? host.string() : std::string("(CdStream, not on host)"))
                      << " size=" << s_size << std::endl;
            s_open(rdram, ctx, rt);
        }

        // read(reader a0, buffer a1, bytes a2): reads whole sectors at the cursor, advances it, returns bytes.
        void read(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (s_file == nullptr || getRegU32(ctx, 4) != s_reader)
            {
                s_read(rdram, ctx, rt);
                return;
            }
            const uint32_t buffer = getRegU32(ctx, 5) & 0x01FFFFFFu;
            const int32_t bytes = static_cast<int32_t>(getRegU32(ctx, 6));
            const uint32_t sectors = bytes > 0 ? (static_cast<uint32_t>(bytes) + 0x7FFu) >> 11 : 0u;
            const uint32_t cursor = rd32(rdram, kCursor);
            const uint64_t offset = static_cast<uint64_t>(cursor) * 2048u;
            const size_t length = static_cast<size_t>(sectors) * 2048u;
            if (buffer + length > 0x02000000u)
            {
                s_read(rdram, ctx, rt);
                return;
            }
            size_t got = 0;
            if (offset < s_size && _fseeki64(s_file, static_cast<long long>(offset), SEEK_SET) == 0)
                got = std::fread(rdram + buffer, 1, length, s_file);
            std::memset(rdram + buffer + got, 0, length - got);
            const uint32_t next = cursor + sectors;
            std::memcpy(rdram + kCursor, &next, 4);
            setReturnS32(ctx, static_cast<int32_t>(length));
            ctx->pc = getRegU32(ctx, 31);
        }

        // Replaces the two entry points in the MPEG overlay table copy.
        int install(PS2Runtime &runtime, std::vector<PS2Runtime::OverlayFunctionEntry> &table)
        {
            int ok = 0;
            for (auto &e : table)
            {
                if (e.pc == kOpen)
                {
                    s_open = e.fn;
                    e.fn = &open;
                    ++ok;
                }
                else if (e.pc == kRead)
                {
                    s_read = e.fn;
                    e.fn = &read;
                    ++ok;
                }
            }
            (void)runtime;
            return ok;
        }
    }

#ifdef GTA_SA_CATCHUP_GATE
    // Catch-up gate while the movies play: may the clock jump to an overdue VBlank? Not while the decoder is late.
    // The movie's sound plays from a looping ring of 128 ms on the IOP (0x6000 bytes, 0x89AFF0) that only the player's main
    // loop refills (0x899C20). When the clock ran on while a picture was being decoded, the ring ran out: the old 128 ms
    // were heard again and the sound stayed 128 ms late, as the player never lines it up with the picture. Held back, a PC
    // that is too slow plays picture and sound slower together, and the time-stretch of the sound output fills the gap.
    // Offsets from the player's state P: decoder object 0x672F80, its input ring 0x672FC8, picture queue 0x673094.
    bool pictureWaits(const uint8_t *rdram) noexcept
    {
        const uint32_t p = rd32(rdram, 0x0066D2D4u); // gp + 0x1A64
        if (p == 0u || rd32(rdram, p + 0x800u) == 0u)
            return true; // nothing on show: before the first picture (0x89A970) and after the last (0x89A9D0)
        const uint32_t state = rd32(rdram, p + 0x673028u);
        if (state == 1u || state == 3u)
            return true; // skipped (0x89ACD4) or all decoded (0x89CF58): no more pictures to wait for
        if (rd32(rdram, p + 0x672FD8u) == 0u && rd32(rdram, p + 0x672FDCu) < 0x800u)
            return true; // no 2 KB block left for the decoder: only sound is left in the file, or the file is late
        const uint32_t leaving = rd32(rdram, p + 0x808u) != 0u ? 1u : 0u; // shown; 0x89A920 frees it at the VBlank's end
        return rd32(rdram, p + 0x6730A0u) > leaving;
    }
#endif

    void play(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)    {
        // Entry only: a resumed (checkpointed) call re-enters the original by pc, not through here.
        if (!s_playing)
        {
            s_playing = true;
            s_early = false;
            const char *catchup = std::getenv("PS2X_GTA_MOVIE_CATCHUP"); // 0: a PC that is too slow plays the movie slower instead
            setCatchup(rt->eeScheduler(), !(catchup != nullptr && catchup[0] == '0'));
#ifdef GTA_SA_CATCHUP_GATE
            const char *gate = std::getenv("PS2X_GTA_MOVIE_GATE"); // 0: catch up although the decoder is late, as before
            if (!(gate != nullptr && gate[0] == '0'))
                ps2x_catchup::setGate(&pictureWaits);
#endif
            ps2vif1async::setVBlankLagOverride(0); // VU1 lag (PS2X_VU1_ASYNC_VBLANK=lag) shows movies pink: drain while they play
            static bool s_tableDone = false;
            if (!s_tableDone)
            {
                // One patched copy of the MPEG overlay table: stream fix always, diagnostics on request.
                s_tableDone = true;
                std::vector<PS2Runtime::OverlayFunctionEntry> table(g_ovl_MPEG, g_ovl_MPEG + g_ovl_MPEG_count);
                const int streamHooks = stream::install(*rt, table);
                if (const char *d = std::getenv("PS2X_GTA_MOVIE_DIAG"); d != nullptr && d[0] == '1')
                    diag::install(*rt, table);
                rt->registerOverlayTable(1u, table.data(), table.size());
                std::cout << "[gta_sa] movie stream hooks: " << streamHooks << "/2" << std::endl;
            }
            std::cout << "[gta_sa] boot movies: playing (Cross/Start/Enter/Esc skip; PS2X_GTA_PLAY_MOVIES=0 skips them)" << std::endl;
        }
        s_play(rdram, ctx, rt);
    }

    void after(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (s_playing)
        {
            s_playing = false;
            ps2vif1async::setVBlankLagOverride(-1); // back to the launcher's PS2X_VU1_ASYNC_VBLANK
#ifdef GTA_SA_CATCHUP_GATE
            ps2x_catchup::setGate(nullptr);
#endif
            setCatchup(rt->eeScheduler(), std::getenv("PS2X_VSYNC_CATCHUP") != nullptr && std::getenv("PS2X_VSYNC_CATCHUP")[0] == '1');
            std::cout << "[gta_sa] boot movies: done" << std::endl;
        }
        s_after(rdram, ctx, rt);
    }

    void updatePads(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        {
            const ps2x_checkpoint::Hold hold; // or Start could be missed below
            s_updatePads(rdram, ctx, rt);
        }
        if (!s_playing)
            return;
        if (diag::s_on)
            diag::report(rdram, ctx, rt);
        // Start just pressed -> Cross just pressed, which is what the player's skip test reads.
        if (rd16(rdram, kPad0 + kNewStart) != 0 && rd16(rdram, kPad0 + kOldStart) == 0)
        {
            wr16(rdram, kPad0 + kNewCross, 0xFF);
            wr16(rdram, kPad0 + kOldCross, 0);
        }
        // Skipped before its first picture is on show, a clip never ends: the decoder waits (0x89CF38) until the picture queue is
        // empty, nothing shows the picture as the main loop was left before it switched the display on (0x89A970), and the main
        // loop waits for the decoder. A press at the very end of the first clip did that: the second one saw it at once.
        // Such a press waits for the first picture.
        const uint32_t p = rd32(rdram, 0x0066D2D4u); // gp + 0x1A64, the player's state
        if (p == 0u || rd32(rdram, p + 0x800u) == 0u)
        {
            if (rd16(rdram, kPad0 + kNewCross) != 0 && rd16(rdram, kPad0 + kOldCross) == 0)
            {
                s_early = true;
                wr16(rdram, kPad0 + kOldCross, 0xFF);
            }
        }
        else if (s_early)
        {
            s_early = false;
            wr16(rdram, kPad0 + kNewCross, 0xFF);
            wr16(rdram, kPad0 + kOldCross, 0);
        }
    }

    void install(PS2Runtime &runtime)
    {
        s_play = runtime.lookupFunction(kPlayBootMovies);
        s_after = runtime.lookupFunction(kAfterMovies);
        s_updatePads = runtime.lookupFunction(kUpdatePads);
        int ok = 0;
        ok += (s_play && runtime.replaceFunction(kPlayBootMovies, &play)) ? 1 : 0;
        ok += (s_after && runtime.replaceFunction(kAfterMovies, &after)) ? 1 : 0;
        ok += (s_updatePads && runtime.replaceFunction(kUpdatePads, &updatePads)) ? 1 : 0;
        std::cout << "[gta_sa] boot movies on: " << ok << "/3 hooks" << std::endl;
    }
}

namespace gta_sa_libcdvd
{
    void apply(PS2Runtime &runtime)
    {
        // libdma: Pause/Watch become logged no-ops; Recv/RecvI use the runtime's working
        // normal-mode receive (sceDmaRecvN, same (chan, addr, size) arguments).
        int dmaOk = 0;
        dmaOk += runtime.replaceFunction(0x0054A960u, &dmaPause) ? 1 : 0;
        dmaOk += runtime.replaceFunction(0x0054A928u, &dmaWatch) ? 1 : 0;
        dmaOk += ps2_game_overrides::bindAddressHandler(runtime, 0x0054A870u, "sceDmaRecvN") ? 1 : 0; // sceDmaRecvI
        dmaOk += ps2_game_overrides::bindAddressHandler(runtime, 0x0054A7A8u, "sceDmaRecvN") ? 1 : 0; // sceDmaRecv
        std::cout << "[gta_sa:libdma] bound " << dmaOk << "/4 libdma handlers" << std::endl;

        // rand (0x550948) is the host's and keeps its own seed; srand ran as game code and set one rand never read, so
        // the game's fixed seeds (interior furniture, plants, doors, convoys) did nothing. PS2X_GTA_SRAND=0: as before.
        const char *seedEnv = std::getenv("PS2X_GTA_SRAND");
        if (!(seedEnv && seedEnv[0] == '0'))
            std::cout << "[gta_sa] srand bound: " << ps2_game_overrides::bindAddressHandler(runtime, 0x00550930u, "srand") << std::endl;

        struct Binding { uint32_t address; PS2Runtime::RecompiledFunction fn; const char *name; };
        const Binding bindings[] = {
            {0x0051E1F8u, &readDvdDualInfo, "sceCdReadDvdDualInfo"},
            {0x0051DB80u, &diskReadyOld, "sceCdDiskReady_old"},
            {0x0051E2C8u, &powerOff, "sceCdPowerOff"},
            {0x0051E120u, &setTimeout, "_sceCdSetTimeout"},
            {0x0051D690u, &scmdPrecheck, "_sceCd_scmd_prechk"},
            {0x0051D390u, &ncmdPrecheck, "_sceCd_ncmd_prechk"},
        };
        int ok = 0;
        for (const Binding &b : bindings)
        {
            if (runtime.replaceFunction(b.address, b.fn))
                ++ok;
            else
                std::cerr << "[gta_sa:libcdvd] could not bind " << b.name << std::endl;
        }
        std::cout << "[gta_sa:libcdvd] bound " << ok << "/" << (sizeof(bindings) / sizeof(bindings[0]))
                  << " libcdvd handlers" << std::endl;

        // Diagnostic: wrap scePadGetState (called right before the CPad::Update switch that read 0).
        // Snapshot the loaded main image now; on the first pad call, report ranges that became zero.
        // PS2X_GTA_DIAG_IMAGE=1 only: it keeps a 5.4 MB copy.
        static const bool s_diagImage = std::getenv("PS2X_GTA_DIAG_IMAGE") != nullptr;
        static std::vector<uint8_t> s_image(runtime.memory().getRDRAM() + 0x00100000u,
                                            runtime.memory().getRDRAM() + (s_diagImage ? 0x0066B900u : 0x00100000u));
        // Diagnostic: CTimer::Update (0x27B500; mapped from the PC 1.0 build). Logs timestep (0x66C1B0),
        // timescale (0x66C1A8) and frame counter (0x66C1B8) every 60 frames and whenever the step is large.
        if (std::getenv("PS2X_GTA_DIAG_TIMER") != nullptr)
        {
            static PS2Runtime::RecompiledFunction s_timerUpdate = runtime.lookupFunction(0x0027B500u);
            runtime.replaceFunction(0x0027B500u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                s_timerUpdate(rdram, ctx, rt);
                float step, scale; uint32_t frames;
                std::memcpy(&step, rdram + 0x66C1B0u, 4); std::memcpy(&scale, rdram + 0x66C1A8u, 4); std::memcpy(&frames, rdram + 0x66C1B8u, 4);
                static uint32_t n = 0;
                if ((++n % 60u) == 0u || step > 5.0f)
                    std::cerr << "[gta_sa:timer] n=" << n << " frames=" << frames << " step=" << step << " scale=" << scale << std::endl;
            });
        }

        if (std::getenv("PS2X_GTA_DIAG_ANIMLOOP") != nullptr)
        {
            // NextKeyFrame wrap point (0x105EB8): node a0 = CAnimBlendNode; +8 frame index (s16), +12 remaining time
            // (float), +16 sequence (+4 flags, +6? count, +8 frames), +20 association (+0x2A flags).
            static PS2Runtime::RecompiledFunction s_wrap = runtime.lookupFunction(0x00105EB8u);
            runtime.replaceFunction(0x00105EB8u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                static uint64_t n = 0;
                if (n == 0u)
                {
                    auto &s = rt->eeScheduler();
                    std::cerr << "[gta_sa:animloop] running on thread " << s.currentThreadId() << " sp=0x" << std::hex << getRegU32(ctx, 29)
                              << " sema(gp+0xA8) id=" << std::dec << rt->Load32(rdram, ctx, 0x0066B870u + 0xA8u) << std::endl;
                    for (int id = -8; id < 32; ++id)
                        if (const GuestThread *t = s.thread(id))
                            std::cerr << "  thread " << id << std::hex << " entry=0x" << t->entry << " stack=0x" << t->stack << " size=0x" << t->stackSize
                                      << " sp=0x" << getRegU32(&t->context, 29) << " pc=0x" << t->context.pc << " ra=0x" << getRegU32(&t->context, 31)
                                      << std::dec << " status=" << static_cast<int>(t->status) << " prio=" << t->currentPriority
                                      << " invocations=" << t->invocations.size() << std::endl;
                }
                if ((n++ % 500u) == 0u)
                {
                    const uint32_t node = getRegU32(ctx, 4);
                    auto rd = [&](uint32_t a) -> uint32_t { return rt->Load32(rdram, ctx, a); };
                    const uint32_t remRaw = rd(node + 12u), seq = rd(node + 16u), assoc = rd(node + 20u);
                    float rem; std::memcpy(&rem, &remRaw, 4);
                    const uint32_t seqW1 = rd(seq + 4u), frames = rd(seq + 8u);
                    float f0d, f1d; uint32_t r0 = rd(frames + 16u), r1 = rd(frames + 16u + 32u);
                    std::memcpy(&f0d, &r0, 4); std::memcpy(&f1d, &r1, 4);
                    std::cerr << "[gta_sa:animloop] wraps=" << n << std::hex << " node=0x" << node << " rem=0x" << remRaw << std::dec << " (" << rem
                              << ") idx=" << static_cast<int16_t>(rd(node + 8u) & 0xFFFFu) << std::hex << " seq=0x" << seq << " seq+4=0x" << seqW1
                              << " frames=0x" << frames << " key0.t=0x" << r0 << " key1.t=0x" << r1 << std::dec << " (" << f0d << "," << f1d << ")"
                              << std::hex << " assoc=0x" << assoc << " ra=0x" << getRegU32(ctx, 31) << " f0..f2=" << std::dec << ctx->f[0] << "," << ctx->f[1] << "," << ctx->f[2] << std::endl;
                }
                s_wrap(rdram, ctx, rt);
            });
        }

        if (std::getenv("PS2X_GTA_DIAG_TIMER") != nullptr)
        {
            // CAnimBlendNode::Update (0x105BA0): count calls and record its callers (ra) and their callers.
            static PS2Runtime::RecompiledFunction s_nodeUpdate = runtime.lookupFunction(0x00105BA0u);
            runtime.replaceFunction(0x00105BA0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                static uint64_t calls = 0;
                static std::map<uint32_t, uint64_t> byRa;
                ++calls;
                ++byRa[getRegU32(ctx, 31)];
                if (calls == 1u || (calls % 20000u) == 0u)
                {
                    float t, step; std::memcpy(&step, rdram + 0x66C1B0u, 4);
                    std::cerr << "[gta_sa:anim] NodeUpdate calls=" << calls << " step=" << step << " a0=0x" << std::hex << getRegU32(ctx, 4)
                              << " sp=0x" << getRegU32(ctx, 29) << " by ra:";
                    for (auto &kv : byRa) std::cerr << " " << kv.first << "=" << std::dec << kv.second << std::hex;
                    std::cerr << " stack:";
                    const uint32_t sp = getRegU32(ctx, 29);
                    for (uint32_t a = sp; a < sp + 0x200u; a += 4)
                    {
                        uint32_t w; std::memcpy(&w, rdram + (a & 0x01FFFFFFu), 4);
                        if (w >= 0x100000u && w < 0x66B900u) std::cerr << " " << w;
                    }
                    std::cerr << std::dec << std::endl;
                    (void)t;
                }
                s_nodeUpdate(rdram, ctx, rt);
            });
        }

        static PS2Runtime::RecompiledFunction s_padGetState = runtime.lookupFunction(0x00532D80u);
        if (s_diagImage) runtime.replaceFunction(0x00532D80u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            static bool diffed = false;
            if (!diffed)
            {
                diffed = true;
                gta_sa_thunks::dumpPadSwitchTable(rdram, "before scePadGetState");
                uint32_t zeroed = 0, changed = 0, ranges = 0;
                for (uint32_t off = 0; off < s_image.size();)
                {
                    const uint32_t a = 0x00100000u + off;
                    if (rdram[a] == s_image[off]) { ++off; continue; }
                    uint32_t end = off;
                    bool allZero = true;
                    while (end < s_image.size() && rdram[0x00100000u + end] != s_image[end])
                    {
                        allZero = allZero && rdram[0x00100000u + end] == 0;
                        ++end;
                    }
                    changed += end - off;
                    if (allZero) zeroed += end - off;
                    if (ranges < 40 && end - off >= 16)
                    {
                        ++ranges;
                        std::cerr << "[gta_sa:diag] changed 0x" << std::hex << a << "-0x" << (0x00100000u + end)
                                  << std::dec << " (" << (end - off) << " bytes" << (allZero ? ", now zero" : "") << ")" << std::endl;
                    }
                    off = end;
                }
                std::cerr << "[gta_sa:diag] main image bytes changed=" << changed << " of which zeroed=" << zeroed
                          << " ra=0x" << std::hex << getRegU32(ctx, 31) << std::dec << std::endl;
                uint32_t lo = 0xFFFFFFFFu, hi = 0u;
                for (uint32_t off = 0; off < s_image.size(); ++off)
                    if (rdram[0x00100000u + off] != s_image[off]) { if (lo == 0xFFFFFFFFu) lo = 0x00100000u + off; hi = 0x00100000u + off; }
                std::cerr << "[gta_sa:diag] changed span 0x" << std::hex << lo << "-0x" << hi << std::dec << std::endl;
            }
            s_padGetState(rdram, ctx, rt);
        });

        // Boot movies. FUN_00245900 loads mpeg.nm, plays \MOVIES\... (path at 0x5FA920 and, if gp+0x7A4 == 0,
        // the one at 0x5FA940), sets gp+0x7A4 = 1 and unloads (0x3C6CD0). The mpeg.nm player (Sony ezmpegstr
        // layout) runs main, decoder and an idle "while(1) RotateThreadReadyQueue(2)" thread at priority 2 and
        // presents from a VBlank handler. Each yield used to cost a C++ throw for a few guest cycles, so EE time
        // (VBlanks, IOP/CD streaming, audio) crawled at ~8% of real time and only the movie's black fade-in was
        // ever shown. Runtime gta-sa-movies makes yields cheap and charges their kernel time; on top of that
        // PS2X_VSYNC_CATCHUP is forced on while a movie plays so the guest clock never lags real time.
        // Default: play (on the gta-sa-movies runtime). PS2X_GTA_PLAY_MOVIES=0 restores the skip, =1 forces play.
        // Skip: the player itself skips on Cross just pressed (CPad 0x7016C0: NewState.Cross +0x20, OldState
        // +0x48), the first logo only after ~2.75 MB of it played (as on a PS2). Start (pad) / Esc (PC keys)
        // are turned into that Cross press while a movie plays; Enter (PC keys) is Cross already.
        {
            // Unset: play only on a runtime with the gta-sa-movies fixes (else ~8% speed, black fade-in only).
            const char *playMovies = std::getenv("PS2X_GTA_PLAY_MOVIES");
            const bool play = playMovies != nullptr ? playMovies[0] != '0'
                                                    : gta_sa_movies::runtimeHasMovieFix<EeScheduler>();
            if (!play)
            {
                runtime.replaceFunction(0x00245900u, [](uint8_t *rdram, R5900Context *, PS2Runtime *) {
                    writeGuest32(rdram, 0x0066B870u + 0x7A4u, 1u); // gp+0x7A4: "intro movies done"
                    static bool logged = false;
                    if (!logged) { logged = true; std::cout << "[gta_sa] boot movies skipped (PS2X_GTA_PLAY_MOVIES=0)" << std::endl; }
                });
            }
            else
            {
                gta_sa_movies::install(runtime);
            }
        }

        // FIX: game heap arena. CMemoryMgr::Init (0x100250) does arena = malloc(0x1754B80) (23.3 MB, i.e.
        // all RAM up to its own stack) then heapInit(0x66D400, arena, 0x1754B80). The runtime keeps
        // 0x1F00000-0x2000000 for its async-callback stacks, so that malloc returned 0 and the game built
        // its heap at address 0 over its own code/data (the MPEG work area then wiped 0x604540...).
        // 12-09: with gta-sa-heap the runtime keeps its pools/stacks at 0x10000-0x100000 and the heap runs to
        // 0x1FFC000, so the arena gets ~0x1746000 (59 KB short of the PS2's 0x1754B80).
        // Ask for what the runtime heap can give (minus a margin) and tell heapInit the real size.
        static uint32_t s_arenaSize = 0u;
        static PS2Runtime::RecompiledFunction s_malloc = runtime.lookupFunction(0x0054DEE0u);
        runtime.replaceFunction(0x0054DEE0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            if (getRegU32(ctx, 4) == 0x01754B80u && s_arenaSize == 0u)
            {
                const uint32_t end = rt->guestHeapEnd(), limit = rt->guestHeapLimit();
                const uint32_t margin = 0x00010000u; // 64 KB for late runtime guestMallocs (gta-sa-heap: pools/stacks moved to 0x10000-0x100000)
                uint32_t size = (limit > end + margin) ? ((limit - end - margin) & ~0xFFFu) : 0u;
                if (size > 0x01754B80u) size = 0x01754B80u;
                s_arenaSize = size;
                std::cerr << "[gta_sa:heap] game arena request 0x1754b80 -> 0x" << std::hex << size << " (heap end 0x"
                          << end << " limit 0x" << limit << ")" << std::dec << std::endl;
                gtaSetReg32(ctx, 4, size);
            }
            s_malloc(rdram, ctx, rt);
            if (s_arenaSize != 0u && getRegU32(ctx, 2) == 0u)
                std::cerr << "[gta_sa:heap] arena malloc still returned 0" << std::endl;
        });
        static PS2Runtime::RecompiledFunction s_heapInit = runtime.lookupFunction(0x0010CD50u);
        runtime.replaceFunction(0x0010CD50u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            if (getRegU32(ctx, 4) == 0x0066D400u && getRegU32(ctx, 6) == 0x01754B80u && s_arenaSize != 0u)
            {
                std::cerr << "[gta_sa:heap] main heap init base=0x" << std::hex << getRegU32(ctx, 5) << " size 0x1754b80 -> 0x"
                          << s_arenaSize << std::dec << std::endl;
                gtaSetReg32(ctx, 6, s_arenaSize);
            }
            s_heapInit(rdram, ctx, rt);
        });

        // Diagnostic (loading-screen thread hang): count calls to the VBLANK handler (0x593B10), the
        // thread body helpers, and print the stop flags periodically.
        if (std::getenv("PS2X_GTA_DIAG_LOADTHREAD") != nullptr)
        {
            struct Counter { uint32_t pc; PS2Runtime::RecompiledFunction orig; const char *name; uint64_t n; };
            static Counter c[] = {
                {0x00593B10u, nullptr, "vblank-handler", 0}, {0x00593520u, nullptr, "ld-593520", 0},
                {0x00592EE0u, nullptr, "ld-592ee0", 0},      {0x00593080u, nullptr, "ld-593080", 0},
                {0x005939A0u, nullptr, "ld-thread-entry", 0}};
            for (auto &e : c) e.orig = runtime.lookupFunction(e.pc);
            static auto report = [](uint8_t *rdram, R5900Context *ctx) {
                static uint64_t total = 0;
                if ((++total % 600u) != 1u) return;
                uint8_t f19b0 = rdram[0x0066B870u + 0x19B0u], f19b8 = rdram[0x0066B870u + 0x19B8u];
                uint8_t f19bc = rdram[0x0066B870u + 0x19BCu], f19ec = rdram[0x0066B870u + 0x19ECu], f19e8 = rdram[0x0066B870u + 0x19E8u];
                std::cerr << "[gta_sa:ldiag]";
                for (auto &e : c) std::cerr << " " << e.name << "=" << e.n;
                std::cerr << " flags 19b0=" << int(f19b0) << " 19b8=" << int(f19b8) << " 19bc=" << int(f19bc)
                          << " 19e8=" << int(f19e8) << " 19ec=" << int(f19ec) << " pc=0x" << std::hex << ctx->pc << std::dec << std::endl;
            };
            runtime.replaceFunction(c[0].pc, [](uint8_t *r, R5900Context *x, PS2Runtime *rt) { ++c[0].n; report(r, x); c[0].orig(r, x, rt); });
            runtime.replaceFunction(c[1].pc, [](uint8_t *r, R5900Context *x, PS2Runtime *rt) { ++c[1].n; c[1].orig(r, x, rt); });
            runtime.replaceFunction(c[2].pc, [](uint8_t *r, R5900Context *x, PS2Runtime *rt) { ++c[2].n; c[2].orig(r, x, rt); });
            runtime.replaceFunction(c[3].pc, [](uint8_t *r, R5900Context *x, PS2Runtime *rt) { ++c[3].n; c[3].orig(r, x, rt); });
            runtime.replaceFunction(c[4].pc, [](uint8_t *r, R5900Context *x, PS2Runtime *rt) { ++c[4].n; report(r, x); c[4].orig(r, x, rt); });
            // Pause (0x592E10) / resume (0x592E80) of the loading screen: log caller.
            static PS2Runtime::RecompiledFunction s_pause = runtime.lookupFunction(0x00592E10u);
            static PS2Runtime::RecompiledFunction s_resume = runtime.lookupFunction(0x00592E80u);
            runtime.replaceFunction(0x00592E10u, [](uint8_t *r, R5900Context *x, PS2Runtime *rt) {
                std::cerr << "[gta_sa:ldiag] PAUSE loading screen ra=0x" << std::hex << getRegU32(x, 31) << std::dec << std::endl;
                s_pause(r, x, rt);
            });
            runtime.replaceFunction(0x00592E80u, [](uint8_t *r, R5900Context *x, PS2Runtime *rt) {
                std::cerr << "[gta_sa:ldiag] RESUME loading screen ra=0x" << std::hex << getRegU32(x, 31) << std::dec << std::endl;
                s_resume(r, x, rt);
            });
        }

        // Diagnostic: log large memsets (memset = 0x54EC68: (dst, value, size)). PS2X_GTA_DIAG_MEMSET=1 only.
        static PS2Runtime::RecompiledFunction s_memset = runtime.lookupFunction(0x0054EC68u);
        if (std::getenv("PS2X_GTA_DIAG_MEMSET") != nullptr) runtime.replaceFunction(0x0054EC68u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            static int logged = 0;
            const uint32_t dst = getRegU32(ctx, 4), size = getRegU32(ctx, 6);
            if (size >= 0x10000u && logged < 64)
            {
                ++logged;
                std::cerr << "[gta_sa:diag] memset dst=0x" << std::hex << dst << " val=0x" << getRegU32(ctx, 5) << " size=0x"
                          << size << " ra=0x" << getRegU32(ctx, 31) << std::dec << std::endl;
            }
            s_memset(rdram, ctx, rt);
        });

        // Diagnostic: CLOTHES octree nodes in scratchpad with a bad vtable (see gta_sa_clothes_diag).
        if (std::getenv("PS2X_GTA_DIAG_CLOTHES") != nullptr)
            gta_sa_clothes_diag::apply(runtime);

        gta_sa_txdguard::apply(runtime);

        // Last: register jump thunks in the main ELF code range (after all other bindings).
        gta_sa_thunks::apply(runtime.memory().getRDRAM(), runtime, 0x00100000u, 0x0066B900u);
    }
}
