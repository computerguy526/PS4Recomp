// Waits that can block for good name themselves here, so the stall watchdog (ps4_threading.c,
// PS4_STALL_WATCHDOG, default 10 s) can say which wait each stuck thread is in: "[stall] waits: main in
// guest cond 0x1234 for 140213 ms; gnm-encoder in gnm WaitAll seq 812 for 140190 ms".
//
//   int w = ps4_wait_begin("gnm WaitAll", seq);   ...blocking wait...   ps4_wait_end(w);
//
// Lock-free and allocation-free: a fixed table of PS4_WAIT_SLOTS slots claimed with one CAS, so a
// watchdog can read it while every other thread is stuck (no lock it could wait on). A full table
// only loses the note (begin returns -1; end ignores it). Header only: the table is a weak
// definition that the linker merges, so any C, C++ or Objective-C++ file of the runtime can note
// waits without a new source file in the build lists.
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS4_WAIT_SLOTS 256
#define PS4_WAIT_NAME 24

typedef struct Ps4WaitSlot {
  uint64_t since_ns; // 0 = free; written last on begin (release), cleared on end (__atomic builtins: C and C++)
  int claimed;       // 1 while a thread owns the slot
  const char *site;          // a string literal
  uint64_t arg;              // object address, sequence number, fd... (site-specific)
  char thread[PS4_WAIT_NAME];
} Ps4WaitSlot;

__attribute__((weak)) Ps4WaitSlot g_ps4_wait_slots[PS4_WAIT_SLOTS];
__attribute__((weak)) uint64_t g_ps4_wait_lost; // notes dropped: table full

static inline uint64_t ps4_wait_now_ns(void) {
#if defined(__APPLE__)
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); // the stall watchdog's clock
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

