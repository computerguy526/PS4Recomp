// SPDX-License-Identifier: GPL-2.0-or-later

// PS4_SPIN_GRACE_US decision (recomp_spin_in_grace, core/recomp_runtime.h) on synthetic tick sequences
// (24 MHz counter, grace 50 us = 1200 ticks, gap 200 us = 4800 ticks):
//  - a spin is a plain hint for its first 50 us, then not (the count throttle takes over);
//  - a pause after more than the gap starts a new spin and clears the count;
//  - a 20 us sleep inside a spin does not start a new one (gap > sleep);
//  - the 32-bit last-tick wraps (counter past 2^32) without starting a spurious spin;
//  - the first pause of a thread (start 0) starts a spin.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "recomp_runtime.h"

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

int main(void) {
    const uint64_t hz = 24000000;
    const uint64_t grace = recomp_spin_us_to_ticks(50, hz);
    const uint32_t gap = (uint32_t)recomp_spin_us_to_ticks(200, hz);
    CHECK(grace == 1200 && gap == 4800);
    uint64_t start = 0;
    uint32_t last = 0, streak = 7;
    uint64_t t = 1000000;
    CHECK(recomp_spin_in_grace(&start, &last, &streak, t, grace, gap)); // first pause: new spin
    CHECK(start == t && streak == 0);
    streak = 5;
    // pauses every 10 ticks: in grace until 1200 ticks into the spin
    for (uint64_t d = 10; d < 1200; d += 10) CHECK(recomp_spin_in_grace(&start, &last, &streak, t + d, grace, gap));
    CHECK(streak == 5); // the count is left alone inside one spin
    CHECK(!recomp_spin_in_grace(&start, &last, &streak, t + 1200, grace, gap));
    // a 20 us sleep (480 ticks) and on: still the same spin, still past grace
    CHECK(!recomp_spin_in_grace(&start, &last, &streak, t + 1200 + 480, grace, gap));
    CHECK(start == t);
    // the wait ended; work for 300 us (> gap); the next pause starts a new spin with a fresh count
    streak = 40;
    const uint64_t t2 = t + 1680 + 7200;
    CHECK(recomp_spin_in_grace(&start, &last, &streak, t2, grace, gap));
    CHECK(start == t2 && streak == 0);
    // work for less than the gap (100 us): the same spin continues
    CHECK(!recomp_spin_in_grace(&start, &last, &streak, t2 + 1300, grace, gap));
    CHECK(!recomp_spin_in_grace(&start, &last, &streak, t2 + 1300 + 2400, grace, gap));
    CHECK(start == t2);
    // 32-bit wrap of the last tick: counter crosses 2^32 inside one spin
    const uint64_t w = (1ULL << 32) - 100;
    CHECK(recomp_spin_in_grace(&start, &last, &streak, w, grace, gap)); // gap from t2 is huge: new spin
    CHECK(recomp_spin_in_grace(&start, &last, &streak, w + 200, grace, gap)); // across the wrap, 200 ticks later
    CHECK(start == w);
    CHECK(!recomp_spin_in_grace(&start, &last, &streak, w + 1300, grace, gap));
    printf("PASS spin_grace\n");
    return 0;
}
