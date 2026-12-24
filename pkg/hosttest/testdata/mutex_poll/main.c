// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host test of PS4_MUTEX_POLL_US (ps4_mutex_poll.h), driven by mutex_poll_test.go: one case per run,
// named by argv[1]; prints PASS or FAIL lines, exits non-zero on failure. Times are made-up ticks,
// except in "threads", where four real threads poll one pthread mutex the way an idle job worker does.
#include "ps4_mutex_poll.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int g_fail;

#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
            g_fail = 1;                                                                            \
        }                                                                                          \
    } while (0)

static const ps4_mpoll_cfg kCfg = {.gap = 100, .streak_min = 4};
enum { M = 0x1000, M2 = 0x2000 };

// One poll iteration: lock m at now (contended or not), unlock it 10 ticks later. Returns whether
// the lock slept.
static bool iter(ps4_mpoll_state *s, uint64_t m, uint64_t *now, bool contended, uint64_t gap_after) {
    const bool sleep = ps4_mpoll_on_lock(s, &kCfg, m, *now);
    if (contended) ps4_mpoll_on_contended(s, &kCfg, m);
    *now += 10;
    ps4_mpoll_on_unlock(s, m, *now);
    *now += gap_after;
    return sleep;
}

static void case_poll_arms(void) {
    ps4_mpoll_state s = {0};
    uint64_t now = 1000;
    int slept = 0;
    for (int i = 0; i < 4; i++) slept += iter(&s, M, &now, true, 5);
    CHECK(slept == 0, "no sleep before the streak (%d)", slept);
    CHECK(s.streak == 3, "streak %u after 3 quick relocks", s.streak);
    slept += iter(&s, M, &now, true, 5); // streak 4, contended: arms
    CHECK(slept == 0 && s.armed, "the 4th quick relock arms (slept %d armed %d)", slept, s.armed);
    for (int i = 0; i < 10; i++) slept += iter(&s, M, &now, i % 3 == 0, 5);
    CHECK(slept == 10, "armed: every quick relock sleeps, contended or not (%d)", slept);
}

static void case_uncontended_never(void) {
    // one thread relocking its own mutex in a loop (no other thread): never armed
    ps4_mpoll_state s = {0};
    uint64_t now = 1000;
    int slept = 0;
    for (int i = 0; i < 10000; i++) slept += iter(&s, M, &now, false, 5);
    CHECK(slept == 0 && !s.armed, "uncontended loop slept %d", slept);
}

static void case_gap_disarms(void) {
    ps4_mpoll_state s = {0};
    uint64_t now = 1000;
    for (int i = 0; i < 8; i++) iter(&s, M, &now, true, 5);
    CHECK(s.armed, "armed after 8 contended quick relocks");
    // the worker found a job: it runs for longer than the gap before the next lock
    iter(&s, M, &now, true, 500);
    CHECK(!iter(&s, M, &now, true, 5), "the lock after a gap does not sleep");
    CHECK(!s.armed && s.streak == 0, "a gap disarms and resets (armed %d streak %u)", s.armed, s.streak);
    int slept = 0;
    for (int i = 0; i < 3; i++) slept += iter(&s, M, &now, true, 5);
    CHECK(slept == 0, "needs a whole streak again (%d)", slept);
}

static void case_other_mutex(void) {
    ps4_mpoll_state s = {0};
    uint64_t now = 1000;
    for (int i = 0; i < 8; i++) iter(&s, M, &now, true, 5);
    CHECK(s.armed, "armed");
    CHECK(!iter(&s, M2, &now, true, 5), "a lock of another mutex does not sleep");
    CHECK(!s.armed, "another mutex disarms");
    // alternating two mutexes is not a quick relock of either
    int slept = 0;
    for (int i = 0; i < 100; i++) slept += iter(&s, i & 1 ? M : M2, &now, true, 5);
    CHECK(slept == 0 && !s.armed, "alternating mutexes slept %d", slept);
}

static void case_first_lock(void) {
    ps4_mpoll_state s = {0};
    CHECK(!ps4_mpoll_on_lock(&s, &kCfg, M, 0), "first lock at time 0");
    CHECK(!ps4_mpoll_on_lock(&s, &kCfg, 0, 0), "mutex 0");
    ps4_mpoll_on_contended(&s, &kCfg, M);
    CHECK(!s.armed, "a contended first lock does not arm");
    // a clock going backwards is not a quick relock
    ps4_mpoll_on_unlock(&s, M, 5000);
    CHECK(!ps4_mpoll_on_lock(&s, &kCfg, M, 4000) && s.streak == 0, "earlier time");
}