// Claims a slot for the calling thread; returns its index or -1 (table full: the wait is not named).
static inline int ps4_wait_begin_at(const char *site, uint64_t arg, uint64_t now_ns) {
  // spread the start by thread so concurrent claims rarely collide
  const unsigned start = (unsigned)(((uintptr_t)pthread_self() >> 4) * 2654435761u) % PS4_WAIT_SLOTS;
  for (unsigned k = 0; k < PS4_WAIT_SLOTS; k++) {
    Ps4WaitSlot *s = &g_ps4_wait_slots[(start + k) % PS4_WAIT_SLOTS];
    int z = 0;
    if (__atomic_load_n(&s->claimed, __ATOMIC_RELAXED) ||
        !__atomic_compare_exchange_n(&s->claimed, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
      continue;
    s->site = site;
    s->arg = arg;
    if (pthread_getname_np(pthread_self(), s->thread, sizeof(s->thread)) != 0 || !s->thread[0])
      snprintf(s->thread, sizeof(s->thread), "tid %llx", (unsigned long long)(uintptr_t)pthread_self());
    __atomic_store_n(&s->since_ns, now_ns ? now_ns : 1, __ATOMIC_RELEASE);
    return (int)((start + k) % PS4_WAIT_SLOTS);
  }
  __atomic_fetch_add(&g_ps4_wait_lost, 1, __ATOMIC_RELAXED);
  return -1;
}

static inline int ps4_wait_begin(const char *site, uint64_t arg) { return ps4_wait_begin_at(site, arg, ps4_wait_now_ns()); }

static inline void ps4_wait_end(int slot) {
  if (slot < 0 || slot >= PS4_WAIT_SLOTS) return;
  Ps4WaitSlot *s = &g_ps4_wait_slots[slot];
  __atomic_store_n(&s->since_ns, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&s->claimed, 0, __ATOMIC_RELEASE);
}

// "<thread> in <site> 0x<arg> for <ms> ms; ..." for every wait older than older_than_ns, the oldest first, at
// most max_waits of them (then "; +N more"). Returns the number of waits that qualified (0: out is "").
// Reads the table without locks or allocation (safe from a watchdog while the process is stuck).
static inline size_t ps4_wait_report(char *out, size_t n, uint64_t now_ns, uint64_t older_than_ns, size_t max_waits) {
  if (!out || !n) return 0;
  out[0] = 0;
  int idx[PS4_WAIT_SLOTS];
  uint64_t since[PS4_WAIT_SLOTS];
  size_t m = 0;
  for (int i = 0; i < PS4_WAIT_SLOTS; i++) {
    const uint64_t t = __atomic_load_n(&g_ps4_wait_slots[i].since_ns, __ATOMIC_ACQUIRE);
    if (!t || t > now_ns || now_ns - t < older_than_ns) continue;
    // insertion sort, oldest first
    size_t j = m++;
    while (j > 0 && since[j - 1] > t) {
      since[j] = since[j - 1];
      idx[j] = idx[j - 1];
      j--;
    }
    since[j] = t;
    idx[j] = i;
  }
  size_t used = 0;
  for (size_t k = 0; k < m && k < max_waits; k++) {
    const Ps4WaitSlot *s = &g_ps4_wait_slots[idx[k]];
    char name[PS4_WAIT_NAME];
    memcpy(name, s->thread, sizeof(name));
    name[PS4_WAIT_NAME - 1] = 0;
    const int w = snprintf(out + used, n - used, "%s%s in %s 0x%llx for %llu ms", k ? "; " : "", name,
                           s->site ? s->site : "?", (unsigned long long)s->arg,
                           (unsigned long long)((now_ns - since[k]) / 1000000ull));
    if (w < 0 || (size_t)w >= n - used) {
      used = n - 1;
      break;
    }
    used += (size_t)w;
  }
  if (m > max_waits && used + 1 < n) snprintf(out + used, n - used, "; +%zu more", m - max_waits);
  return m;
}

// PS4_STALL_WATCHDOG=<ms>: unset or not a number = 10000 (on by default: one dump per stall costs nothing
// until a stall); 0 = off; otherwise the threshold in ms.
static inline long ps4_stall_watchdog_ms(const char *word) {
  if (!word || !*word) return 10000;
  char *end = NULL;
  const long v = strtol(word, &end, 10);
  if (end == word || *end || v < 0) return 10000;
  return v;
}

// One dump per stall: due when frames have been shown (last_present_ns != 0), none for more than
// threshold_ns, and this stall (identified by its last present) was not reported yet.
static inline int ps4_stall_dump_due(uint64_t now_ns, uint64_t last_present_ns, uint64_t threshold_ns,
                                     uint64_t reported_for) {
  return threshold_ns && last_present_ns && now_ns > last_present_ns && now_ns - last_present_ns > threshold_ns &&
         reported_for != last_present_ns;
}

// Host stack of a stopped thread from its frame chain (arm64: [fp] = caller's fp, [fp + 8] = return
// address): pcs[0] = pc, pcs[1] = lr (when not 0), then the return addresses, innermost first. rd reads
// target memory (0 on success); the walk stops at a misaligned, zero or non-increasing fp, a zero return
// address or a failed read. Returns the number of pcs written.
typedef int (*ps4_stack_read_fn)(uint64_t addr, void *out, size_t n);
static inline int ps4_stack_walk(uint64_t pc, uint64_t lr, uint64_t fp, ps4_stack_read_fn rd, uint64_t *pcs, int max) {
  int np = 0;
  if (max <= 0) return 0;
  pcs[np++] = pc;
  if (lr && np < max) pcs[np++] = lr;
  int first = 1;
  while (np < max && fp && !(fp & 15)) {
    uint64_t frame[2];
    if (rd(fp, frame, sizeof(frame)) != 0 || !frame[1]) break;
    // a leaf that pushed its frame has [fp + 8] == lr: listed once
    if (!(first && lr && frame[1] == lr)) pcs[np++] = frame[1];
    first = 0;
    if (frame[0] <= fp) break;
    fp = frame[0];
  }
  return np;
}

#ifdef __cplusplus
}
#endif
