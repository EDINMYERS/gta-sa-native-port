// gta_sa_txdguard.inc - texture dictionaries: keeps the user count of parent dictionaries right.
//
// Included by gta_sa_libcdvd_fixes.inc; its apply() turns this on. PS2X_GTA_TXD_GUARD=0 keeps the game's own code.
// PS2X_GTA_DIAG_TXD=1 logs every case (otherwise the first ones only).
//
// Why: a freeze after the mission "Big Smoke", found by github.com/batinium/gta-sa-ps2-recompiled (issue 36; this is
// their keepParentUsers and find guard, rewritten for v3.00). It is a mistake in the game itself, a PS2 has it too:
// a dictionary with a parent counts as a user of the parent from the moment it has loaded (0x301254, 0x301414), but
// CTxdStore::RemoveTxd takes that user off without looking whether the dictionary ever loaded. Two ways lead there:
//   - the second half of a big file does not fit into memory: 0x2C2940 marks it loaded (0x2C2B04), then removes it;
//   - a dictionary is dropped between its two halves (load state 4, RemoveTxd called from 0x2C1D04).
// Each time the parent loses a user of somebody else. At 0 users the parent is deleted (0x3016C8) while loaded children
// still point to it, and the next texture search walks freed memory. If that was written over, the search may never end.
//
// CTxdStore (SLUS_209.46 v3.00, gp = 0x66B870): pool at gp+0xF64: +0 entries, +4 flags (0x80 = free), +8 size (3610).
// Entry, 12 bytes: +0 RwTexDictionary, +4 users (s16), +6 parent slot (s16, -1 none), +8 name hash.
// RwTexDictionary: +0 type (6), +8 / +0xC texture list; at +[gp+0xF78] the parent dictionary.
// RwTexture: +4 dictionary, +8 / +0xC list links, +0x10 name.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace gta_sa_txdguard
{
namespace detail
{
    constexpr uint32_t kRemoveTxd = 0x003014F0u;    // CTxdStore::RemoveTxd(slot)
    constexpr uint32_t kFindCallback = 0x003017C0u; // the store's texture find callback(name)
    constexpr uint32_t kForAllTextures = 0x003468E0u; // RwTexDictionaryForAllTextures(dict, callback, data)
    constexpr uint32_t kRaHalfLoaded = 0x002C1D0Cu; // RemoveModel: RemoveTxd of a dictionary with one half read
    constexpr uint32_t kGp = 0x0066B870u;
    constexpr uint32_t kPool = kGp + 0xF64u, kParentOffset = kGp + 0xF78u, kTexDictModule = kGp + 0x1078u;
    constexpr uint32_t kCurrentDict = 0x00825B30u + 0x10u; // + [kTexDictModule]
    constexpr uint32_t kLoadedBase = 0x00100000u, kRamEnd = 0x02000000u;
    constexpr uint32_t kMaxTextures = 4096u;
    constexpr int kMaxParents = 16;

    inline PS2Runtime::RecompiledFunction s_removeTxd = nullptr, s_findCallback = nullptr, s_forAllTextures = nullptr;
    inline bool s_log = false;
    inline uint32_t s_kept = 0u, s_badSlot = 0u, s_badDict = 0u; // game thread only

    inline uint32_t rd32(const uint8_t *m, uint32_t a)
    {
        uint32_t v;
        std::memcpy(&v, m + (a & 0x01FFFFFCu), 4);
        return v;
    }
    inline int32_t rd16(const uint8_t *m, uint32_t a)
    {
        int16_t v;
        std::memcpy(&v, m + (a & 0x01FFFFFEu), 2);
        return v;
    }
    inline void wr16(uint8_t *m, uint32_t a, int32_t v)
    {
        const int16_t s = static_cast<int16_t>(v);
        std::memcpy(m + (a & 0x01FFFFFEu), &s, 2);
    }
    inline uint8_t rd8(const uint8_t *m, uint32_t a) { return m[a & 0x01FFFFFFu]; }
    inline bool inRam(uint32_t p) { return (p & 3u) == 0u && p >= kLoadedBase && p < kRamEnd - 0x60u; }

    // The entry of a used slot, else 0.
    inline uint32_t entryOf(const uint8_t *m, int32_t slot)
    {
        const uint32_t pool = rd32(m, kPool);
        if (!inRam(pool) || slot < 0 || slot >= static_cast<int32_t>(rd32(m, pool + 8u)))
            return 0u;
        if ((rd8(m, rd32(m, pool + 4u) + static_cast<uint32_t>(slot)) & 0x80u) != 0u)
            return 0u;
        return rd32(m, pool) + 12u * static_cast<uint32_t>(slot);
    }

    // nullptr: a whole dictionary, its list can be walked.
    inline const char *problem(const uint8_t *m, uint32_t dict)
    {
        if (!inRam(dict))
            return "not an address";
        if (rd8(m, dict) != 6u)
            return "not a dictionary";
        const uint32_t head = dict + 8u;
        uint32_t last = head, count = 0u;
        for (uint32_t link = rd32(m, head); link != head; last = link, link = rd32(m, link))
            if (!inRam(link) || rd32(m, link + 4u) != last || ++count > kMaxTextures)
                return "broken texture list";
        return nullptr;
    }

    // The game's name comparison: upper and lower case alike.
    inline bool sameName(const uint8_t *m, uint32_t a, uint32_t b)
    {
        const auto up = [](uint8_t c) { return c >= 'a' && c <= 'z' ? static_cast<uint8_t>(c - 32) : c; };
        for (uint32_t i = 0; i < 32u; ++i)
        {
            const uint8_t ca = up(rd8(m, a + i)), cb = up(rd8(m, b + i));
            if (ca != cb)
                return false;
            if (ca == 0u)
                break;
        }
        return true;
    }

    inline uint32_t findTexture(const uint8_t *m, uint32_t dict, uint32_t name)
    {
        const uint32_t head = dict + 8u;
        for (uint32_t link = rd32(m, head); link != head; link = rd32(m, link))
            if (sameName(m, link + 8u, name))
                return link - 8u;
        return 0u;
    }

    inline void removeTxdWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (ctx->pc != kRemoveTxd) // resumed inside the game's own code
            return s_removeTxd(rdram, ctx, rt);
        const int32_t slot = static_cast<int32_t>(getRegU32(ctx, 4));
        const uint32_t ra = getRegU32(ctx, 31), entry = entryOf(rdram, slot);
        if (entry == 0u)
        {
            // The game would take the memory beside the store, or address 0, for an entry.
            if (++s_badSlot <= 3u || s_log)
                std::cerr << "[gta_sa:txd] RemoveTxd(" << slot << ") left out: no such dictionary, caller 0x" << std::hex << ra << std::dec
                          << std::endl;
            ctx->pc = ra; // a void function
            return;
        }
        const uint32_t parent = entryOf(rdram, rd16(rdram, entry + 6u));
        const bool empty = rd32(rdram, entry) == 0u;
        if (parent != 0u && (empty || ra == kRaHalfLoaded))
        {
            const int32_t users = rd16(rdram, parent + 4u);
            if (++s_kept <= 5u || s_log)
                std::cerr << "[gta_sa:txd] dictionary " << slot << (empty ? " did not load" : " was dropped half loaded") << ": its parent "
                          << rd16(rdram, entry + 6u) << " keeps its " << users << " users (" << s_kept << " times so far)" << std::endl;
            if (empty)
            {
                ctx->pc = ra; // nothing is loaded in this slot: nothing to remove
                return;
            }
            wr16(rdram, parent + 4u, users + 1); // the game's code takes it off again
        }
        s_removeTxd(rdram, ctx, rt);
    }

    // The search goes from the current dictionary to its parents. A broken one ends it: a missing texture, not a freeze.
    inline void findCallbackWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (ctx->pc != kFindCallback)
            return s_findCallback(rdram, ctx, rt);
        const uint32_t parentOffset = rd32(rdram, kParentOffset);
        const uint32_t first = rd32(rdram, rd32(rdram, kTexDictModule) + kCurrentDict);
        const char *why = nullptr;
        uint32_t bad = first;
        for (int depth = 0; bad != 0u && depth < kMaxParents; ++depth, bad = rd32(rdram, bad + parentOffset))
            if ((why = problem(rdram, bad)) != nullptr)
                break;
        if (why == nullptr)
            return s_findCallback(rdram, ctx, rt);

        const uint32_t name = getRegU32(ctx, 4);
        uint32_t found = 0u;
        for (uint32_t dict = first; dict != bad && found == 0u; dict = rd32(rdram, dict + parentOffset))
            found = findTexture(rdram, dict, name);
        if (++s_badDict <= 5u || s_log)
        {
            char text[33] = {};
            for (uint32_t i = 0; i < 32u && rd8(rdram, name + i) != 0u; ++i)
                text[i] = static_cast<char>(rd8(rdram, name + i));
            std::cerr << "[gta_sa:txd] texture \"" << text << "\" " << (found != 0u ? "found, but " : "not found: ")
                      << (bad == first ? "the dictionary 0x" : "the parent dictionary 0x") << std::hex << bad << std::dec << " is gone (" << why
                      << ")" << std::endl;
        }
        setReturnU32(ctx, found);
        ctx->pc = getRegU32(ctx, 31);
    }

    // A pointer that cannot be a dictionary: its list would never end.
    inline void forAllTexturesWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t dict = getRegU32(ctx, 4);
        if (ctx->pc != kForAllTextures || inRam(dict))
            return s_forAllTextures(rdram, ctx, rt);
        if (++s_badDict <= 5u || s_log)
            std::cerr << "[gta_sa:txd] no dictionary at 0x" << std::hex << dict << ", caller 0x" << getRegU32(ctx, 31) << std::dec << std::endl;
        setReturnU32(ctx, dict);
        ctx->pc = getRegU32(ctx, 31);
    }
} // namespace detail

