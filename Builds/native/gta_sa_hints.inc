// gta_sa_hints.inc - on-screen hints follow the device in use (GTA SA PS2 SLUS-20946 v3.00).
// Included by gta_sa_pcinput.inc; its apply() turns this on together with the PC keyboard controls. It wraps
// CText::Get (0x18ED90): lookup() answers before the game's own search.
//
// The launcher makes the game load TEXT/AMERICAN_PCKEYS.GXT (PC key names) through PS2X_VFS_REDIRECT. This file reads
// that one and the original TEXT/AMERICAN.GXT from the disc folder, keeps the PS2 wording of every entry that differs
// (477 hints, 27 KB) in guest memory, and returns it while the controller is the active device. Keyboard/mouse: the
// game's own search runs untouched.
//
// A hint already on screen changes too, about half a second after the player changes device (refresh(), before each
// CHud::DrawHelpText 0x2ADF70). The game copies the hint into a 256-byte buffer (0x7C3B20) and compares it every frame
// with the one it is showing (0x7C3C20); when they differ it fades the old one out and the new one in, box size
// included. So refresh() only writes the other wording there, with the timers the setter (0x2A9280) uses.
//
// Off when the launcher ran with -Ps2Prompts (no redirect: every hint shows pad buttons already).
// PS2X_GTA_HINTS=pad / kbm forces one wording, 0 turns this off, flip changes it every 4 s (test without a controller).

#include "runtime/input_manager.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gta_sa_hints
{
    // The game's key hash (0x4D66E0): CRC-32 of the upper-case key, start 0xFFFFFFFF, no final inversion.
    // Returns false if there is no terminator within 32 characters (not a text key).
    inline bool hashKey(const uint8_t *key, uint32_t &hash)
    {
        uint32_t c = 0xFFFFFFFFu;
        for (int i = 0; i < 32; ++i)
        {
            uint8_t ch = key[i];
            if (ch == 0u)
            {
                hash = c;
                return i != 0;
            }
            if (ch >= 'a' && ch <= 'z')
                ch = static_cast<uint8_t>(ch - 'a' + 'A');
            c ^= ch;
            for (int b = 0; b < 8; ++b)
                c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
        }
        return false;
    }

    // (table index << 32 | key hash) -> text. False if the file is not a well-formed GXT.
    using Texts = std::unordered_map<uint64_t, std::string>;
    inline bool readGxt(const std::filesystem::path &path, Texts &out)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return false;
        const std::vector<char> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto u32 = [&](size_t at, uint32_t &v) {
            if (at > b.size() || b.size() - at < 4u)
                return false;
            std::memcpy(&v, b.data() + at, 4);
            return true;
        };
        uint32_t tablBytes = 0;
        if (b.size() < 12u || std::memcmp(b.data() + 4, "TABL", 4) != 0 || !u32(8, tablBytes) || tablBytes > b.size() - 12u)
            return false;
        for (uint32_t t = 0; t < tablBytes / 12u; ++t)
        {
            uint32_t at = 0, keyBytes = 0;
            if (!u32(12u + t * 12u + 8u, at))
                return false;
            size_t tkey = at;
            if (std::strncmp(b.data() + 12u + t * 12u, "MAIN", 8) != 0)
                tkey += 8u; // every table but MAIN starts with its name
            if (!u32(tkey + 4u, keyBytes) || std::memcmp(b.data() + tkey, "TKEY", 4) != 0)
                return false;
            const size_t text = tkey + 8u + keyBytes + 8u; // past the TDAT header
            for (uint32_t k = 0; k < keyBytes / 8u; ++k)
            {
                uint32_t off = 0, hash = 0;
                if (!u32(tkey + 8u + k * 8u, off) || !u32(tkey + 12u + k * 8u, hash))
                    return false;
                const size_t s = text + off;
                if (s >= b.size())
                    return false;
                const void *end = std::memchr(b.data() + s, 0, b.size() - s);
                if (end == nullptr)
                    return false;
                out[(static_cast<uint64_t>(t) << 32) | hash] = std::string(b.data() + s, static_cast<const char *>(end));
            }
        }
        return true;
    }

    struct Hint
    {
        std::string pad, keys;
    };
    using Hints = std::unordered_map<uint32_t, Hint>;

    // Key hash -> both wordings, for every entry that differs. A key whose wording depends on the text table is
    // left out: the lookup does not know which table the game will find it in (v3.00 has none).
    inline Hints controllerHints(const Texts &ps2, const Texts &pc)
    {
        Hints out;
        std::unordered_set<uint32_t> skip;
        for (const auto &[id, text] : ps2)
        {
            const auto other = pc.find(id);
            if (other == pc.end() || other->second == text)
                continue;
            const uint32_t hash = static_cast<uint32_t>(id);
            const auto [it, added] = out.emplace(hash, Hint{text, other->second});
            if (!added && (it->second.pad != text || it->second.keys != other->second))
                skip.insert(hash);
        }
        for (const auto &[id, text] : ps2)
        {
            const auto it = out.find(static_cast<uint32_t>(id));
            if (it != out.end() && it->second.pad != text)
                skip.insert(static_cast<uint32_t>(id));
        }
        for (const uint32_t hash : skip)
            out.erase(hash);
        return out;
    }

    // Finds a shown hint by its text, to give it the other device's wording. A few hints share one wording but differ
    // in the other; for those the last hint the game asked for decides, and without it the hint is left as it is.
    class Wordings
    {
    public:
        void build(const Hints &hints)
        {
            m_hints = hints;
            for (const auto &[hash, h] : m_hints)
            {
                m_byPad[h.pad].push_back(hash);
                m_byKeys[h.keys].push_back(hash);
            }
        }
        // The wording for the wanted device, or nullptr if the text is not a hint, is already right, or is ambiguous.
        const std::string *other(const std::string &shown, bool wantPad, uint32_t lastHash) const
        {
            const auto &have = wantPad ? m_byPad : m_byKeys;
            const auto &from = wantPad ? m_byKeys : m_byPad;
            if (have.count(shown) != 0)
                return nullptr;
            const auto it = from.find(shown);
            if (it == from.end())
                return nullptr;
            const std::string *found = nullptr;
            bool unclear = false;
            for (const uint32_t hash : it->second)
            {
                const Hint &h = m_hints.at(hash);
                const std::string &want = wantPad ? h.pad : h.keys;
                if (hash == lastHash)
                    return &want;
                if (found != nullptr && *found != want)
                    unclear = true;
                else
                    found = &want;
            }
            return unclear ? nullptr : found;
        }

    private:
        Hints m_hints;
        std::unordered_map<std::string, std::vector<uint32_t>> m_byPad, m_byKeys;
    };

