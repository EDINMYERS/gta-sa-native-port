// Unit tests for the GTA SA PC-default keyboard/mouse -> PS2 pad mapping (runtime/pc_keymap.h).
// Usage: ps2_pc_keymap_tests [test_name]   (no argument runs all)

#include "runtime/pc_keymap.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace ps2x::input;
using namespace ps2x::input::pckeys;

namespace
{
    int g_failures = 0;

    void expectEq(long long actual, long long expected, const char *what, int line)
    {
        if (actual != expected)
        {
            std::printf("  FAIL line %d: %s (got 0x%llx, expected 0x%llx)\n", line, what, actual, expected);
            ++g_failures;
        }
    }
#define EXPECT_EQ(a, b) expectEq(static_cast<long long>(a), static_cast<long long>(b), #a " == " #b, __LINE__)

    KeyState keys(std::initializer_list<Key> ks)
    {
        KeyState s;
        for (Key k : ks)
            s.set(k);
        return s;
    }

    VirtualPad once(std::initializer_list<Key> ks, GameContext ctx, bool zoom = false, int wheel = 0)
    {
        Mapper m;
        return m.map(keys(ks), ctx, zoom, wheel);
    }

    void onfoot_buttons()
    {
        const GameContext c = GameContext::OnFoot;
        EXPECT_EQ(once({Space}, c).pressed, btn::Cross);        // sprint
        EXPECT_EQ(once({LShift}, c).pressed, btn::Square);      // jump
        EXPECT_EQ(once({RCtrl}, c).pressed, btn::Square);       // jump [extra]
        EXPECT_EQ(once({F}, c).pressed, btn::Triangle);         // enter vehicle
        EXPECT_EQ(once({Enter}, c).pressed, btn::Triangle);
        EXPECT_EQ(once({MouseLeft}, c).pressed, btn::Circle);   // fire
        EXPECT_EQ(once({LCtrl}, c).pressed, btn::Circle);
        EXPECT_EQ(once({Kp0}, c).pressed, btn::Circle);
        EXPECT_EQ(once({MouseRight}, c).pressed, btn::R1);      // target
        EXPECT_EQ(once({CapsLock}, c).pressed, btn::R1);
        EXPECT_EQ(once({Delete}, c).pressed, btn::R1);
        EXPECT_EQ(once({Q}, c).pressed, btn::L2);               // weapon left
        EXPECT_EQ(once({E}, c).pressed, btn::R2);               // weapon right
        EXPECT_EQ(once({C}, c).pressed, btn::L3);               // crouch
        EXPECT_EQ(once({Tab}, c).pressed, btn::L1);             // action / phone
        EXPECT_EQ(once({MouseMiddle}, c).pressed, btn::R3);     // look behind
        EXPECT_EQ(once({Kp1}, c).pressed, btn::R3);
        EXPECT_EQ(once({V}, c).pressed, btn::Select);           // camera
        EXPECT_EQ(once({Y}, c).pressed, btn::Right);            // conversation yes
        EXPECT_EQ(once({N}, c).pressed, btn::Left);
        EXPECT_EQ(once({G}, c).pressed, btn::Up);               // group
        EXPECT_EQ(once({H}, c).pressed, btn::Down);
        EXPECT_EQ(once({Esc}, c).pressed, btn::Start);
        EXPECT_EQ(once({PageUp}, c).pressed, btn::Square);      // sniper zoom in
        EXPECT_EQ(once({PageDown}, c).pressed, btn::Cross);     // sniper zoom out
    }

    void onfoot_sticks()
    {
        const GameContext c = GameContext::OnFoot;
        VirtualPad p = once({W}, c);
        EXPECT_EQ(p.ly, 0x00);
        EXPECT_EQ(p.lx, 0x80);
        EXPECT_EQ(p.pressed, 0);
        EXPECT_EQ(once({Up}, c).ly, 0x00);
        EXPECT_EQ(once({S}, c).ly, 0xFF);
        EXPECT_EQ(once({A}, c).lx, 0x00);
        EXPECT_EQ(once({D}, c).lx, 0xFF);
        EXPECT_EQ(once({A, D}, c).lx, 0x80);                   // opposite keys cancel
        EXPECT_EQ(once({Kp4}, c).rx, 0x00);                    // 1st-person look
        EXPECT_EQ(once({Kp6}, c).rx, 0xFF);
        EXPECT_EQ(once({Kp2}, c).ry, 0x00);                    // LOOK_UP is Num 2 on PC
        EXPECT_EQ(once({Kp8}, c).ry, 0xFF);
    }

    void walk_modifier()
    {
        VirtualPad p = once({W, LAlt}, GameContext::OnFoot);
        EXPECT_EQ(p.ly, 0x80 - 40);
        EXPECT_EQ(p.pressed, 0);
        p = once({D, LAlt}, GameContext::OnFoot);
        EXPECT_EQ(p.lx, 0x80 + 40 - 1);
        p = once({A, LAlt}, GameContext::Vehicle);            // in a vehicle Left Alt is fire, not walk
        EXPECT_EQ(p.lx, 0x00);
        EXPECT_EQ(p.pressed, btn::Circle);
    }

