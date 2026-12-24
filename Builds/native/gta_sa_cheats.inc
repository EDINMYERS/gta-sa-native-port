// Typed cheats like the PC version (12-16): type a PC cheat word (HESOYAM, BAGUVIX, ...) while playing, and the
// PS2 game runs the matching cheat, with its "Cheat activated" text and cheat stat, as when its button code is
// entered on the pad.
//
// How the PS2 game checks cheats (SLUS-20946 v3.00, gp 0x66B870; research notes 12-16):
//   CCheat::DoCheats 0x59D6D0 runs once per CGame::Process after CPad::UpdatePads (not while paused). For each of
//   12 buttons of pad 0 (CPad 0x7016C0) it tests "down now" (NewState field != 0) and "up last frame" (OldState =
//   NewState + 0x28) and on that edge calls AddToCheatString 0x59DA30(char). That shifts the char into the cheat
//   string 0x88E2E0 ([0] newest, at most 12) and compares a CRC32 without final xor (JAMCRC) of the newest 12..6
//   chars with the hash table 0x64ADC0 (92 entries). On a match it runs the cheat and empties the string.
//   AddToCheatString ignores presses during cutscenes (byte 0x66C7F8).
// What this does: the runtime queues typed letters (ps2x::input::popTypedLetter). This wraps DoCheats; when the
//   typed letters end with a word of gta_sa_cheats_table.inc, it writes the code's first presses into the cheat
//   string (newest first) and lets DoCheats see only the code's last button going down, for this one call. Then
//   it puts the pad state back, so gameplay does not see any of it. The game's own code does the rest.
// Safety: at the first call every row is checked against the game's hash table; a row that does not match (other
//   game version) is switched off. PS2X_GTA_TYPED_CHEATS=0 turns the whole feature off.
#include "runtime/ee_checkpoint_hold.h"
#include "runtime/input_manager.h"
#include <chrono>
#include <cstring>

namespace gta_sa_cheats
{
namespace detail
{
    // Button bits as in the cheat table (DualShock 2 report word, active high).
    enum : uint16_t
    {
        SELECT = 0x0001, L3 = 0x0002, R3 = 0x0004, START = 0x0008, UP = 0x0010, RIGHT = 0x0020, DOWN = 0x0040,
        LEFT = 0x0080, L2 = 0x0100, R2 = 0x0200, L1 = 0x0400, R1 = 0x0800, TRIANGLE = 0x1000, CIRCLE = 0x2000,
        CROSS = 0x4000, SQUARE = 0x8000
    };
#include "gta_sa_cheats_table.inc"

    constexpr uint32_t kDoCheats = 0x59D6D0u;
    constexpr uint32_t kCheatString = 0x88E2E0u;
    constexpr uint32_t kCheatHashes = 0x64ADC0u;
    constexpr uint32_t kCheatCount = 92u;
    constexpr uint32_t kPad0 = 0x7016C0u;
    constexpr uint32_t kOldState = 0x28u;
    constexpr uint32_t kCutscene = 0x66C7F8u;
    constexpr size_t kRows = sizeof(kPcCheatWords) / sizeof(kPcCheatWords[0]);

    // The 12 buttons DoCheats reads: NewState field offset and the char it adds.
    struct Button
    {
        uint16_t bit;
        uint8_t field;
        char ch;
    };
    constexpr Button kButtons[12] = {
        {TRIANGLE, 0x1E, 'T'}, {CIRCLE, 0x22, 'C'}, {CROSS, 0x20, 'X'}, {SQUARE, 0x1C, 'S'},
        {UP, 0x10, 'U'},       {DOWN, 0x12, 'D'},   {LEFT, 0x14, 'L'},  {RIGHT, 0x16, 'R'},
        {L1, 0x08, '1'},       {L2, 0x0A, '2'},     {R1, 0x0C, '3'},    {R2, 0x0E, '4'}};

    inline const Button *buttonOf(uint16_t bit)
    {
        for (const Button &b : kButtons)
            if (b.bit == bit)
                return &b;
        return nullptr;
    }
    inline uint8_t *ram(uint8_t *m, uint32_t a) { return m + (a & 0x01FFFFFFu); }
    inline uint32_t rd32(uint8_t *m, uint32_t a)
    {
        uint32_t v;
        std::memcpy(&v, ram(m, a), 4);
        return v;
    }

