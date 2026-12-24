// SPDX-License-Identifier: GPL-2.0-or-later
// PS4_MUTEX_POLL_US: throttles a guest thread that polls one mutex in a tight loop.
//
// Some job systems keep their idle workers in a loop of lock(queue) / look / unlock(queue) with no
// wait in between. On the PS4 each worker owns a core. On a Mac with few cores (8 on an M2: 4 fast
// ones), four such workers keep most cores busy handing one lock around (seen: 205k locks a frame
// on one mutex, 92 % contended, ~0.85 core each), and the renderer's threads run late or on the
// efficiency cores.
//
// The decision, per guest thread:
//   - a "quick relock" is a lock of the mutex this thread released last, at most gap ticks after it
//     released it (nothing else done in between: the poll loop's signature);
//   - streak counts quick relocks in a row; anything else (another mutex, a longer gap) resets it;
//   - the thread becomes armed when a lock of a streak >= streak_min is contended (another thread
//     holds the mutex: several threads poll it); a single thread relocking its own uncontended
//     mutex in a loop is never armed;
//   - while armed, every quick relock first sleeps the poll time (the caller does the sleep); the
//     next gap or another mutex disarms it.
// So a worker that finds work (a gap: it runs the job) is not slowed; a worker that only polls asks
// for the lock at most once per poll time.
//
//   PS4_MUTEX_POLL_US=<us>      sleep of an armed quick relock (default 0 = off)
//   PS4_MUTEX_POLL_STREAK=<n>   quick relocks in a row before a contended one arms (default 32)
//   PS4_MUTEX_POLL_GAP_US=<us>  longest release-to-lock gap of a quick relock (default 4)
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct ps4_mpoll_state {
  uint64_t m;      // the mutex this thread released last (0 = none)
  uint64_t rel_t;  // when (ticks)
  uint32_t streak; // quick relocks in a row
  bool armed;
} ps4_mpoll_state;

typedef struct ps4_mpoll_cfg {
  uint64_t gap;        // ticks
  uint32_t streak_min; // >= 1
} ps4_mpoll_cfg;

// At a lock of m at time now, before the first attempt: whether this is a quick relock (counted).
// Returns true when the thread is armed and the lock should sleep first.
static inline bool ps4_mpoll_on_lock(ps4_mpoll_state *s, const ps4_mpoll_cfg *c, uint64_t m, uint64_t now) {
  const bool quick = s->m == m && m != 0 && now >= s->rel_t && now - s->rel_t <= c->gap;
  if (!quick) {
    s->streak = 0;
    s->armed = false;
    return false;
  }
  if (s->streak < UINT32_MAX) s->streak++;
  return s->armed;
}

// The lock of m found it held by another thread (contended); arms on a long enough streak.
static inline void ps4_mpoll_on_contended(ps4_mpoll_state *s, const ps4_mpoll_cfg *c, uint64_t m) {
  if (s->m == m && s->streak >= c->streak_min) s->armed = true;
}

// The thread released m (the last level of a recursive lock) at time now.
static inline void ps4_mpoll_on_unlock(ps4_mpoll_state *s, uint64_t m, uint64_t now) {
  s->m = m;
  s->rel_t = now;
}