inline void apply(PS2Runtime &runtime)
{
    using namespace detail;
    const char *env = std::getenv("PS2X_GTA_TXD_GUARD");
    if (env != nullptr && env[0] == '0')
    {
        std::cerr << "[gta_sa:txd] PS2X_GTA_TXD_GUARD=0: the game's own code" << std::endl;
        return;
    }
    const char *log = std::getenv("PS2X_GTA_DIAG_TXD");
    s_log = log != nullptr && log[0] == '1';
    struct Wrap
    {
        uint32_t pc;
        PS2Runtime::RecompiledFunction fn, *orig;
    };
    const Wrap wraps[] = {{kRemoveTxd, &removeTxdWrap, &s_removeTxd},
                          {kFindCallback, &findCallbackWrap, &s_findCallback},
                          {kForAllTextures, &forAllTexturesWrap, &s_forAllTextures}};
    int ok = 0;
    for (const Wrap &w : wraps)
    {
        *w.orig = runtime.hasFunction(w.pc) ? runtime.lookupFunction(w.pc) : nullptr;
        if (*w.orig != nullptr && runtime.replaceFunction(w.pc, w.fn))
            ++ok;
    }
    std::cerr << "[gta_sa:txd] texture dictionary guard on (" << ok << "/3)" << std::endl;
}
} // namespace gta_sa_txdguard
