// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host test of the 8 GB GPU-memory decisions behind the box8 kernel-panic fixes (ps4_gnm_membudget.h): the hard
// cap under the IOGPU wired limit (PS4_GNM_HARD_CAP_MB), the out-of-memory guard's default and its refusal
// threshold, the back-off after an out-of-memory command buffer (PS4_GNM_OOM_BACKOFF_MS), no-copy window reuse
// (PS4_GNM_WINDOW_REUSE) and the exit quiesce word (PS4_GNM_EXIT_QUIESCE). Pure logic, no GPU.
#include "ps4_gnm_membudget.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            fails++;                                                              \
        }                                                                         \
    } while (0)

static const uint64_t MiB = 1ull << 20, GiB = 1ull << 30, S = 1000000000ull;

static void test_hard_cap(void) {
    const uint64_t ws = 5461 * MiB; // recommendedMaxWorkingSetSize of an 8 GB M2 (= the IOGPU wired cap)
    // low-memory mode: 80 % of the working set, or of iogpu.wired_limit_mb when that is lower
    CHECK(ps4_gpumem_hard_cap(NULL, 1, ws, 0) == ws / 100 * 80);
    CHECK(ps4_gpumem_hard_cap(NULL, 1, ws, 4096) == 4096 * MiB / 100 * 80);
    CHECK(ps4_gpumem_hard_cap(NULL, 1, ws, 7168) == ws / 100 * 80);
    // not low-memory: off unless asked for
    CHECK(ps4_gpumem_hard_cap(NULL, 0, ws, 0) == 0);
    CHECK(ps4_gpumem_hard_cap("4000", 0, ws, 0) == 4000 * MiB);
    CHECK(ps4_gpumem_hard_cap("4000", 1, ws, 0) == 4000 * MiB);
    CHECK(ps4_gpumem_hard_cap("0", 1, ws, 0) == 0);                  // off
    CHECK(ps4_gpumem_hard_cap("lots", 1, ws, 0) == ws / 100 * 80);   // junk: the default
    CHECK(ps4_gpumem_hard_cap(NULL, 1, 0, 0) == 0);                  // working set unknown: no cap
    CHECK(ps4_gpumem_hard_cap(NULL, 1, 0, 4096) == 4096 * MiB / 100 * 80);
}

static void test_hard_bytes(void) {
    CHECK(ps4_gpumem_hard_bytes(4121 * MiB, 4782 * MiB) == 4782 * MiB); // the driver's count (per-buffer no-copy)
    CHECK(ps4_gpumem_hard_bytes(3000 * MiB, 2000 * MiB) == 3000 * MiB);
    const uint64_t g2 = 2 * S;
    CHECK(ps4_gpumem_hard_purge_gap(0, 0, 4500 * MiB) == g2);                 // first purge
    CHECK(ps4_gpumem_hard_purge_gap(g2, 4500 * MiB, 4400 * MiB) == g2);       // helped (-100 MiB): keep 2 s
    CHECK(ps4_gpumem_hard_purge_gap(g2, 4500 * MiB, 4480 * MiB) == 4 * S);    // futile: back off
    CHECK(ps4_gpumem_hard_purge_gap(16 * S, 4500 * MiB, 4500 * MiB) == 32 * S);
    CHECK(ps4_gpumem_hard_purge_gap(32 * S, 4500 * MiB, 4600 * MiB) == 32 * S); // capped
}

static void test_oomguard_default(void) {
    ps4_oomguard g;
    ps4_oomguard_init2(&g, NULL, NULL, 8 * GiB, 1, 4369 * MiB);
    CHECK(g.on && g.refuse_charged == 4369 * MiB); // on in low-memory mode, refusing at the hard cap
    ps4_oomguard_init2(&g, NULL, NULL, 8 * GiB, 0, 0);
    CHECK(!g.on);
    ps4_oomguard_init2(&g, "0", NULL, 8 * GiB, 1, 4369 * MiB);
    CHECK(!g.on);
    ps4_oomguard_init2(&g, "1", NULL, 24 * GiB, 0, 0);
    CHECK(g.on && g.refuse_charged == 36 * GiB); // no hard cap: 1.5 x RAM as before
    ps4_oomguard_init(&g, "1", NULL, 8 * GiB);  // the old entry point is unchanged
    CHECK(g.on && g.refuse_charged == 12 * GiB);
    ps4_oomguard_init(&g, NULL, NULL, 8 * GiB);
    CHECK(!g.on);
}