#ifndef GTA_SA_HINTS_TEST
    inline std::unordered_map<uint32_t, uint32_t> s_addr; // key hash -> guest address (written once, in load())
    inline int s_force = -1; // -1 follow the active device, 0 keyboard, 1 controller, 2 flip every 4 s (test)
    inline uint32_t s_lastHash = 0;                       // last hint the game looked up (game thread)
    inline Wordings s_wordings;
    inline std::string s_poolKeys; // PL_H1 (pool, the wager) with PC keys; its PC wording left out how player 2 joins

    constexpr uint32_t kHelpText = 0x007C3B20u, kHelpLast = 0x007C3C20u, kHelpDrawn = 0x007C3D20u; // char[256] each
    // s32: 0 nothing shown, 1 fully shown (timed or permanent), 2 just appeared, 3 fading out at the end of its time,
    // 4 the old text fading out before a new one. HelpText != Last moves 1-3 to 4 (fade, then a new full display time).
    // (gp+0xB38..0xB40 are the stat-bar fields of "stat increased" boxes, not timers: never touch them.)
    constexpr uint32_t kGpHelpState = 0xB30u;

    inline bool padWanted()
    {
        if (s_force == 2)
            return (std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 4) % 2 != 0;
        return s_force >= 0 ? s_force == 1 : ps2x::input::activeDevice() == ps2x::input::Device::Pad;
    }

    inline void load(PS2Runtime &runtime)
    {
        const char *mode = std::getenv("PS2X_GTA_HINTS");
        if (mode && mode[0] == '0')
            return;
        s_force = mode && std::strcmp(mode, "pad") == 0 ? 1 : mode && std::strcmp(mode, "kbm") == 0 ? 0 : mode && std::strcmp(mode, "flip") == 0 ? 2 : -1;
        const char *redirect = std::getenv("PS2X_VFS_REDIRECT");
        if (redirect == nullptr || std::strstr(redirect, "AMERICAN_PCKEYS.GXT") == nullptr)
            return;

        const std::filesystem::path dir = PS2Runtime::getIoPaths().cdRoot / "TEXT";
        Texts ps2, pc;
        if (!readGxt(dir / "AMERICAN.GXT", ps2) || !readGxt(dir / "AMERICAN_PCKEYS.GXT", pc))
        {
            std::cerr << "[gta_sa:hints] could not read the two text files; hints keep the PC keys" << std::endl;
            return;
        }
        const auto hints = controllerHints(ps2, pc);
        uint32_t bytes = 0;
        for (const auto &h : hints)
            bytes += static_cast<uint32_t>(h.second.pad.size()) + 1u;
        if (bytes == 0u || bytes > 0x10000u)
            return;
        // The callback-stack area is guest memory the game never touches (764 KB). Returned: end of the block - 0x10.
        const uint32_t size = (bytes + 0x1Fu) & ~0xFu;
        const uint32_t top = runtime.reserveAsyncCallbackStack(size, 16u);
        if (top == 0u)
        {
            std::cerr << "[gta_sa:hints] no guest memory for the controller hints" << std::endl;
            return;
        }
        uint32_t at = top + 0x10u - size;
        uint8_t *rdram = runtime.memory().getRDRAM();
        for (const auto &[hash, hint] : hints)
        {
            const std::string &text = hint.pad;
            std::memcpy(gta_sa_frontend::ram(rdram, at), text.c_str(), text.size() + 1u);
            s_addr.emplace(hash, at);
            at += static_cast<uint32_t>(text.size()) + 1u;
        }
        s_wordings.build(hints);
        uint32_t pool = 0;
        if (hashKey(reinterpret_cast<const uint8_t *>("PL_H1"), pool) && hints.count(pool) != 0)
            s_poolKeys = hints.at(pool).keys;
        std::cout << "[gta_sa:hints] " << s_addr.size() << " hints follow the device in use (" << bytes << " bytes)" << std::endl;
    }

    // Texts that begin with "Player 2" speak to the one with the controller, whatever player 1 uses.
    inline bool forSecondPlayer(const char *text)
    {
        return std::strncmp(text, "Player 2", 8) == 0 && ps2x::input::secondPlayerPresent();
    }

    // Guest address of the controller wording for this text key, or 0 to let the game look it up.
    inline uint32_t lookup(uint8_t *rdram, uint32_t key)
    {
        if (s_addr.empty() || key == 0u)
            return 0u;
        uint32_t hash = 0;
        if (!hashKey(gta_sa_frontend::ram(rdram, key), hash))
            return 0u;
        const auto it = s_addr.find(hash);
        if (it == s_addr.end())
            return 0u;
        s_lastHash = hash;
        if (!padWanted() && !forSecondPlayer(reinterpret_cast<const char *>(gta_sa_frontend::ram(rdram, it->second))))
            return 0u;
        static int s_logs = 0;
        if (s_logs < 20)
        {
            ++s_logs;
            std::cout << "[gta_sa:hints] controller wording for "
                      << reinterpret_cast<const char *>(gta_sa_frontend::ram(rdram, key)) << std::endl;
        }
        return it->second;
    }

    // Before each draw of the help box: give the hint on screen the wording of the device in use.
    inline void refresh(uint8_t *rdram, uint32_t gp)
    {
        if (s_addr.empty())
            return;
        // Wait until the device has been the same for 15 draws, so a nudged mouse does not make the box flicker.
        static bool s_pad = false;
        static int s_draws = 0;
        const bool pad = padWanted();
        if (pad != s_pad)
        {
            s_pad = pad;
            s_draws = 0;
        }
        if (s_draws < 15)
        {
            ++s_draws;
            return;
        }
        const uint32_t state = gta_sa_frontend::rd32(rdram, gp + kGpHelpState);
        char *shown = reinterpret_cast<char *>(gta_sa_frontend::ram(rdram, kHelpText));
        // 0: nothing on screen, and writing would bring an old hint back. 3: it is fading out because its time is up;
        // a change would count as a new message and show it again for its full time.
        if (state == 0u || state == 3u || state > 4u || shown[0] == 0 || std::memchr(shown, 0, 256) == nullptr)
            return;
        const std::string *want = s_wordings.other(shown, pad || forSecondPlayer(shown), s_lastHash);
        if (want == nullptr || want->size() > 255u)
            return;
        char text[256] = {};
        std::memcpy(text, want->data(), want->size());
        // All three buffers hold the same text, so the game sees no new message: the wording changes at once, with
        // no fade and no new display time. In state 4 only HelpText and Last: that swaps the queued text.
        std::memcpy(shown, text, sizeof(text));
        std::memcpy(gta_sa_frontend::ram(rdram, kHelpLast), text, sizeof(text));
        if (state != 4u)
            std::memcpy(gta_sa_frontend::ram(rdram, kHelpDrawn), text, sizeof(text));
        static int s_logs = 0;
        if (s_logs < 20)
        {
            ++s_logs;
            std::cout << "[gta_sa:hints] hint on screen now for the " << (pad ? "controller" : "keyboard") << std::endl;
        }
    }

    // Two players: the PS2 texts ask for a controller in "port 2". While player 2 has none, say what to do here.
    struct SecondPlayerText
    {
        const char *key;
        bool switchedOn; // F4: two players are on, only the controller is missing
        const char *text;
        uint32_t address;
    };
    inline SecondPlayerText s_secondPlayer[] = {
        {"PU_2PLN", false, "Two players: press ~h~F4~w~, then any button on the second player's controller.", 0u},
        {"PU_2PLN", true, "Two players: connect a controller for player 2 and press any button on it.", 0u},
        {"NOCNT2", false, "Player 2 has no controller. Press F4 to continue.", 0u},
        {"NOCNT2", true, "Please connect the controller of player 2 to continue.", 0u},
    };
    inline uint32_t s_poolWager = 0; // s_poolKeys and the line for player 2

    inline bool loadSecondPlayer(PS2Runtime &runtime)
    {
        const std::string pool = s_poolKeys.empty() ? s_poolKeys : s_poolKeys + "~N~Player 2 press the ~h~START~w~ button to play a 2 player game.";
        uint32_t bytes = static_cast<uint32_t>(pool.size()) + 1u;
        for (const SecondPlayerText &t : s_secondPlayer)
            bytes += static_cast<uint32_t>(std::strlen(t.text)) + 1u;
        const uint32_t size = (bytes + 0x1Fu) & ~0xFu;
        const uint32_t top = runtime.reserveAsyncCallbackStack(size, 16u); // as in load()
        if (top == 0u)
            return false;
        uint32_t at = top + 0x10u - size;
        for (SecondPlayerText &t : s_secondPlayer)
        {
            const uint32_t length = static_cast<uint32_t>(std::strlen(t.text)) + 1u;
            std::memcpy(gta_sa_frontend::ram(runtime.memory().getRDRAM(), at), t.text, length);
            t.address = at;
            at += length;
        }
        std::memcpy(gta_sa_frontend::ram(runtime.memory().getRDRAM(), at), pool.c_str(), pool.size() + 1u);
        s_poolWager = pool.empty() ? 0u : at;
        return true;
    }

    inline uint32_t secondPlayerText(uint8_t *rdram, uint32_t key)
    {
        if (key == 0u || s_secondPlayer[0].address == 0u)
            return 0u;
        const char *name = reinterpret_cast<const char *>(gta_sa_frontend::ram(rdram, key));
        if (name[0] != 'P' && name[0] != 'N')
            return 0u;
        if (ps2x::input::secondPlayerPresent())
            return s_poolWager != 0u && std::strncmp(name, "PL_H1", 8) == 0 && !padWanted() ? s_poolWager : 0u;
        for (const SecondPlayerText &t : s_secondPlayer)
            if (std::strncmp(name, t.key, 8) == 0 && t.switchedOn == ps2x::input::twoPlayers())
                return t.address;
        return 0u;
    }

    constexpr uint32_t kTheText = 0x0069FA10u; // the game's one CText (a0 of every CText::Get)
    inline PS2Runtime::RecompiledFunction s_textGet = nullptr;  // 0x18ED90 CText::Get(this, key)
    inline void textGetWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        uint32_t hint = 0u;
        if (getRegU32(ctx, 4) == kTheText)
            if (hint = secondPlayerText(rdram, getRegU32(ctx, 5)); hint != 0u || (hint = lookup(rdram, getRegU32(ctx, 5))) != 0u)
            {
                setReturnU32(ctx, hint);
                ctx->pc = getRegU32(ctx, 31);
                return;
            }
        s_textGet(rdram, ctx, rt);
    }

    inline PS2Runtime::RecompiledFunction s_drawHelp = nullptr; // 0x2ADF70 CHud::DrawHelpText
    inline void drawHelpWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        refresh(rdram, getRegU32(ctx, 28));
        s_drawHelp(rdram, ctx, rt);
    }

    inline void apply(PS2Runtime &runtime)
    {
        constexpr uint32_t kTextGet = 0x0018ED90u, kDrawHelp = 0x002ADF70u;
        if (!runtime.hasFunction(kTextGet))
            return; // checked before load() reserves guest memory for the controller wordings
        load(runtime);
        if (!loadSecondPlayer(runtime) && s_addr.empty())
            return;
        s_textGet = runtime.hasFunction(kTextGet) ? runtime.lookupFunction(kTextGet) : nullptr;
        if (s_textGet == nullptr || !runtime.replaceFunction(kTextGet, &textGetWrap))
        {
            std::cerr << "[gta_sa:hints] could not wrap CText::Get; hints keep the PC keys" << std::endl;
            s_addr.clear();
            return;
        }
        if (s_addr.empty())
            return;
        s_drawHelp = runtime.hasFunction(kDrawHelp) ? runtime.lookupFunction(kDrawHelp) : nullptr;
        if (s_drawHelp == nullptr || !runtime.replaceFunction(kDrawHelp, &drawHelpWrap))
            std::cerr << "[gta_sa:hints] could not wrap DrawHelpText; only new hints follow the device" << std::endl;
    }
#endif
}
