// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - run-time choice of gated guest patches (default off).
 *
 * A build made with `ps4-recomp build --gated-patches <file>` lifts each listed instruction twice,
 * the original and the replacement, behind one host word per patch name (pkg/lifter
 * arm64_lifter_gated.go). The generated dispatch.c defines the words and hands this table to
 * recomp_gates_init, which turns on the names listed in PS4_GUEST_PATCH=<name>[,<name>...]
 * before guest code runs. Without the setting every word stays 0: the game runs its own code.
 * Tested by pkg/hosttest TestGuestGates.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct RecompGate {
  const char *name;
  uint32_t *word; // read by the gated code: non-zero = the replacement
  uint32_t sites;
} RecompGate;

// Turns on the gates named in list (comma separated; blanks around names ignored). Every name
// gets one line on out: "on (N sites)" or "not in this build". Returns the number turned on.
static inline int recomp_gates_apply(const RecompGate *gates, size_t n, const char *list, FILE *out) {
  int on = 0;
  if (!list) return 0;
  for (const char *p = list; *p;) {
    while (*p == ',' || *p == ' ' || *p == '\t') p++;
    const char *e = p;
    while (*e && *e != ',') e++;
    size_t len = (size_t)(e - p);
    while (len && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
    if (len) {
      size_t i = 0;
      while (i < n && !(strlen(gates[i].name) == len && memcmp(gates[i].name, p, len) == 0)) i++;
      if (i < n) {
        if (!*gates[i].word) on++;
        *gates[i].word = 1;
        if (out) fprintf(out, "[guest-patch] %s on (%u sites)\n", gates[i].name, gates[i].sites);
      } else if (out) {
        fprintf(out, "[guest-patch] %.*s: not in this build (build with --gated-patches), the game's own code runs\n",
                (int)len, p);
      }
    }
    p = e;
  }
  return on;
}

static inline int recomp_gates_init(const RecompGate *gates, size_t n) {
  return recomp_gates_apply(gates, n, getenv("PS4_GUEST_PATCH"), stderr);
}