    // The game's key: JAMCRC (CRC32 init ~0, reflected 0xEDB88320, no final xor) of the presses, newest first.
    inline uint32_t sequenceKey(const PcCheatWord &w)
    {
        uint32_t crc = 0xFFFFFFFFu;
        for (int k = static_cast<int>(w.len) - 1; k >= 0; --k)
        {
            const Button *b = buttonOf(w.buttons[k]);
            crc ^= static_cast<uint8_t>(b != nullptr ? b->ch : 0);
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        return crc;
    }

    PS2Runtime::RecompiledFunction s_orig = nullptr;
    bool s_checked = false;
    bool s_rowOk[kRows] = {};
    char s_typed[32] = {}; // newest letter last, NUL-terminated
    size_t s_typedLen = 0;
    int s_pending = -1;    // row waiting to be run (cutscene)
    int s_handedOver = -1; // row given to the game in the last call; logged by the next one

    // Puts the pad state back, also when the cheat waits for the disc (that leaves by a C++ exception).
    struct PadRestore
    {
        uint8_t *pad;
        uint8_t saved[0x28 * 2];
        explicit PadRestore(uint8_t *p) : pad(p) { std::memcpy(saved, pad, sizeof(saved)); }
        ~PadRestore() { std::memcpy(pad, saved, sizeof(saved)); }
        PadRestore(const PadRestore &) = delete;
        PadRestore &operator=(const PadRestore &) = delete;
    };
    std::chrono::steady_clock::time_point s_lastCall{};

    inline void checkRows(uint8_t *rdram)
    {
        s_checked = true;
        size_t ok = 0;
        for (size_t r = 0; r < kRows; ++r)
        {
            const PcCheatWord &w = kPcCheatWords[r];
            bool good = w.index < kCheatCount && w.len >= 6 && w.len <= 12;
            for (uint8_t k = 0; good && k < w.len; ++k)
                good = buttonOf(w.buttons[k]) != nullptr;
            s_rowOk[r] = good && sequenceKey(w) == rd32(rdram, kCheatHashes + 4u * w.index);
            ok += s_rowOk[r] ? 1u : 0u;
        }
        std::cerr << "[gta_sa:cheats] typed cheats: " << ok << "/" << kRows << " words match this game's cheat table"
                  << std::endl;
    }

    // Adds one typed letter; returns the row whose word the typed letters now end with, or -1.
    inline int addLetter(char c)
    {
        if (s_typedLen + 1 >= sizeof(s_typed))
        {
            std::memmove(s_typed, s_typed + 1, s_typedLen); // drop the oldest letter (and move the NUL)
            --s_typedLen;
        }
        s_typed[s_typedLen++] = c;
        s_typed[s_typedLen] = '\0';
        for (size_t r = 0; r < kRows; ++r)
        {
            if (!s_rowOk[r])
                continue;
            const size_t n = std::strlen(kPcCheatWords[r].word);
            if (n <= s_typedLen && std::memcmp(s_typed + s_typedLen - n, kPcCheatWords[r].word, n) == 0)
                return static_cast<int>(r);
        }
        return -1;
    }

    // Runs row r through the game's own cheat check (see the top of this file).
    inline void runCheat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const PcCheatWord &w)
    {
        uint8_t *str = ram(rdram, kCheatString);
        for (uint8_t k = 0; k + 1 < w.len; ++k) // all presses but the last, newest first
            str[k] = static_cast<uint8_t>(buttonOf(w.buttons[w.len - 2 - k])->ch);
        str[w.len - 1] = 0;

        // This call only: the code's last button goes down, every other cheat button reads as up.
        uint8_t *pad = ram(rdram, kPad0);
        const PadRestore restore(pad);
        const Button *last = buttonOf(w.buttons[w.len - 1]);
        const int16_t down = 0xFF, up = 0;
        for (const Button &b : kButtons)
        {
            std::memcpy(pad + b.field, (&b == last) ? &down : &up, 2);
            std::memcpy(pad + kOldState + b.field, &up, 2);
        }
        const ps2x_checkpoint::Hold hold; // the game must test the last button before we go
        s_orig(rdram, ctx, runtime);
    }

    void doCheatsWrap(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!s_checked)
            checkRows(rdram);

        // DoCheats does not run in menus, pauses or loading. The PC version ignores typing there too, so letters
        // typed while it was not running (gap over half a second) are dropped.
        const auto now = std::chrono::steady_clock::now();
        if (now - s_lastCall > std::chrono::milliseconds(500))
        {
            while (ps2x::input::popTypedLetter() != 0)
            {
            }
            s_typedLen = 0;
            s_typed[0] = '\0';
        }
        s_lastCall = now;
        if (s_handedOver >= 0)
        {
            // Only now is the last call surely over: a cheat that loads a model waits for the disc.
            const PcCheatWord &w = kPcCheatWords[s_handedOver];
            s_handedOver = -1;
            std::cerr << "[gta_sa:cheats] " << w.word << " -> cheat " << static_cast<int>(w.index) << std::endl;
        }
        for (char c = ps2x::input::popTypedLetter(); c != 0; c = ps2x::input::popTypedLetter())
        {
            const int row = addLetter(c);
            if (row >= 0)
            {
                s_pending = row;
                s_typedLen = 0;
                s_typed[0] = '\0';
            }
        }

        if (s_pending >= 0 && ram(rdram, kCutscene)[0] == 0)
        {
            s_handedOver = s_pending;
            s_pending = -1;
            runCheat(rdram, ctx, runtime, kPcCheatWords[s_handedOver]);
            return;
        }
        s_orig(rdram, ctx, runtime);
    }
} // namespace detail

inline void apply(PS2Runtime &runtime)
{
    const char *env = std::getenv("PS2X_GTA_TYPED_CHEATS");
    if (env != nullptr && env[0] == '0')
    {
        std::cerr << "[gta_sa:cheats] typed cheats off (PS2X_GTA_TYPED_CHEATS=0)" << std::endl;
        return;
    }
    detail::s_orig = runtime.lookupFunction(detail::kDoCheats);
    const bool ok = detail::s_orig != nullptr && runtime.replaceFunction(detail::kDoCheats, &detail::doCheatsWrap);
    std::cerr << "[gta_sa:cheats] " << (ok ? "typed cheats on (CCheat::DoCheats 0x59D6D0)" : "FAILED to hook CCheat::DoCheats 0x59D6D0")
              << std::endl;
}
} // namespace gta_sa_cheats
