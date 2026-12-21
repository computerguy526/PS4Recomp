// SPDX-License-Identifier: GPL-2.0-or-later
//
// PS4_PAD_LOG=1 (default off): one line per change of the buttons the game reads (scePadReadState), with the
// time on the event clock (ps4_event_clock.h, the clock of the renderer's long-frame lines), so a press can be
// lined up with the frames after it. A scripted run (PS4_PAD_SCRIPT) also gets the script clock. Header only:
// the line is made by a pure function (the host test checks it).
#ifndef PS4_PAD_LOG_H
#define PS4_PAD_LOG_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static inline int ps4_pad_log_enabled(const char *env) { return env && strcmp(env, "1") == 0; }

// The line for a read whose buttons are `now` after `prev` (0 when they are the same: no line).
// at_s: event clock; script_ms: the pad script clock (< 0: not shown).
static inline int ps4_pad_log_line(char *buf, size_t n, double at_s, uint32_t prev, uint32_t now, long script_ms) {
  if (!n) return 0;
  buf[0] = 0;
  if (prev == now) return 0;
  int k = snprintf(buf, n, "[pad] at %.3f s: buttons 0x%05x pressed 0x%05x released 0x%05x", at_s, now, now & ~prev,
                   prev & ~now);
  if (script_ms >= 0 && k > 0 && (size_t)k < n) k += snprintf(buf + k, n - (size_t)k, " (script clock %ld ms)", script_ms);
  return k;
}

#endif
