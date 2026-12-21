// SPDX-License-Identifier: GPL-2.0-or-later

// ps4_key_pump.h: the plan words (default 8 ms / 2 ms leeway, PS4_KEY_PUMP_STRICT=1 -> 2 ms strict leeway 0) and a bench of the
// timer on the main queue. A typist thread stamps a "key" at random times; the next timer tick on the main queue consumes it
// (as metal_screen_pump_events_main reads g_key_buttons): key -> pump latency, tick lateness against the timer grid, process CPU.
//   key_pump plan
//   key_pump bench <0|1 strict> <events> [spinner threads]

#include "ps4_key_pump.h"
#include <assert.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ns(void) {
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    return mach_absolute_time() * tb.numer / tb.denom;
}

static int plan_checks(void) {
    ps4_key_pump_plan_t d = ps4_key_pump_plan(NULL, NULL);
    assert(!d.strict && d.period_ns == 8000000 && d.leeway_ns == 2000000);
    d = ps4_key_pump_plan("0", "4");
    assert(!d.strict && d.period_ns == 8000000 && d.leeway_ns == 2000000);
    d = ps4_key_pump_plan("", NULL);
    assert(!d.strict);
    d = ps4_key_pump_plan("true", NULL);
    assert(!d.strict); // only "1" turns it on
    ps4_key_pump_plan_t s = ps4_key_pump_plan("1", NULL);
    assert(s.strict && s.period_ns == 2000000 && s.leeway_ns == 0);
    s = ps4_key_pump_plan("1", "4");
    assert(s.strict && s.period_ns == 4000000 && s.leeway_ns == 0);
    s = ps4_key_pump_plan("1", "0");
    assert(s.period_ns == 2000000);
    s = ps4_key_pump_plan("1", "9");
    assert(s.period_ns == 2000000);
    s = ps4_key_pump_plan("1", "abc");
    assert(s.period_ns == 2000000);
    s = ps4_key_pump_plan("1", "1");
    assert(s.period_ns == 1000000);
    printf("plan ok\n");
    return 0;
}

#define MAXS 20000
static uint64_t g_key_lat[MAXS], g_late[MAXS * 4];
static int g_nkey, g_nlate, g_target;
static _Atomic uint64_t g_pending; // key stamp, 0 = none
static uint64_t g_start, g_period;
static ps4_key_pump_plan_t g_plan;
static int g_strict;

static void *typist(void *arg) {
    (void)arg;
    uint64_t x = 0x9e3779b97f4a7c15ull;
    for (;;) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        struct timespec ts = {0, (long)(3000000 + x % 22000000)}; // 3..25 ms between keys
        nanosleep(&ts, NULL);
        atomic_store(&g_pending, now_ns());
        while (atomic_load(&g_pending) != 0) usleep(200); // next key only after this one was pumped
    }
    return NULL;
}

static void *spinner(void *arg) {
    (void)arg;
    volatile uint64_t v = 0;
    for (;;) v++;
    return NULL;
}

static int cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
static uint64_t pct(uint64_t *v, int n, int p) {
    if (n == 0) return 0;
    qsort(v, (size_t)n, sizeof(uint64_t), cmp);
    int need = (n * p + 99) / 100;
    return v[(need < 1 ? 1 : need) - 1] / 1000;
}

static void tick(void) {
    const uint64_t now = now_ns();
    const uint64_t k = (now - g_start + g_period / 2) / g_period;
    const uint64_t ideal = g_start + k * g_period;
    if (g_nlate < MAXS * 4 && k > 0) g_late[g_nlate++] = now > ideal ? now - ideal : 0;
    const uint64_t stamp = atomic_exchange(&g_pending, 0);
    if (stamp != 0 && g_nkey < MAXS) {
        g_key_lat[g_nkey++] = now - stamp;
        if (g_nkey >= g_target) {
            struct timespec cpu;
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu);
            const double cpu_ms = cpu.tv_sec * 1e3 + cpu.tv_nsec / 1e6;
            const double wall_ms = (double)(now - g_start) / 1e6;
            printf("RESULT strict=%d period_ms=%.0f leeway_us=%llu keys=%d key_us p50=%llu p95=%llu p99=%llu ticks=%d late_us p50=%llu p95=%llu p99=%llu cpu_pct=%.1f\n",
                   g_strict, g_period / 1e6, (unsigned long long)(g_plan.leeway_ns / 1000), g_nkey,
                   (unsigned long long)pct(g_key_lat, g_nkey, 50), (unsigned long long)pct(g_key_lat, g_nkey, 95),
                   (unsigned long long)pct(g_key_lat, g_nkey, 99), g_nlate, (unsigned long long)pct(g_late, g_nlate, 50),
                   (unsigned long long)pct(g_late, g_nlate, 95), (unsigned long long)pct(g_late, g_nlate, 99), cpu_ms * 100.0 / wall_ms);
            fflush(stdout);
            exit(0);
        }
    }
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "plan") == 0) return plan_checks();
    if (argc < 4 || strcmp(argv[1], "bench") != 0) return 2;
    g_strict = atoi(argv[2]);
    g_target = atoi(argv[3]);
    const int spinners = argc > 4 ? atoi(argv[4]) : 0;
    g_plan = ps4_key_pump_plan(g_strict ? "1" : "0", NULL);
    g_period = g_plan.period_ns;
    pthread_t t;
    for (int i = 0; i < spinners; i++) pthread_create(&t, NULL, spinner, NULL);
    pthread_create(&t, NULL, typist, NULL);
    g_start = now_ns();
    dispatch_source_t timer = ps4_key_pump_start(dispatch_get_main_queue(), g_plan, ^{ tick(); });
    (void)timer;
    dispatch_main();
}