    void vehicle_buttons()
    {
        const GameContext c = GameContext::Vehicle;
        VirtualPad p = once({W}, c);
        EXPECT_EQ(p.pressed, btn::Cross);                      // accelerate, not the stick
        EXPECT_EQ(p.ly, 0x80);
        EXPECT_EQ(once({S}, c).pressed, btn::Square);          // brake / reverse
        EXPECT_EQ(once({A}, c).lx, 0x00);
        EXPECT_EQ(once({Left}, c).lx, 0x00);
        EXPECT_EQ(once({Up}, c).ly, 0x00);                     // steer up (lean / pitch)
        EXPECT_EQ(once({Space}, c).pressed, btn::R1);          // handbrake
        EXPECT_EQ(once({RCtrl}, c).pressed, btn::R1 | btn::Circle); // PC binds RCtrl to both
        EXPECT_EQ(once({MouseLeft}, c).pressed, btn::Circle);
        EXPECT_EQ(once({LCtrl}, c).pressed, btn::L1);          // secondary fire
        EXPECT_EQ(once({CapsLock}, c).pressed, btn::L3);       // horn
        EXPECT_EQ(once({H}, c).pressed, btn::L3);
        EXPECT_EQ(once({Q}, c).pressed, btn::L2);              // look left
        EXPECT_EQ(once({E}, c).pressed, btn::R2);
        EXPECT_EQ(once({MouseMiddle}, c).pressed, btn::L2 | btn::R2); // look behind
        EXPECT_EQ(once({Insert}, c).pressed, btn::Up);         // radio up
        EXPECT_EQ(once({Num4Row}, c).pressed, btn::Up);
        EXPECT_EQ(once({R}, c).pressed, btn::Down);            // radio down
        EXPECT_EQ(once({Num2Row}, c).pressed, btn::R3);        // sub-missions
        EXPECT_EQ(once({KpAdd}, c).pressed, btn::R3);
        EXPECT_EQ(once({F}, c).pressed, btn::Triangle);        // exit
        EXPECT_EQ(once({MouseRight}, c).pressed, 0);           // mouse look: no button
        EXPECT_EQ(once({G}, c).pressed, 0);                    // group control: on foot only
        EXPECT_EQ(once({Tab}, c).pressed, 0);
        p = once({Delete}, c);                                 // radio down + turret down
        EXPECT_EQ(p.pressed, btn::Down);
        EXPECT_EQ(p.ry, 0xFF);
    }

    void vehicle_turret_and_extras()
    {
        const GameContext c = GameContext::Vehicle;
        EXPECT_EQ(once({Y}, c).pressed, btn::Right);           // conversation yes
        EXPECT_EQ(once({N}, c).pressed, btn::Left);            // conversation no
        EXPECT_EQ(once({V}, c).pressed, btn::Select);          // camera view
        EXPECT_EQ(once({Home}, c).pressed, btn::Select);       // camera view [extra]
        EXPECT_EQ(once({Num2Row}, c).pressed, btn::R3);        // sub-missions
        EXPECT_EQ(once({KpAdd}, c).pressed, btn::R3);          // sub-missions [extra]
        EXPECT_EQ(once({Insert}, c).pressed, btn::Up);         // radio up
        EXPECT_EQ(once({Num4Row}, c).pressed, btn::Up);        // radio up [extra]
        EXPECT_EQ(once({Delete}, c).pressed, btn::Down);       // radio down
        EXPECT_EQ(once({R}, c).pressed, btn::Down);            // radio down [extra]
        EXPECT_EQ(once({Enter}, c).pressed, btn::Triangle);    // exit vehicle
        EXPECT_EQ(once({F}, c).pressed, btn::Triangle);        // exit vehicle [extra]
        EXPECT_EQ(once({Kp4}, c).pressed, 0);                  // turret left: stick only
        EXPECT_EQ(once({Kp6}, c).pressed, 0);                  // turret right: stick only
        EXPECT_EQ(once({Kp2}, c).pressed, 0);                  // turret up: stick only
        EXPECT_EQ(once({Kp8}, c).pressed, 0);                  // turret down: stick only
    }

    void menu_keys()
    {
        const GameContext c = GameContext::Menu;
        EXPECT_EQ(once({Up}, c).pressed, btn::Up);
        EXPECT_EQ(once({Up}, c).ly, 0x80);
        EXPECT_EQ(once({Right}, c).pressed, btn::Right);
        EXPECT_EQ(once({Enter}, c).pressed, btn::Cross);
        EXPECT_EQ(once({Backspace}, c).pressed, btn::Triangle);
        EXPECT_EQ(once({Esc}, c).pressed, btn::Start);
        EXPECT_EQ(once({Space}, c).pressed, btn::Cross);        // select / skip a boot movie
        EXPECT_EQ(once({W, MouseLeft}, c).pressed, 0);
    }

