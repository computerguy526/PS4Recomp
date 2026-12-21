// Host test of the end-of-pipe clock label rates (pkg/runtime/modules/libSceGnmDriver/ps4_gnm_gpu_clock.h,
// PS4_GNM_GPU_CLOCKS / PS4_GNM_GPU_CORE_HZ). Synthetic host times only.
#include "ps4_gnm_gpu_clock.h"

#include <cstdio>
#include <initializer_list>

using namespace ps4gnm_clock;

static int g_fail = 0, g_checks = 0;
#define CHECK(x)                                                 \
    do {                                                         \
        g_checks++;                                              \
        if (!(x)) {                                              \
            g_fail++;                                            \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); \
        }                                                        \
    } while (0)

int main() {
    // default and unknown values: nanoseconds for both selectors, the old 800 for the frequency query
    for (const char *v : {(const char *)nullptr, "", "ns", "HW", "1", "100000000"}) {
        const Rates r = ParseRates(v, "400000000");
        CHECK(!r.hw());
        CHECK(LabelClock(r, 3, 123456789ull) == 123456789ull);
        CHECK(LabelClock(r, 4, 123456789ull) == 123456789ull);
        CHECK(CoreClockFrequency(r) == 800u);
    }
    // hw: console rates
    const Rates hw = ParseRates("hw", nullptr);
    CHECK(hw.hw() && hw.sel3_hz == 100000000ull && hw.sel4_hz == 800000000ull);
    CHECK(LabelClock(hw, 3, 1000000000ull) == 100000000ull);  // 1 s = 1e8 global ticks
    CHECK(LabelClock(hw, 4, 1000000000ull) == 800000000ull);  // 1 s = 8e8 core ticks
    CHECK(CoreClockFrequency(hw) == 800000000u);
    // a 33.3 ms GPU frame as the game measures it from two data_sel 4 labels: 26.64 M core ticks (= 33.3 ms at 800 MHz)
    const uint64_t t0 = 5000000000000ull, t1 = t0 + 33300000ull;
    CHECK(LabelClock(hw, 4, t1) - LabelClock(hw, 4, t0) == 26640000ull);
    // the old ns values read as 800 MHz ticks: the frame looks 1.25x longer (41.6 ms) -> the game's DRS drops early
    CHECK((t1 - t0) * 1000 / 800 == 41625000ull);
    // monotonic, no overflow at long uptimes (100 days in ns times 8e8 needs > 64 bits in the product)
    const uint64_t day100 = 100ull * 86400ull * 1000000000ull;
    CHECK(LabelClock(hw, 4, day100) == 100ull * 86400ull * 800000000ull);
    CHECK(LabelClock(hw, 4, day100 + 1) >= LabelClock(hw, 4, day100));
    CHECK(LabelClock(hw, 3, day100 + 10) == LabelClock(hw, 3, day100) + 1);
    // the two counters keep the console's ratio
    CHECK(LabelClock(hw, 4, day100) == 8 * LabelClock(hw, 3, day100));
    // PS4_GNM_GPU_CORE_HZ: tuning rate for data_sel 4 only; the frequency query keeps the console value
    const Rates half = ParseRates("hw", "400000000");
    CHECK(half.sel4_hz == 400000000ull && half.sel3_hz == 100000000ull);
    CHECK(LabelClock(half, 4, 1000000000ull) == 400000000ull);
    CHECK(CoreClockFrequency(half) == 800000000u);
    // bad rates are ignored (keep 800 MHz)
    for (const char *v : {"", "abc", "400000000x", "999999", "20000000000", "-5"}) CHECK(ParseRates("hw", v).sel4_hz == 800000000ull);
    CHECK(ParseRates("hw", "1000000").sel4_hz == 1000000ull);
    // other selectors use the global rate (only 3 and 4 are clock selectors; the caller never asks for others)
    CHECK(LabelClock(hw, 3, 10) == 1);
    CHECK(TicksFromNs(999, 100000000ull) == 99);
    // in-run A/B clock: arm A ns, arm B console rates; continuous and monotonic across switches
    {
        AbClock c;
        const uint64_t s0 = 7000000000000ull;
        CHECK(c.Value(hw, 4, s0, 0) == s0);                         // arm A = ns
        CHECK(c.Value(hw, 4, s0 + 1000, 0) == s0 + 1000);
        const uint64_t at = c.Value(hw, 4, s0 + 2000, 1);           // switch to B: no jump
        CHECK(at == s0 + 2000);
        CHECK(c.Value(hw, 4, s0 + 2000 + 1000000, 1) == at + 800000);  // 1 ms in B = 800k core ticks
        CHECK(c.Value(hw, 3, s0 + 2000 + 1000000, 1) == s0 + 2000 + 100000);  // data_sel 3: 100k global ticks
        const uint64_t b_end = c.Value(hw, 4, s0 + 2000 + 2000000, 1);
        const uint64_t a_back = c.Value(hw, 4, s0 + 2000 + 2000000 + 500, 0);  // back to A: the switch is seen at this label
        CHECK(a_back == b_end + 400);  // the 500 ns up to the switch still ran at 800 MHz
        // an interval spanning a switch is positive and between the two rates' lengths
        uint64_t prev = 0; bool mono = true;
        AbClock d;
        for (int i = 0; i < 100000; i++) {
            const uint64_t v = d.Value(hw, 4, s0 + (uint64_t)i * 333, (i / 1000) & 1);
            if (v < prev) mono = false;
            prev = v;
        }
        CHECK(mono);
        // first value in arm B starts at the hw counter's own value
        AbClock e;
        CHECK(e.Value(hw, 4, 1000000000ull, 1) == 800000000ull);
    }
    printf("gpu_clock_unit: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
