// GPU clock values written by end-of-pipe labels (EVENT_WRITE_EOP / RELEASE_MEM data_sel 3 and 4).
//
// On a PS4 the two selectors are two different counters (AnyPS5 docs/dev/debt/libSceAgcDriver.md, measured on
// hardware; Gnm names them the global clock counter and the GPU core clock counter):
//   data_sel 3  global clock counter     100 MHz (the TSC divided by 16)
//   data_sel 4  GPU core clock counter   800 MHz (798.017 MHz measured on a base-mode console; stays 800 in Neo mode)
// Games time their GPU work with pairs of these labels. Titles that hard-code the rate (Spider-Man CUSA02299 reads
// ~88 data_sel 4 labels a frame and never asks sceGnmGetGpuCoreClockFrequency) see a GPU 1.25x slower than it is when
// both are written in nanoseconds, the old behaviour, and their dynamic resolution drops early.
//
// PS4_GNM_GPU_CLOCKS=hw    the console rates above (and sceGnmGetGpuCoreClockFrequency reports 800000000 Hz).
//                  =ns    (default) nanoseconds for both, as shadPS4 writes data_sel 3.
// PS4_GNM_GPU_CORE_HZ=<hz> rate of the data_sel 4 counter under "hw" (default 800000000). A lower rate makes the
//                          game see its GPU work as shorter: a title's own dynamic resolution then stays higher
//                          (e.g. 400000000 = the GPU looks twice as fast). A test/tuning word, not a console value.
#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace ps4gnm_clock {

constexpr uint64_t kGlobalHz = 100000000ull;  // data_sel 3
constexpr uint64_t kCoreHz = 800000000ull;    // data_sel 4
constexpr uint32_t kSelGpuClock64 = 3;
constexpr uint32_t kSelPerfCounter = 4;

struct Rates {
    uint64_t sel3_hz = 0;  // 0 = nanoseconds
    uint64_t sel4_hz = 0;
    bool hw() const { return sel3_hz || sel4_hz; }
};

// Rates from the two words' values (nullptr = unset). Unknown values keep the default (ns).
inline Rates ParseRates(const char *clocks, const char *core_hz) {
    Rates r;
    if (!clocks || strcmp(clocks, "hw") != 0) return r;
    r.sel3_hz = kGlobalHz;
    r.sel4_hz = kCoreHz;
    if (core_hz && *core_hz) {
        char *end = nullptr;
        const unsigned long long v = strtoull(core_hz, &end, 10);
        // 1 MHz .. 10 GHz: anything else is a typo, not a rate
        if (end && *end == '\0' && v >= 1000000ull && v <= 10000000000ull) r.sel4_hz = v;
    }
    return r;
}

// ns on the host's monotonic clock -> ticks of `hz` (0 = ns unchanged). Exact for any uptime (128-bit product).
inline uint64_t TicksFromNs(uint64_t ns, uint64_t hz) {
    if (!hz) return ns;
    return (uint64_t)((unsigned __int128)ns * hz / 1000000000ull);
}

// The value a clock label of `data_sel` gets at host time `ns`.
inline uint64_t LabelClock(const Rates &r, uint32_t data_sel, uint64_t ns) {
    return TicksFromNs(ns, data_sel == kSelPerfCounter ? r.sel4_hz : r.sel3_hz);
}

// In-run A/B (PS4_AB_FRAMES + PS4_AB_WHAT=gpuclock): arm A writes nanoseconds, arm B the "hw" rates. Each selector's
// counter stays continuous and monotonic across arm switches (a switch restarts it from its current value at the new
// rate), so a GPU interval measured across a switch is never negative.
struct AbClock {
    int arm = -2;                 // arm of the last value (-2 = none yet)
    uint64_t ns0[2] = {0, 0};     // host time of the last switch, per selector (0 = data_sel 3, 1 = data_sel 4)
    uint64_t v0[2] = {0, 0};      // the counter's value then
    uint64_t Value(const Rates &hw, uint32_t data_sel, uint64_t ns, int now_arm) {
        const int k = data_sel == kSelPerfCounter;
        const uint64_t hz_new = now_arm == 1 ? (k ? hw.sel4_hz : hw.sel3_hz) : 0;
        if (arm == -2) {
            arm = now_arm;
            for (int i = 0; i < 2; i++) {
                ns0[i] = ns;
                v0[i] = TicksFromNs(ns, now_arm == 1 ? (i ? hw.sel4_hz : hw.sel3_hz) : 0);
            }
        } else if (now_arm != arm) {
            for (int i = 0; i < 2; i++) {
                const uint64_t hz_old = arm == 1 ? (i ? hw.sel4_hz : hw.sel3_hz) : 0;
                v0[i] += TicksFromNs(ns > ns0[i] ? ns - ns0[i] : 0, hz_old);
                ns0[i] = ns;
            }
            arm = now_arm;
        }
        return v0[k] + TicksFromNs(ns > ns0[k] ? ns - ns0[k] : 0, hz_new);
    }
};

// sceGnmGetGpuCoreClockFrequency: Hz under "hw" (the SDK's unit; shadPS4 and AnyPS5 report Hz too), else the old 800.
inline uint32_t CoreClockFrequency(const Rates &r) { return r.hw() ? (uint32_t)kCoreHz : 800u; }

}  // namespace ps4gnm_clock