// ---- four real threads polling one pthread mutex, with and without the throttle
static pthread_mutex_t g_q = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool g_stop;
static atomic_bool g_throttle;
static atomic_ulong g_locks, g_sleeps;
static volatile int g_jobs;

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_UPTIME_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void *poller(void *arg) {
    (void)arg;
    ps4_mpoll_state s = {0};
    const ps4_mpoll_cfg cfg = {.gap = 20000 /* 20 us in ns */, .streak_min = 32};
    unsigned long locks = 0, sleeps = 0;
    while (!atomic_load(&g_stop)) {
        const bool throttle = atomic_load(&g_throttle);
        if (throttle && ps4_mpoll_on_lock(&s, &cfg, M, now_ns())) {
            const struct timespec nap = {0, 50000};
            nanosleep(&nap, NULL);
            sleeps++;
        }
        if (pthread_mutex_trylock(&g_q) != 0) {
            if (throttle) ps4_mpoll_on_contended(&s, &cfg, M);
            pthread_mutex_lock(&g_q);
        }
        int got = 0;
        if (g_jobs > 0) { g_jobs--; got = 1; }
        pthread_mutex_unlock(&g_q);
        if (throttle) ps4_mpoll_on_unlock(&s, M, now_ns());
        locks++;
        if (got) { // a job: 200 us of work
            const uint64_t t = now_ns();
            while (now_ns() - t < 200000) {}
        }
    }
    atomic_fetch_add(&g_locks, locks);
    atomic_fetch_add(&g_sleeps, sleeps);
    return NULL;
}

static double cpu_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

// Runs the pollers for ms with 100 jobs posted at the start; returns the process CPU seconds and
// sets *left to the jobs not taken.
static double run_pollers(bool throttle, int ms, int *left, unsigned long *locks, unsigned long *sleeps) {
    atomic_store(&g_stop, false);
    atomic_store(&g_throttle, throttle);
    atomic_store(&g_locks, 0);
    atomic_store(&g_sleeps, 0);
    pthread_mutex_lock(&g_q);
    g_jobs = 100;
    pthread_mutex_unlock(&g_q);
    const double c0 = cpu_s();
    pthread_t t[4];
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, poller, NULL);
    const struct timespec d = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&d, NULL);
    atomic_store(&g_stop, true);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    *left = g_jobs;
    *locks = atomic_load(&g_locks);
    *sleeps = atomic_load(&g_sleeps);
    return cpu_s() - c0;
}

static void case_threads(void) {
    int left_off, left_on;
    unsigned long locks_off, locks_on, sleeps_off, sleeps_on;
    const double off = run_pollers(false, 300, &left_off, &locks_off, &sleeps_off);
    const double on = run_pollers(true, 300, &left_on, &locks_on, &sleeps_on);
    printf("threads: off %.3f s CPU, %lu locks; on %.3f s CPU, %lu locks, %lu sleeps; jobs left %d / %d\n", off,
           locks_off, on, locks_on, sleeps_on, left_off, left_on);
    CHECK(left_off == 0 && left_on == 0, "all jobs taken (off %d, on %d)", left_off, left_on);
    CHECK(sleeps_off == 0, "no sleeps with the throttle off");
    CHECK(sleeps_on > 0, "the throttle slept");
    CHECK(on < off * 0.5, "the throttle at least halves the pollers' CPU (off %.3f on %.3f)", off, on);
    CHECK(locks_on * 10 < locks_off, "and cuts the lock rate by 10x or more");
}

int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "poll-arms")) case_poll_arms();
    else if (!strcmp(c, "uncontended-never")) case_uncontended_never();
    else if (!strcmp(c, "gap-disarms")) case_gap_disarms();
    else if (!strcmp(c, "other-mutex")) case_other_mutex();
    else if (!strcmp(c, "first-lock")) case_first_lock();
    else if (!strcmp(c, "threads")) case_threads();
    else { printf("FAIL unknown case %s\n", c); return 2; }
    if (g_fail) return 1;
    printf("PASS %s\n", c);
    return 0;
}
