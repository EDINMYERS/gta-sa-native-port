// Unit tests for the raylib-free core of ps2xRuntime's input manager (merge + active-device tracking).
// Usage: ps2_input_manager_tests [test_name]   (no argument runs all)

#include "runtime/input_manager.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace ps2x::input;

namespace
{
    int g_failures = 0;

    template <typename A, typename B>
    void expectEq(const A &actual, const B &expected, const char *what, int line)
    {
        if (!(actual == expected))
        {
            std::printf("  FAIL line %d: %s (got %lld, expected %lld)\n", line, what,
                        static_cast<long long>(actual), static_cast<long long>(expected));
            ++g_failures;
        }
    }
#define EXPECT_EQ(a, b) expectEq((a), (b), #a " == " #b, __LINE__)

    VirtualPad pad(uint16_t pressed, uint8_t lx = 0x80, uint8_t ly = 0x80, uint8_t rx = 0x80, uint8_t ry = 0x80)
    {
        VirtualPad p;
        p.pressed = pressed;
        p.lx = lx;
        p.ly = ly;
        p.rx = rx;
        p.ry = ry;
        return p;
    }

    void merge_buttons_or()
    {
        const VirtualPad m = merge(pad(btn::Cross | btn::Up), pad(btn::Circle));
        EXPECT_EQ(m.pressed, static_cast<uint16_t>(btn::Cross | btn::Up | btn::Circle));
        EXPECT_EQ(merge(pad(0), pad(0)).pressed, 0);
    }

    void merge_axis_larger_magnitude()
    {
        // Keyboard full left beats a slightly pushed pad; pad wins once the key is released.
        EXPECT_EQ(mergeAxis(0x90, 0x00), 0x00);
        EXPECT_EQ(mergeAxis(0x90, 0x80), 0x90);
        EXPECT_EQ(mergeAxis(0x80, 0xFF), 0xFF);
        EXPECT_EQ(mergeAxis(0x20, 0xC0), 0x20); // |-96| > |+64|
        EXPECT_EQ(mergeAxis(0x40, 0xC0), 0x40); // tie keeps the first (pad)
        const VirtualPad m = merge(pad(0, 0x10, 0x80, 0x85, 0x80), pad(0, 0xFF, 0x00, 0x80, 0x80));
        EXPECT_EQ(m.lx, 0xFF); // |+127| beats |-112|
        EXPECT_EQ(m.ly, 0x00);
        EXPECT_EQ(m.rx, 0x85);
        EXPECT_EQ(m.ry, 0x80);
    }

    void merge_raw_passthrough()
    {
        // No deadzone or curve: every raw pad byte survives a merge with an idle second device.
        for (int v = 0; v < 256; ++v)
        {
            const VirtualPad m = merge(pad(0, static_cast<uint8_t>(v), static_cast<uint8_t>(255 - v)), pad(0));
            EXPECT_EQ(m.lx, v);
            EXPECT_EQ(m.ly, 255 - v);
        }
    }

    void pad_significance()
    {
        EXPECT_EQ(padIsSignificant(pad(0), 40), false);
        EXPECT_EQ(padIsSignificant(pad(btn::Select), 40), true);
        EXPECT_EQ(padIsSignificant(pad(0, 0x80 + 20), 40), false); // drift
        EXPECT_EQ(padIsSignificant(pad(0, 0x80 - 39), 40), false);
        EXPECT_EQ(padIsSignificant(pad(0, 0x80, 0x80, 0x80 + 40), 40), true);
        EXPECT_EQ(padIsSignificant(pad(0, 0x80, 0x80 - 40), 40), true);
    }

    void mouse_to_stick()
    {
        EXPECT_EQ(mouseToStick(0.0f, 1.0f / 60.0f, 3.0f), 0x80);
        EXPECT_EQ(mouseToStick(10.0f, 0.0f, 3.0f), 0x80);
        EXPECT_EQ(mouseToStick(10.0f, 1.0f / 60.0f, 3.0f), 128 + 30);
        EXPECT_EQ(mouseToStick(-10.0f, 1.0f / 60.0f, 3.0f), 128 - 30);
        // Same speed at 30 Hz polling: twice the pixels over twice the time gives the same deflection.
        EXPECT_EQ(mouseToStick(20.0f, 2.0f / 60.0f, 3.0f), 128 + 30);
        EXPECT_EQ(mouseToStick(1000.0f, 1.0f / 60.0f, 3.0f), 255);
        EXPECT_EQ(mouseToStick(-1000.0f, 1.0f / 60.0f, 3.0f), 0);
    }

