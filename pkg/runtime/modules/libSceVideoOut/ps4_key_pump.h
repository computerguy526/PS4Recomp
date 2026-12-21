// SPDX-License-Identifier: GPL-2.0-or-later
//
// The main-thread event pump timer (ps4_host_run_main_loop): it pumps window and input events, so a key press reaches the pad
// (g_key_buttons) at the next tick. Default: 8 ms with 2 ms leeway (the system may coalesce and delay a tick by up to the leeway,
// measured up to ~1.8 ms late). PS4_KEY_PUMP_STRICT=1 (default off): DISPATCH_TIMER_STRICT, leeway 0 and a 2 ms period
// (PS4_KEY_PUMP_MS=1..8 overrides the period of the strict timer): the tick is on time (p95 ~0.1 ms late) and a key waits
// ~1 ms on average instead of ~4-6 ms. Header only; the parsing is plain C (the host tests drive it).
#ifndef PS4_KEY_PUMP_H
#define PS4_KEY_PUMP_H

#include <dispatch/dispatch.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int strict;          // 1: DISPATCH_TIMER_STRICT
    uint64_t period_ns;
    uint64_t leeway_ns;
} ps4_key_pump_plan_t;

// strict_env: PS4_KEY_PUMP_STRICT ("1" = strict, anything else = default); ms_env: PS4_KEY_PUMP_MS (strict only; 1..8, else 2).
static inline ps4_key_pump_plan_t ps4_key_pump_plan(const char *strict_env, const char *ms_env) {
    ps4_key_pump_plan_t p = {0, 8 * NSEC_PER_MSEC, 2 * NSEC_PER_MSEC};
    if (strict_env && strcmp(strict_env, "1") == 0) {
        long ms = ms_env ? strtol(ms_env, NULL, 10) : 2;
        if (ms < 1 || ms > 8) ms = 2;
        p.strict = 1;
        p.period_ns = (uint64_t)ms * NSEC_PER_MSEC;
        p.leeway_ns = 0;
    }
    return p;
}

// A resumed timer on `queue` running `handler` every plan.period_ns. The caller keeps the returned source alive.
static inline dispatch_source_t ps4_key_pump_start(dispatch_queue_t queue, ps4_key_pump_plan_t plan, dispatch_block_t handler) {
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, plan.strict ? DISPATCH_TIMER_STRICT : 0, queue);
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 0), plan.period_ns, plan.leeway_ns);
    dispatch_source_set_event_handler(timer, handler);
    dispatch_resume(timer);
    return timer;
}

#endif
