// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - finding a library function in a title's loaded image by a string it uses (no runtime
 * needed; tested by tests/guest_decode). Guest addresses are offsets into the image.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Address of the NUL-terminated string s that starts a string of its own, 0 if there is none.
static inline uint64_t guest_find_string(const uint8_t *img, size_t n, const char *s) {
  const size_t k = strlen(s) + 1;
  for (const uint8_t *p = img + 1, *end = img + n; p + k <= end; p++) {
    p = (const uint8_t *)memchr(p, s[0], (size_t)(end - p) - (k - 1));
    if (!p) return 0;
    if (p[-1] == 0 && memcmp(p, s, k) == 0) return (uint64_t)(p - img);
  }
  return 0;
}

// Address of the next "LEA r64, [RIP+disp32]" at or after `from` that forms `target`, 0 if none.
static inline uint64_t guest_find_lea(const uint8_t *img, size_t n, uint64_t target, uint64_t from) {
  for (uint64_t a = from; a + 7 <= n; a++) {
    if ((img[a] != 0x48 && img[a] != 0x4c) || img[a + 1] != 0x8d || (img[a + 2] & 0xc7) != 0x05) continue;
    int32_t disp;
    memcpy(&disp, img + a + 3, 4);
    if (a + 7 + (uint64_t)(int64_t)disp == target) return a;
  }
  return 0;
}

// A title's static constructors are a table of function addresses in ascending order (the linker
// lists one per object file, in the order of their code). Calls fn for every entry of every such
// table (at least kGuestTableMin ascending entries, each accepted by is_fn) within [lo, hi).
enum { kGuestTableMin = 6 };
static inline void guest_each_constructor(const uint8_t *img, size_t n, uint64_t lo, uint64_t hi,
                                          bool (*is_fn)(uint64_t), void (*fn)(uint64_t addr, void *ctx), void *ctx) {
  for (size_t at = 0; at + 8 <= n;) {
    uint64_t prev = 0;
    size_t end = at;
    for (uint64_t v; end + 8 <= n; end += 8, prev = v) {
      memcpy(&v, img + end, 8);
      if (v <= prev || v >= n || !is_fn(v)) break;
    }
    if (end - at >= 8 * kGuestTableMin) {
      for (size_t i = at; i < end; i += 8) {
        uint64_t v;
        memcpy(&v, img + i, 8);
        if (v >= lo && v < hi) fn(v, ctx);
      }
    }
    at = end > at ? end : at + 8;
  }
}

// A search that is tried at most `max` times in all: true while tries remain (and counts this one).
// The count stops at max, so every later call stays false.
static inline bool guest_try_left(int *tries, int max) {
  if (*tries >= max) return false;
  (*tries)++;
  return true;
}