    void mouse_look()
    {
        MouseLook look;
        float dx = 9.0f, dy = 9.0f;
        EXPECT_EQ(look.active(1000), false);

        // Motion from before the camera ran is dropped.
        look.add(50.0f, 50.0f);
        EXPECT_EQ(look.take(1000, dx, dy), false);
        EXPECT_EQ(dx, 0.0f);
        EXPECT_EQ(dy, 0.0f);
        EXPECT_EQ(look.active(1000), true);

        // All host frames since the last take, once, with no maximum.
        look.add(300.0f, -5.0f);
        look.add(400.0f, -5.0f);
        EXPECT_EQ(look.take(1033, dx, dy), true);
        EXPECT_EQ(dx, 700.0f);
        EXPECT_EQ(dy, -10.0f);
        EXPECT_EQ(look.take(1033, dx, dy), false);
        EXPECT_EQ(dx, 0.0f);

        // The camera stopped (menu): the stick path takes over, and the motion made meanwhile is dropped.
        look.add(80.0f, 0.0f);
        EXPECT_EQ(look.active(1033 + MouseLook::kIdleMs), false);
        EXPECT_EQ(look.take(1033 + MouseLook::kIdleMs, dx, dy), false);
        look.add(3.0f, 0.0f);
        look.reset();
        EXPECT_EQ(look.take(1300, dx, dy), false);
    }

    void mouse_accumulator()
    {
        Config cfg;
        cfg.mouseSensitivity = 3.0f;
        MouseAccumulator acc;
        uint8_t rx = 0, ry = 0;
        float moved = 0.0f;

        acc.add(5.0f, -5.0f, 1.0f / 60.0f);
        acc.add(5.0f, -5.0f, 1.0f / 60.0f);
        acc.consume(cfg, rx, ry, moved);
        EXPECT_EQ(rx, 128 + 15);
        EXPECT_EQ(ry, 128 - 15);
        EXPECT_EQ(moved > 14.0f && moved < 14.2f, true);

        // Game polls again before the next host frame: repeat the last value, report no new movement.
        acc.consume(cfg, rx, ry, moved);
        EXPECT_EQ(rx, 128 + 15);
        EXPECT_EQ(moved, 0.0f);

        // Mouse stopped: a host frame with no motion recentres.
        acc.add(0.0f, 0.0f, 1.0f / 60.0f);
        acc.consume(cfg, rx, ry, moved);
        EXPECT_EQ(rx, 0x80);
        EXPECT_EQ(ry, 0x80);

        cfg.mouseInvertY = true;
        acc.add(0.0f, -10.0f, 1.0f / 60.0f);
        acc.consume(cfg, rx, ry, moved);
        EXPECT_EQ(ry, 128 + 30);

        acc.reset();
        acc.consume(cfg, rx, ry, moved);
        EXPECT_EQ(rx, 0x80);
    }

    void tracker_switch()
    {
        ActiveDeviceTracker t(Device::KeyboardMouse, 150);
        // Pad never used before: first pad press switches immediately.
        EXPECT_EQ(t.update(1000, true, false) == Device::Pad, true);
        // Quiet frames keep the current device.
        EXPECT_EQ(t.update(1100, false, false) == Device::Pad, true);
        // Keyboard used 200 ms after the last pad input: switch.
        EXPECT_EQ(t.update(1200, false, true) == Device::KeyboardMouse, true);
        // And back to pad after the keyboard has been quiet long enough.
        EXPECT_EQ(t.update(1400, true, false) == Device::Pad, true);
    }

