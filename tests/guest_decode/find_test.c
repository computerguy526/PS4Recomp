// SPDX-License-Identifier: GPL-2.0-or-later
// Finding a library function by a string (core/ps4_guest_find.h) in a made-up image. Run by TestGuestDecodeFind.
#include "ps4_guest_find.h"

#include <stdio.h>

static int failed;
static void check(bool ok, const char *what) {
  if (!ok) fprintf(stderr, "FAIL: %s\n", what), failed = 1;
}

static uint8_t img[0x4000];
static bool is_fn(uint64_t a) { return a >= 0x100 && a < 0x1000 && a % 16 == 0; }
static uint64_t got[32];
static int count;
static void note(uint64_t a, void *ctx) { got[count++] = a + *(const uint64_t *)ctx; }

static void lea(uint64_t at, uint8_t rex, uint8_t reg, uint64_t target) {
  const int32_t d = (int32_t)(target - (at + 7));
  img[at] = rex, img[at + 1] = 0x8d, img[at + 2] = (uint8_t)(0x05 | reg << 3);
  memcpy(img + at + 3, &d, 4);
}
static void table(uint64_t at, const uint64_t *v, int n) { memcpy(img + at, v, (size_t)n * 8); }

int main(void) {
  memcpy(img + 0x2001, "LibDecodeExtra", 15);
  memcpy(img + 0x2021, "xLibDecode", 11);
  check(guest_find_string(img, sizeof(img), "LibDecode") == 0, "a longer string and a tail do not count");
  memcpy(img + 0x2041, "LibDecode", 10);
  check(guest_find_string(img, sizeof(img), "LibDecode") == 0x2041, "the string itself");
  memcpy(img + sizeof(img) - 4, "\0end", 4);
  check(guest_find_string(img, sizeof(img), "end") == 0, "a string cut off by the end");

  lea(0x303, 0x48, 7, 0x2041);
  lea(0x507, 0x4c, 1, 0x2041);
  lea(0x601, 0x48, 7, 0x2042);
  check(guest_find_lea(img, sizeof(img), 0x2041, 0) == 0x303, "first reference");
  check(guest_find_lea(img, sizeof(img), 0x2041, 0x304) == 0x507, "next one, r8-r15");
  check(guest_find_lea(img, sizeof(img), 0x2041, 0x508) == 0, "no other");

  const uint64_t good[7] = {0x110, 0x200, 0x310, 0x400, 0x510, 0x600, 0x710}, five[5] = {0x120, 0x220, 0x320, 0x420, 0x520},
                 fall[7] = {0x130, 0x230, 0x330, 0x330, 0x430, 0x530, 0x630};
  table(0x3000, good, 7);
  table(0x3100, five, 5); // too short
  table(0x3200, fall, 7); // not ascending: 3 and 4
  uint64_t add = 1;
  guest_each_constructor(img, sizeof(img), 0x200, 0x600, is_fn, note, &add);
  check(count == 4 && got[0] == 0x201 && got[3] == 0x511, "the entries of the one table, in range");

  // the decoder's table search: three tries in all, then never again
  int tries = 0, allowed = 0;
  for (int call = 0; call < 10; call++) allowed += guest_try_left(&tries, 3);
  check(allowed == 3 && tries == 3, "three tries, then none");
  // negative control: the old test `tries++ == 3` refused only the fourth call
  int old = 0, old_allowed = 0;
  for (int call = 0; call < 10; call++) old_allowed += !(old++ == 3);
  check(old_allowed == 9, "the old test let later calls through");
  return failed;
}
