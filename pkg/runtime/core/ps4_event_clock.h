// SPDX-License-Identifier: GPL-2.0-or-later
//
// One clock for log lines that have to be lined up with each other (pad events, long frames):
// seconds since the process started, on the host's monotonic clock (CLOCK_UPTIME_RAW, the clock of
// mach_absolute_time and of the frame timeline). The start is the kernel's record of the process
// start, so every module that includes this header gets the same zero. Header only.
#ifndef PS4_EVENT_CLOCK_H
#define PS4_EVENT_CLOCK_H

#include <libproc.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

// The process start in ns of CLOCK_UPTIME_RAW (0 if the kernel does not say; the clock then counts from boot).
static inline uint64_t ps4_event_clock_start_ns(void) {
  static uint64_t start_ns = UINT64_MAX;
  if (start_ns == UINT64_MAX) {
    uint64_t ns = 0;
    struct rusage_info_v4 ri;
    mach_timebase_info_data_t tb;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0 && mach_timebase_info(&tb) == KERN_SUCCESS &&
        tb.denom)
      ns = ri.ri_proc_start_abstime * tb.numer / tb.denom;
    start_ns = ns;
  }
  return start_ns;
}

// Seconds of uptime ns `now_ns` after the process start.
static inline double ps4_event_clock_at_s(uint64_t now_ns) {
  const uint64_t s = ps4_event_clock_start_ns();
  return now_ns >= s ? (double)(now_ns - s) / 1e9 : 0.0;
}

static inline double ps4_event_clock_s(void) { return ps4_event_clock_at_s(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); }

#endif