    void tracker_hysteresis()
    {
        ActiveDeviceTracker t(Device::Pad, 150);
        t.update(1000, true, false);
        // Mouse nudged 50 ms after the pad was last used: no switch yet.
        EXPECT_EQ(t.update(1050, false, true) == Device::Pad, true);
        EXPECT_EQ(t.update(1149, false, true) == Device::Pad, true);
        // 150 ms after the last pad input the keyboard/mouse takes over.
        EXPECT_EQ(t.update(1150, false, true) == Device::KeyboardMouse, true);
    }

    void tracker_no_flap_when_both_active()
    {
        ActiveDeviceTracker t(Device::Pad, 150);
        // Both devices significant at once (e.g. stick held while typing): stay on the active one.
        for (uint64_t ms = 0; ms < 2000; ms += 16)
            EXPECT_EQ(t.update(ms, true, true) == Device::Pad, true);
        EXPECT_EQ(t.active() == Device::Pad, true);
    }

    void pad_selector_slots()
    {
        PadSelector s;
        const bool none[4] = {};
        const bool only1[4] = {false, true, false, false};
        const bool both[4] = {true, true, false, false};
        const bool sig0[4] = {true, false, false, false};
        const bool sig1[4] = {false, true, false, false};
        const bool sigBoth[4] = {true, true, false, false};
        EXPECT_EQ(s.update(none, none), 0);
        // Plugged in mid-game in the second slot: used at once, no button press needed.
        EXPECT_EQ(s.update(only1, none), 1);
        // An idle device in the first slot does not take the pad away.
        EXPECT_EQ(s.update(both, sig1), 1);
        EXPECT_EQ(s.update(both, none), 1);
        // The other controller is picked up: it takes over, and keeps the pad while idle.
        EXPECT_EQ(s.update(both, sig0), 0);
        EXPECT_EQ(s.update(both, none), 0);
        // The same press on both slots at once (a pad and its virtual copy): stay.
        EXPECT_EQ(s.update(both, sigBoth), 0);
        // Unplugged: fall back to the one still connected.
        EXPECT_EQ(s.update(only1, none), 1);
    }

    void pad_selector_stuck_device()
    {
        PadSelector s;
        const bool both[4] = {true, true, false, false};
        const bool stuck0[4] = {true, false, false, false};
        const bool stuck0real1[4] = {true, true, false, false};
        // Slot 0 has never been idle: it is ignored from the start and the real controller has the pad.
        EXPECT_EQ(s.update(both, stuck0), 1);
        EXPECT_EQ(s.usable(), true);
        EXPECT_EQ(s.update(both, stuck0real1), 1);
        EXPECT_EQ(s.update(both, stuck0), 1);
        EXPECT_EQ(s.update(both, stuck0real1), 1);
        // Only the stuck device left: it is not used (neutral pad, the keyboard stays the active device).
        const bool only0[4] = {true, false, false, false};
        s.update(only0, stuck0);
        EXPECT_EQ(s.usable(), false);
        // Once it goes quiet it is a normal controller.
        const bool none[4] = {};
        EXPECT_EQ(s.update(only0, none), 0);
        EXPECT_EQ(s.usable(), true);
    }

    void pad_selector_held_input_keeps_pad()
    {
        PadSelector s;
        const bool both[4] = {true, true, false, false};
        const bool none[4] = {};
        const bool sig1[4] = {false, true, false, false};
        const bool sigBoth[4] = {true, true, false, false};
        const bool sig0[4] = {true, false, false, false};
        EXPECT_EQ(s.update(both, none), 0);
        EXPECT_EQ(s.update(both, sig1), 1);
        // Slot 1 holds the accelerator; a bump on slot 0 does not take the pad.
        EXPECT_EQ(s.update(both, sigBoth), 1);
        EXPECT_EQ(s.update(both, sig1), 1);
        // Slot 1 released while slot 0 is still held: no new press, so slot 1 keeps it.
        EXPECT_EQ(s.update(both, sigBoth), 1);
        EXPECT_EQ(s.update(both, sig0), 1);
        // A fresh press on slot 0 while slot 1 is idle takes over.
        EXPECT_EQ(s.update(both, none), 1);
        EXPECT_EQ(s.update(both, sig0), 0);
    }

