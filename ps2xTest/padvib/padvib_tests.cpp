// Unit tests for libpad actuator decoding (scePadSetActAlign / scePadSetActDirect -> DualShock 2 motors).
// Usage: ps2_padvib_tests [test_name]   (no argument runs all)

#include "PadActuator.h"

#include <cstdio>
#include <cstring>

using namespace ps2x::padact;

namespace
{
    int g_failures = 0;

    void expectEq(int actual, int expected, const char *what, int line)
    {
        if (actual != expected)
        {
            std::printf("  FAIL line %d: %s (got %d, expected %d)\n", line, what, actual, expected);
            ++g_failures;
        }
    }
#define EXPECT_EQ(a, b) expectEq(static_cast<int>(a), static_cast<int>(b), #a " == " #b, __LINE__)

    Align makeAlign(uint8_t a0, uint8_t a1, uint8_t a2 = kActNone, uint8_t a3 = kActNone,
                    uint8_t a4 = kActNone, uint8_t a5 = kActNone)
    {
        Align a;
        const uint8_t m[kActBytes] = {a0, a1, a2, a3, a4, a5};
        std::memcpy(a.map, m, kActBytes);
        return a;
    }

    void default_align()
    {
        const uint8_t data[kActBytes] = {1, 0xC0, 0, 0, 0, 0};
        const Motors m = decode(Align{}, data);
        EXPECT_EQ(m.small, 1);
        EXPECT_EQ(m.large, 0xC0);
    }

    void custom_align()
    {
        // Large in byte 0, small in byte 3.
        const Align a = makeAlign(kActLarge, kActNone, kActNone, kActSmall);
        const uint8_t data[kActBytes] = {0x90, 0xFF, 0xFF, 0x01, 0, 0};
        const Motors m = decode(a, data);
        EXPECT_EQ(m.small, 1);
        EXPECT_EQ(m.large, 0x90);
    }

    void zeros_stop()
    {
        const uint8_t data[kActBytes] = {0, 0, 0, 0, 0, 0};
        const Motors m = decode(Align{}, data);
        EXPECT_EQ(m.small, 0);
        EXPECT_EQ(m.large, 0);
    }

    void small_binary()
    {
        for (int v = 0; v < 256; ++v)
        {
            const uint8_t data[kActBytes] = {static_cast<uint8_t>(v), 0, 0, 0, 0, 0};
            EXPECT_EQ(decode(Align{}, data).small, v ? 1 : 0);
        }
    }

    void large_threshold()
    {
        const uint8_t below[kActBytes] = {0, 0x3F, 0, 0, 0, 0};
        const uint8_t at[kActBytes] = {0, 0x40, 0, 0, 0, 0};
        EXPECT_EQ(decode(Align{}, below).large, 0);
        EXPECT_EQ(decode(Align{}, at).large, 0x40);
    }

    void none_bytes_ignored()
    {
        // Nothing aligned: no motor runs whatever the data says.
        const Align a = makeAlign(kActNone, kActNone);
        const uint8_t data[kActBytes] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        const Motors m = decode(a, data);
        EXPECT_EQ(m.small, 0);
        EXPECT_EQ(m.large, 0);
    }

    void large_passthrough()
    {
        for (int v = kLargeMotorMin; v < 256; ++v)
        {
            const uint8_t data[kActBytes] = {0, static_cast<uint8_t>(v), 0, 0, 0, 0};
            EXPECT_EQ(decode(Align{}, data).large, v);
        }
    }

    struct TestCase
    {
        const char *name;
        void (*fn)();
    };

    const TestCase kTests[] = {
        {"default_align", default_align},
        {"custom_align", custom_align},
        {"zeros_stop", zeros_stop},
        {"small_binary", small_binary},
        {"large_threshold", large_threshold},
        {"none_bytes_ignored", none_bytes_ignored},
        {"large_passthrough", large_passthrough},
    };
}

int main(int argc, char **argv)
{
    int ran = 0;
    for (const TestCase &tc : kTests)
    {
        if (argc > 1 && std::strcmp(argv[1], tc.name) != 0)
            continue;
        std::printf("[ RUN ] %s\n", tc.name);
        tc.fn();
        ++ran;
    }
    if (ran == 0)
    {
        std::printf("unknown test: %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    std::printf("%s (%d test(s))\n", g_failures ? "FAILED" : "PASSED", ran);
    return g_failures ? 1 : 0;
}