static void test_backoff(void) {
    CHECK(ps4_gnm_oom_backoff_ns(NULL, 1) == 10 * S);
    CHECK(ps4_gnm_oom_backoff_ns(NULL, 0) == 0); // the guard off: no back-off
    CHECK(ps4_gnm_oom_backoff_ns("0", 1) == 0);
    CHECK(ps4_gnm_oom_backoff_ns("2500", 1) == 2500000000ull);
    CHECK(ps4_gnm_oom_backoff_ns("99999999", 1) == 10 * S); // out of range: the default
    // while it lasts, a new command buffer waits for the ones in flight
    CHECK(ps4_gnm_backoff_due(5 * S, 10 * S, 1));
    CHECK(!ps4_gnm_backoff_due(5 * S, 10 * S, 0));
    CHECK(!ps4_gnm_backoff_due(11 * S, 10 * S, 3));
    CHECK(!ps4_gnm_backoff_due(5 * S, 0, 3));
}

static void test_window_reuse(void) {
    CHECK(ps4_gnm_window_reuse_ns(NULL, 1) == 10 * S);
    CHECK(ps4_gnm_window_reuse_ns(NULL, 0) == 0);
    CHECK(ps4_gnm_window_reuse_ns("0", 1) == 0);
    CHECK(ps4_gnm_window_reuse_ns("30", 0) == 30 * S);
    CHECK(ps4_gnm_window_reuse_ns("601", 1) == 10 * S);
    // made again within the reuse time after its release: it bounced
    CHECK(ps4_gnm_window_bounced(100 * S, 105 * S, 10 * S));
    CHECK(!ps4_gnm_window_bounced(100 * S, 111 * S, 10 * S));
    CHECK(!ps4_gnm_window_bounced(0, 5 * S, 10 * S)); // never released
    CHECK(!ps4_gnm_window_bounced(100 * S, 105 * S, 0)); // reuse off
    ps4_gpumem_policy p;
    ps4_gpumem_policy_init(&p, 8 * GiB, NULL, "2430", "2");
    const uint64_t now = 1000 * S;
    // a plain window: as ps4_gpumem_should_release (1 s over budget, idle_ns otherwise)
    CHECK(ps4_gpumem_should_release2(&p, now, now - 1200000000ull, 1, 0, 0, 10 * S) ==
          ps4_gpumem_should_release(&p, now, now - 1200000000ull, 1));
    CHECK(ps4_gpumem_should_release2(&p, now, now - 3 * S, 0, 0, 0, 10 * S) == 1);
    // a sticky (bounced) window stays over budget and past idle_ns, until the reuse time
    CHECK(!ps4_gpumem_should_release2(&p, now, now - 3 * S, 1, 1, 0, 10 * S));
    CHECK(ps4_gpumem_should_release2(&p, now, now - 11 * S, 1, 1, 0, 10 * S));
    // over the hard cap it goes after press_ns like any window
    CHECK(ps4_gpumem_should_release2(&p, now, now - 1200000000ull, 1, 1, 1, 10 * S));
    CHECK(!ps4_gpumem_should_release2(&p, now, now - 100000000ull, 1, 1, 1, 10 * S));
    // reuse off: sticky means nothing
    CHECK(ps4_gpumem_should_release2(&p, now, now - 3 * S, 1, 1, 0, 0) == 1);
}

static void test_exit_quiesce(void) {
    CHECK(ps4_gnm_exit_quiesce_ms(NULL, NULL) == 3000);
    CHECK(ps4_gnm_exit_quiesce_ms("0", NULL) == 0);
    CHECK(ps4_gnm_exit_quiesce_ms("1", "500") == 500);
    CHECK(ps4_gnm_exit_quiesce_ms(NULL, "40000") == 3000);
    CHECK(ps4_gnm_exit_quiesce_ms(NULL, "x") == 3000);
}

int main(void) {
    test_hard_cap();
    test_hard_bytes();
    test_oomguard_default();
    test_backoff();
    test_window_reuse();
    test_exit_quiesce();
    if (fails) {
        fprintf(stderr, "oomfix_policy: %d failed\n", fails);
        return 1;
    }
    printf("oomfix_policy: ok\n");
    return 0;
}