    void key_tap()
    {
        KeyTap key;
        // Held for 200 ms, the window thread one frame behind: one press, no second one after the release.
        int presses = 0;
        bool before = false;
        for (uint64_t ms = 1000; ms < 1400; ms += 16)
        {
            const bool now = key.read(ms < 1200, ms >= 1016 && ms < 1232, ms);
            presses += now && !before;
            before = now;
        }
        EXPECT_EQ(presses, 1);
        EXPECT_EQ(before, false);
        // Pressed and up again between two reads: still one press, for one read.
        EXPECT_EQ(key.read(false, true, 2000), true);
        EXPECT_EQ(key.read(false, true, 2016), false);
        EXPECT_EQ(key.read(false, true, 2032), false);
        // The next quick tap counts again, and a key held down always does.
        EXPECT_EQ(key.read(false, true, 2100), true);
        EXPECT_EQ(key.read(false, false, 2116), false);
        EXPECT_EQ(key.read(true, false, 2120), true);
    }

    struct TestCase
    {
        const char *name;
        void (*fn)();
    };

    void two_player_slots()
    {
        const bool none[4] = {}, third[4] = {false, false, true, false}, two[4] = {false, true, false, true}, all[4] = {true, true, true, true};
        EXPECT_EQ(splitControllers(none).first, -1);
        EXPECT_EQ(splitControllers(none).second, -1);
        EXPECT_EQ(splitControllers(third).first, -1); // player 1 keeps the keyboard and mouse
        EXPECT_EQ(splitControllers(third).second, 2);
        EXPECT_EQ(splitControllers(two).first, 1);
        EXPECT_EQ(splitControllers(two).second, 3);
        EXPECT_EQ(splitControllers(all).first, 0);
        EXPECT_EQ(splitControllers(all).second, 1);
    }

    // Two-player mode as ps2_pad.cpp drives it: a read of the four slots, then who has which controller.
    struct TwoPlayers
    {
        PadSelector pads;
        PlayerSplit split;

        // One character per slot: '-' nothing connected, 'o' idle, 'X' in use.
        PlayerSlots read(bool on, const char *slots)
        {
            bool connected[PadSelector::kSlots] = {}, significant[PadSelector::kSlots] = {};
            for (int i = 0; i < PadSelector::kSlots; ++i)
            {
                connected[i] = slots[i] != '-';
                significant[i] = slots[i] == 'X';
            }
            pads.update(connected, significant);
            return split.update(on, pads);
        }
    };
#define EXPECT_PLAYERS(slots, player1, player2) \
    do                                          \
    {                                           \
        const PlayerSlots got = (slots);        \
        EXPECT_EQ(got.first, player1);          \
        EXPECT_EQ(got.second, player2);         \
    } while (0)

    void two_player_second_controller_joins()
    {
        TwoPlayers t;
        EXPECT_PLAYERS(t.read(false, "o---"), -1, -1);
        EXPECT_PLAYERS(t.read(false, "X---"), -1, -1);
        EXPECT_PLAYERS(t.read(true, "o---"), -1, 0);
        // Another one is plugged in while playing: player 2 keeps the first, and it is player 1's from its first press on.
        EXPECT_PLAYERS(t.read(true, "Xo--"), -1, 0);
        EXPECT_PLAYERS(t.read(true, "XX--"), 1, 0);
        EXPECT_PLAYERS(t.read(true, "oo--"), 1, 0);
        // A third one has no player.
        EXPECT_PLAYERS(t.read(true, "ooo-"), 1, 0);
        EXPECT_PLAYERS(t.read(true, "ooX-"), 1, 0);
    }

    void two_player_controller_lost_and_back()
    {
        TwoPlayers t;
        t.read(false, "oo--");
        t.read(false, "XX--");
        EXPECT_PLAYERS(t.read(true, "oo--"), 0, 1);
        // Player 2's drops out: player 1 keeps the own one.
        EXPECT_PLAYERS(t.read(true, "o---"), 0, -1);
        EXPECT_PLAYERS(t.read(true, "X---"), 0, -1);
        // Back: player 2's again as soon as it has been idle, without a press.
        EXPECT_PLAYERS(t.read(true, "oX--"), 0, -1);
        EXPECT_PLAYERS(t.read(true, "oo--"), 0, 1);
        // The same for player 1's, and for both.
        EXPECT_PLAYERS(t.read(true, "-o--"), -1, 1);
        EXPECT_PLAYERS(t.read(true, "oo--"), 0, 1);
        EXPECT_PLAYERS(t.read(true, "----"), -1, -1);
        EXPECT_PLAYERS(t.read(true, "o---"), 0, -1);
        // Back in another slot: it takes the free place once used, and the old slot has lost it.
        EXPECT_PLAYERS(t.read(true, "o-o-"), 0, -1);
        EXPECT_PLAYERS(t.read(true, "o-X-"), 0, 2);
        EXPECT_PLAYERS(t.read(true, "ooo-"), 0, 2);
        EXPECT_PLAYERS(t.read(true, "oXo-"), 0, 2);
    }