    void unknown_is_onfoot()
    {
        EXPECT_EQ(once({LShift}, GameContext::Unknown).pressed, btn::Square);
        EXPECT_EQ(once({W, LAlt}, GameContext::Unknown).ly, 0x80 - 40);
    }

    // Wheel notch: held for 2 reads, released for 2, then idle.
    void wheel_pulse_onfoot()
    {
        Mapper m;
        const KeyState none;
        EXPECT_EQ(m.map(none, GameContext::OnFoot, false, 1).pressed, btn::L2);
        EXPECT_EQ(m.map(none, GameContext::OnFoot, false, 0).pressed, btn::L2);
        EXPECT_EQ(m.map(none, GameContext::OnFoot, false, 0).pressed, 0);
        EXPECT_EQ(m.map(none, GameContext::OnFoot, false, 0).pressed, 0);
        EXPECT_EQ(m.map(none, GameContext::OnFoot, false, 0).pressed, 0);
        // two notches down: R2 twice with a gap between
        const uint16_t expect[] = {btn::R2, btn::R2, 0, 0, btn::R2, btn::R2, 0, 0, 0};
        for (int i = 0; i < 9; ++i)
            EXPECT_EQ(m.map(none, GameContext::OnFoot, false, i == 0 ? -2 : 0).pressed, expect[i]);
    }

    void wheel_zoom_and_vehicle()
    {
        Mapper m;
        // aiming (RMB) with a sniper/camera: wheel up zooms in (Square), on top of R1
        EXPECT_EQ(m.map(keys({MouseRight}), GameContext::OnFoot, true, 1).pressed, btn::R1 | btn::Square);
        m.reset();
        EXPECT_EQ(m.map(keys({MouseRight}), GameContext::OnFoot, true, -1).pressed, btn::R1 | btn::Cross);
        m.reset();
        // aiming without a zoom weapon: weapon/target cycle
        EXPECT_EQ(m.map(keys({MouseRight}), GameContext::OnFoot, false, 1).pressed, btn::R1 | btn::L2);
        m.reset();
        // not aiming with a sniper: weapon cycle
        EXPECT_EQ(m.map(KeyState{}, GameContext::OnFoot, true, -1).pressed, btn::R2);
        m.reset();
        EXPECT_EQ(m.map(KeyState{}, GameContext::Vehicle, false, 1).pressed, btn::Up);   // radio up
        m.reset();
        EXPECT_EQ(m.map(KeyState{}, GameContext::Vehicle, false, -1).pressed, btn::Down); // radio down
    }

    void wheel_queue_cap()
    {
        Mapper m;
        int pulses = 0;
        bool prev = false;
        for (int i = 0; i < 64; ++i)
        {
            const bool on = (m.map(KeyState{}, GameContext::Vehicle, false, i == 0 ? 50 : 0).pressed & btn::Up) != 0;
            if (on && !prev)
                ++pulses;
            prev = on;
        }
        EXPECT_EQ(pulses, 4);
    }

    void tables_sane()
    {
        for (GameContext c : {GameContext::OnFoot, GameContext::Vehicle, GameContext::Menu})
        {
            int n = 0;
            const Binding *t = table(c, n);
            EXPECT_EQ(n > 0, 1);
            for (int i = 0; i < n; ++i)
            {
                EXPECT_EQ(t[i].key < Count, 1);
                EXPECT_EQ(t[i].buttons != 0 || t[i].stick != NoStick, 1);
            }
        }
    }

    struct Test
    {
        const char *name;
        void (*fn)();
    };

    const Test kTests[] = {
        {"onfoot_buttons", onfoot_buttons}, {"onfoot_sticks", onfoot_sticks}, {"walk_modifier", walk_modifier},
        {"vehicle_buttons", vehicle_buttons}, {"vehicle_turret_and_extras", vehicle_turret_and_extras}, {"menu_keys", menu_keys}, {"unknown_is_onfoot", unknown_is_onfoot},
        {"wheel_pulse_onfoot", wheel_pulse_onfoot}, {"wheel_zoom_and_vehicle", wheel_zoom_and_vehicle},
        {"wheel_queue_cap", wheel_queue_cap}, {"tables_sane", tables_sane},
    };
}

int main(int argc, char **argv)
{
    int ran = 0;
    for (const Test &t : kTests)
    {
        if (argc > 1 && std::strcmp(argv[1], t.name) != 0)
            continue;
        const int before = g_failures;
        t.fn();
        std::printf("%s %s\n", g_failures == before ? "PASS" : "FAIL", t.name);
        ++ran;
    }
    if (ran == 0)
    {
        std::printf("unknown test %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    return g_failures == 0 ? 0 : 1;
}
