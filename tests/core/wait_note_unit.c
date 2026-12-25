// Host test of the wait notes + stall watchdog rules (pkg/runtime/kernel/threading/ps4_wait_note.h): the
// table the default-on stall watchdog reads to name the wait each stuck thread is in. Synthetic data, no game.
// Run: tools/wait_note_unit.sh
#include "ps4_wait_note.h"
#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c)                                                                                                       \
  do {                                                                                                                 \
    if (!(c)) {                                                                                                        \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                     \
      fails++;                                                                                                         \
    }                                                                                                                  \
  } while (0)

static const uint64_t MS = 1000000ull;

static void test_words(void) {
  CHECK(ps4_stall_watchdog_ms(NULL) == 10000); // default on: the load freeze printed nothing (box8 12-25)
  CHECK(ps4_stall_watchdog_ms("") == 10000);
  CHECK(ps4_stall_watchdog_ms("0") == 0);
  CHECK(ps4_stall_watchdog_ms("2500") == 2500);
  CHECK(ps4_stall_watchdog_ms("15s") == 10000);
  CHECK(ps4_stall_watchdog_ms("-3") == 10000);
  CHECK(ps4_stall_watchdog_ms("abc") == 10000);
}

static void test_due(void) {
  const uint64_t th = 10000 * MS;
  CHECK(!ps4_stall_dump_due(100 * th, 0, th, 0));                        // no frame yet
  CHECK(!ps4_stall_dump_due(5 * th, 5 * th - th, th, 0));                // exactly the threshold: not yet
  CHECK(ps4_stall_dump_due(5 * th + 1, 4 * th, th, 0));                  // past it
  CHECK(!ps4_stall_dump_due(5 * th + 1, 4 * th, th, 4 * th));            // this stall already reported
  CHECK(ps4_stall_dump_due(9 * th, 7 * th, th, 4 * th));                 // a later stall
  CHECK(!ps4_stall_dump_due(9 * th, 7 * th, 0, 0));                      // off
  CHECK(!ps4_stall_dump_due(1, 5, th, 0));                               // clock before the present
}

static void clear_table(void) {
  memset((void *)g_ps4_wait_slots, 0, sizeof(g_ps4_wait_slots));
  __atomic_store_n(&g_ps4_wait_lost, 0, __ATOMIC_SEQ_CST);
}

static void test_report(void) {
  clear_table();
  pthread_setname_np("loader");
  const int a = ps4_wait_begin_at("guest cond", 0x1234, 1000 * MS);
  const int b = ps4_wait_begin_at("gnm WaitAll", 812, 500 * MS); // older
  const int c = ps4_wait_begin_at("file read", 7, 39500 * MS);   // younger than the 1 s floor at now=40 s
  CHECK(a >= 0 && b >= 0 && c >= 0 && a != b && b != c && a != c);
  char out[512];
  const size_t n = ps4_wait_report(out, sizeof(out), 40000 * MS, 1000 * MS, 8);
  CHECK(n == 2);
  CHECK(strcmp(out, "loader in gnm WaitAll 0x32c for 39500 ms; loader in guest cond 0x1234 for 39000 ms") == 0);
  if (n != 2) fprintf(stderr, "  report: %s\n", out);
  ps4_wait_end(b);
  CHECK(ps4_wait_report(out, sizeof(out), 40000 * MS, 1000 * MS, 8) == 1);
  CHECK(strstr(out, "guest cond") && !strstr(out, "WaitAll"));
  // max_waits: the rest are counted
  CHECK(ps4_wait_report(out, sizeof(out), 41000 * MS, 0, 1) == 2);
  CHECK(strstr(out, "; +1 more") != NULL);
  // small buffer: truncated, still terminated
  char tiny[16];
  CHECK(ps4_wait_report(tiny, sizeof(tiny), 41000 * MS, 0, 8) == 2);
  CHECK(strlen(tiny) < sizeof(tiny));
  ps4_wait_end(a);
  ps4_wait_end(c);
  CHECK(ps4_wait_report(out, sizeof(out), 41000 * MS, 0, 8) == 0 && out[0] == 0);
  ps4_wait_end(-1); // ignored
  ps4_wait_end(PS4_WAIT_SLOTS);
}

static void test_full(void) {
  clear_table();
  int s[PS4_WAIT_SLOTS];
  for (int i = 0; i < PS4_WAIT_SLOTS; i++) s[i] = ps4_wait_begin_at("x", (uint64_t)i, 1 + (uint64_t)i);
  int distinct = 1;
  for (int i = 0; i < PS4_WAIT_SLOTS; i++) distinct &= s[i] >= 0;
  CHECK(distinct);
  CHECK(ps4_wait_begin_at("y", 0, 5) == -1);
  CHECK(__atomic_load_n(&g_ps4_wait_lost, __ATOMIC_SEQ_CST) == 1);
  ps4_wait_end(s[17]);
  CHECK(ps4_wait_begin_at("y", 0, 5) == s[17]); // a freed slot is reused
  for (int i = 0; i < PS4_WAIT_SLOTS; i++) ps4_wait_end(s[i]);
}