    void two_player_idle_virtual_controller()
    {
        // A virtual controller lies idle in the first slot, the real one is in the second.
        TwoPlayers t;
        t.read(false, "oo--");
        t.read(false, "oX--");
        EXPECT_PLAYERS(t.read(true, "oo--"), -1, 1);
        EXPECT_PLAYERS(t.read(true, "oX--"), -1, 1);
        // The mode was on before anything was used: nobody's until the first press.
        TwoPlayers early;
        EXPECT_PLAYERS(early.read(true, "oo--"), -1, -1);
        EXPECT_PLAYERS(early.read(true, "oX--"), -1, 1);
        // The virtual one was the only one at first: it does not keep the place.
        TwoPlayers alone;
        EXPECT_PLAYERS(alone.read(true, "o---"), -1, 0);
        EXPECT_PLAYERS(alone.read(true, "oo--"), -1, -1);
        EXPECT_PLAYERS(alone.read(true, "oX--"), -1, 1);
        // One with a stuck button does not count at all.
        TwoPlayers stuck;
        EXPECT_PLAYERS(stuck.read(true, "Xo--"), -1, 1);
        EXPECT_PLAYERS(stuck.read(true, "XX--"), -1, 1);
    }

    void two_player_off_and_on()
    {
        TwoPlayers t;
        t.read(true, "oo--");
        EXPECT_PLAYERS(t.read(true, "Xo--"), -1, 0);
        EXPECT_PLAYERS(t.read(true, "oX--"), 1, 0);
        EXPECT_PLAYERS(t.read(false, "oo--"), -1, -1);
        // Shared out anew, now in the order of the slots: both have been used.
        EXPECT_PLAYERS(t.read(true, "oo--"), 0, 1);
    }

    const TestCase kTests[] = {
        {"two_player_slots", two_player_slots},
        {"two_player_second_controller_joins", two_player_second_controller_joins},
        {"two_player_controller_lost_and_back", two_player_controller_lost_and_back},
        {"two_player_idle_virtual_controller", two_player_idle_virtual_controller},
        {"two_player_off_and_on", two_player_off_and_on},
        {"merge_buttons_or", merge_buttons_or},
        {"merge_axis_larger_magnitude", merge_axis_larger_magnitude},
        {"merge_raw_passthrough", merge_raw_passthrough},
        {"pad_significance", pad_significance},
        {"mouse_to_stick", mouse_to_stick},
        {"mouse_accumulator", mouse_accumulator},
        {"mouse_look", mouse_look},
        {"key_tap", key_tap},
        {"tracker_switch", tracker_switch},
        {"tracker_hysteresis", tracker_hysteresis},
        {"tracker_no_flap_when_both_active", tracker_no_flap_when_both_active},
        {"pad_selector_slots", pad_selector_slots},
        {"pad_selector_stuck_device", pad_selector_stuck_device},
        {"pad_selector_held_input_keeps_pad", pad_selector_held_input_keeps_pad},
    };
}

int main(int argc, char **argv)
{
    int ran = 0;
    for (const TestCase &tc : kTests)
    {
        if (argc > 1 && std::strcmp(argv[1], tc.name) != 0)
            continue;
        const int before = g_failures;
        tc.fn();
        std::printf("[%s] %s\n", g_failures == before ? "PASS" : "FAIL", tc.name);
        ++ran;
    }
    if (ran == 0)
    {
        std::printf("unknown test: %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    return g_failures == 0 ? 0 : 1;
}
