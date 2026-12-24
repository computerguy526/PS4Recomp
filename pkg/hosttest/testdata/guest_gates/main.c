// SPDX-License-Identifier: GPL-2.0-or-later
// Host test of core/recomp_gates.h: PS4_GUEST_PATCH turns on the named gated patches of a build.
#include "recomp_gates.h"

#include <stdio.h>
#include <string.h>

static uint32_t a, b;
static const RecompGate gates[] = {{"drs", &a, 2}, {"drs2", &b, 1}};

static int expect(const char *list, uint32_t wa, uint32_t wb, int won, const char *want_out) {
  a = b = 0;
  char buf[1024] = {0};
  FILE *f = fmemopen(buf, sizeof buf - 1, "w");
  int on = recomp_gates_apply(gates, 2, list, f);
  fclose(f);
  if (a != wa || b != wb || on != won || strcmp(buf, want_out) != 0) {
    printf("FAIL list '%s': a=%u b=%u on=%d out:\n%s", list ? list : "(null)", a, b, on, buf);
    return 1;
  }
  return 0;
}

int main(int argc, char **argv) {
  const char *c = argc > 1 ? argv[1] : "";
  int fail = 0;
  if (!strcmp(c, "off")) {
    fail += expect(NULL, 0, 0, 0, "");
    fail += expect("", 0, 0, 0, "");
    fail += expect(" , ,", 0, 0, 0, "");
  } else if (!strcmp(c, "names")) {
    fail += expect("drs", 1, 0, 1, "[guest-patch] drs on (2 sites)\n");
    fail += expect("drs2", 0, 1, 1, "[guest-patch] drs2 on (1 sites)\n"); // no prefix match
    fail += expect(" drs2 , drs ", 1, 1, 2, "[guest-patch] drs2 on (1 sites)\n[guest-patch] drs on (2 sites)\n");
    fail += expect("drs,drs", 1, 0, 1, "[guest-patch] drs on (2 sites)\n[guest-patch] drs on (2 sites)\n");
  } else if (!strcmp(c, "unknown")) {
    fail += expect("dr,x", 0, 0, 0,
                   "[guest-patch] dr: not in this build (build with --gated-patches), the game's own code runs\n"
                   "[guest-patch] x: not in this build (build with --gated-patches), the game's own code runs\n");
    a = b = 0;
    if (recomp_gates_apply(NULL, 0, "drs", NULL) != 0) fail++; // a build without gates
  } else if (!strcmp(c, "env")) {
    setenv("PS4_GUEST_PATCH", "drs2", 1);
    a = b = 0;
    if (recomp_gates_init(gates, 2) != 1 || a != 0 || b != 1) fail++;
    unsetenv("PS4_GUEST_PATCH");
    a = b = 0;
    if (recomp_gates_init(gates, 2) != 0 || a || b) fail++;
  } else {
    printf("unknown case %s\n", c);
    return 2;
  }
  if (!fail) printf("PASS %s\n", c);
  return fail != 0;
}