// 8 threads x 20000 begin/end pairs while the main thread reports: no slot is shared, nothing is lost.
static _Atomic int g_bad;
static void *churn(void *arg) {
  char name[16];
  snprintf(name, sizeof(name), "w%ld", (long)(intptr_t)arg);
  pthread_setname_np(name);
  for (int i = 0; i < 20000; i++) {
    const int w = ps4_wait_begin("churn", (uint64_t)(intptr_t)arg);
    if (w < 0) {
      atomic_fetch_add(&g_bad, 1);
      continue;
    }
    if (g_ps4_wait_slots[w].arg != (uint64_t)(intptr_t)arg) atomic_fetch_add(&g_bad, 1);
    ps4_wait_end(w);
  }
  return NULL;
}

static void test_threads(void) {
  clear_table();
  pthread_t th[8];
  for (long i = 0; i < 8; i++) pthread_create(&th[i], NULL, churn, (void *)(intptr_t)(i + 1));
  char out[2048];
  for (int k = 0; k < 2000; k++) ps4_wait_report(out, sizeof(out), ps4_wait_now_ns(), 0, 64);
  for (int i = 0; i < 8; i++) pthread_join(th[i], NULL);
  CHECK(atomic_load(&g_bad) == 0);
  CHECK(__atomic_load_n(&g_ps4_wait_lost, __ATOMIC_SEQ_CST) == 0);
  CHECK(ps4_wait_report(out, sizeof(out), ps4_wait_now_ns(), 0, 64) == 0);
}

// a synthetic frame chain at fake addresses
static uint64_t g_mem[64];
static const uint64_t BASE = 0x10000;
static int rd(uint64_t addr, void *out, size_t n) {
  if (addr < BASE || addr + n > BASE + sizeof(g_mem)) return -1;
  memcpy(out, (const char *)g_mem + (addr - BASE), n);
  return 0;
}

static void test_walk(void) {
  memset(g_mem, 0, sizeof(g_mem));
  // fp0 = BASE+0x40: [prev = BASE+0x80, ret = 0xA1]; BASE+0x80: [BASE+0xC0, 0xA2]; BASE+0xC0: [0, 0xA3]
  g_mem[0x40 / 8] = BASE + 0x80, g_mem[0x48 / 8] = 0xA1;
  g_mem[0x80 / 8] = BASE + 0xC0, g_mem[0x88 / 8] = 0xA2;
  g_mem[0xC0 / 8] = 0, g_mem[0xC8 / 8] = 0xA3;
  uint64_t pcs[8];
  int n = ps4_stack_walk(0x900, 0xA0, BASE + 0x40, rd, pcs, 8);
  CHECK(n == 5 && pcs[0] == 0x900 && pcs[1] == 0xA0 && pcs[2] == 0xA1 && pcs[3] == 0xA2 && pcs[4] == 0xA3);
  // leaf pushed its frame: [fp + 8] == lr is listed once
  n = ps4_stack_walk(0x900, 0xA1, BASE + 0x40, rd, pcs, 8);
  CHECK(n == 4 && pcs[1] == 0xA1 && pcs[2] == 0xA2 && pcs[3] == 0xA3);
  // depth limit
  CHECK(ps4_stack_walk(0x900, 0xA0, BASE + 0x40, rd, pcs, 3) == 3);
  // misaligned / unreadable fp
  CHECK(ps4_stack_walk(0x900, 0xA0, BASE + 0x44, rd, pcs, 8) == 2);
  CHECK(ps4_stack_walk(0x900, 0, 0x5, rd, pcs, 8) == 1);
  CHECK(ps4_stack_walk(0x900, 0, BASE + 0x1000, rd, pcs, 8) == 1);
  // a loop (prev fp not above) ends the walk
  g_mem[0x80 / 8] = BASE + 0x40;
  n = ps4_stack_walk(0x900, 0xA0, BASE + 0x40, rd, pcs, 8);
  CHECK(n == 4);
  CHECK(ps4_stack_walk(0x900, 0xA0, BASE + 0x40, rd, pcs, 0) == 0);
}

int main(void) {
  test_words();
  test_due();
  test_report();
  test_full();
  test_threads();
  test_walk();
  if (fails) {
    fprintf(stderr, "wait_note_unit: %d FAILED\n", fails);
    return 1;
  }
  printf("wait_note_unit: PASS\n");
  return 0;
}
