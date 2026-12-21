// Frame timeline writer and per-thread CPU sampler (ps4_frame_timeline.h).
#include "ps4_frame_timeline.h"

#include "ps4_dump_io.h"
#include "ps4_event_clock.h"
#include <mach/mach.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static pthread_once_t g_tl_once = PTHREAD_ONCE_INIT;
static FILE *g_tl_file;
static pthread_mutex_t g_tl_mu = PTHREAD_MUTEX_INITIALIZER;

double ps4_tl_now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }

void ps4_tl_resolve_path(const char *setting, const char *shot_dir, char *buf, unsigned long n) {
  if (!n) return;
  buf[0] = 0;
  if (!setting || !*setting || !strcmp(setting, "0")) return;
  if (strcmp(setting, "1") != 0) {
    snprintf(buf, n, "%s", setting);
    return;
  }
  if (shot_dir && *shot_dir) {
    // the run dir: the frame-dump dir's parent
    char d[1024];
    snprintf(d, sizeof(d), "%s", shot_dir);
    size_t l = strlen(d);
    while (l > 1 && d[l - 1] == '/') d[--l] = 0;
    char *slash = strrchr(d, '/');
    if (slash && slash != d) *slash = 0;
    else if (slash) d[1] = 0;
    else snprintf(d, sizeof(d), ".");
    snprintf(buf, n, "%s/timeline.txt", d);
  } else {
    snprintf(buf, n, "timeline.txt");
  }
}

// ---- per-thread CPU samples -----------------------------------------------------------------
enum { kTlThreads = 1024 };
static struct {
  uint64_t tid[kTlThreads];
  uint64_t cpu_ns[kTlThreads];
} g_tl_prev;

static uint64_t *prev_slot(uint64_t tid, int *fresh) {
  size_t h = (size_t)(tid * 0x9E3779B97F4A7C15ull) & (kTlThreads - 1);
  for (int k = 0; k < kTlThreads; k++, h = (h + 1) & (kTlThreads - 1)) {
    if (g_tl_prev.tid[h] == tid) {
      *fresh = 0;
      return &g_tl_prev.cpu_ns[h];
    }
    if (!g_tl_prev.tid[h]) {
      g_tl_prev.tid[h] = tid;
      *fresh = 1;
      return &g_tl_prev.cpu_ns[h];
    }
  }
  return NULL;
}

static void sample_threads(void) {
  thread_act_array_t th = NULL;
  mach_msg_type_number_t n = 0;
  if (task_threads(mach_task_self(), &th, &n) != KERN_SUCCESS) return;
  const double t = ps4_tl_now_ms();
  const thread_t self = mach_thread_self();
  char lines[16384];
  size_t used = 0;
  for (mach_msg_type_number_t i = 0; i < n; i++) {
    if (th[i] != self) {
      thread_identifier_info_data_t id;
      mach_msg_type_number_t c1 = THREAD_IDENTIFIER_INFO_COUNT;
      thread_extended_info_data_t ex;
      mach_msg_type_number_t c2 = THREAD_EXTENDED_INFO_COUNT;
      if (thread_info(th[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&id, &c1) == KERN_SUCCESS &&
          thread_info(th[i], THREAD_EXTENDED_INFO, (thread_info_t)&ex, &c2) == KERN_SUCCESS) {
        const uint64_t cpu = ex.pth_user_time + ex.pth_system_time;
        int fresh = 0;
        uint64_t *p = prev_slot(id.thread_id, &fresh);
        if (p) {
          const uint64_t d = fresh || cpu < *p ? 0 : cpu - *p;
          *p = cpu;
          if (d >= 100000) { // >= 0.1 ms
            char name[64];
            snprintf(name, sizeof(name), "%s", ex.pth_name[0] ? ex.pth_name : "-");
            for (char *c = name; *c; c++)
              if (*c == ' ' || *c == '\t' || *c == '\n') *c = '_';
            int w = snprintf(lines + used, sizeof(lines) - used, "T %.3f %llu %.2f %s\n", t,
                             (unsigned long long)id.thread_id, d / 1e6, name);
            if (w > 0 && (size_t)w < sizeof(lines) - used) used += (size_t)w;
            else {
              ps4_tl_printf("%.*s", (int)used, lines);
              used = 0;
            }
          }
        }
      }
    }
    mach_port_deallocate(mach_task_self(), th[i]);
  }
  mach_port_deallocate(mach_task_self(), self);
  vm_deallocate(mach_task_self(), (vm_address_t)th, n * sizeof(thread_t));
  if (used) ps4_tl_printf("%.*s", (int)used, lines);
}

static void *sampler_main(void *arg) {
  const long ms = (long)(intptr_t)arg;
  pthread_setname_np("ps4 timeline");
  for (;;) {
    usleep((useconds_t)(ms * 1000));
    sample_threads();
  }
  return NULL;
}

static void tl_init(void) {
  char path[1200];
  ps4_tl_resolve_path(getenv("PS4_FRAME_TIMELINE"), getenv("PS4_SCREENSHOT_DIR"), path, sizeof(path));
  if (!path[0]) return;
  g_tl_file = ps4_dump_fopen(path, "w");
  if (!g_tl_file) {
    fprintf(stderr, "[timeline] cannot open %s\n", path);
    return;
  }
  setvbuf(g_tl_file, NULL, _IOFBF, 1 << 20);
  fprintf(stderr, "[timeline] frame timeline -> %s\n", path);
  // run: the same moment on the event clock (ps4_event_clock.h: seconds since the process start, the clock of
  // the pad log and long-frame lines)
  const uint64_t start_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  fprintf(g_tl_file, "H 1 start %.3f run %.6f\n", start_ns / 1e6, ps4_event_clock_at_s(start_ns));
  const char *s = getenv("PS4_FRAME_TIMELINE_SAMPLE_MS");
  const long ms = s ? atol(s) : 100;
  if (ms > 0) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_set_qos_class_np(&a, QOS_CLASS_UTILITY, 0);
    pthread_t t;
    pthread_create(&t, &a, sampler_main, (void *)(intptr_t)ms);
    pthread_attr_destroy(&a);
  }
}

int ps4_tl_enabled(void) {
  pthread_once(&g_tl_once, tl_init);
  return g_tl_file != NULL;
}

void ps4_tl_printf(const char *fmt, ...) {
  if (!ps4_tl_enabled()) return;
  va_list ap;
  va_start(ap, fmt);
  pthread_mutex_lock(&g_tl_mu);
  vfprintf(g_tl_file, fmt, ap);
  // flushed about once a second so a killed run keeps most of it
  static double last_flush;
  const double now = ps4_tl_now_ms();
  if (now - last_flush > 1000.0) {
    fflush(g_tl_file);
    last_flush = now;
  }
  pthread_mutex_unlock(&g_tl_mu);
  va_end(ap);
}

// ---- in-run A/B ---------------------------------------------------------------------------------
_Atomic int g_ps4_ab_arm = -1; // read directly by hot paths that must not call out (ps4_frame_timeline.h)
static long ab_frames(void) {
  static long n = -1;
  if (n < 0) {
    const char *s = getenv("PS4_AB_FRAMES");
    long v = s ? atol(s) : 0;
    n = v > 0 ? v : 0;
    if (n) fprintf(stderr, "[ab] in-run A/B: arms alternate every %ld flips (A = off first)\n", n);
  }
  return n;
}

int ps4_ab_arm_of(uint64_t seq) {
  const long n = ab_frames();
  return n ? (int)((seq / (uint64_t)n) & 1) : -1;
}

void ps4_ab_flip(uint64_t seq) { atomic_store(&g_ps4_ab_arm, ps4_ab_arm_of(seq)); }

int ps4_ab_what_match(const char *setting, const char *name) {
  if (!setting || !*setting) setting = "even";
  return name && strcmp(setting, name) == 0;
}

int ps4_ab_what_is(const char *name) { return ps4_ab_what_match(getenv("PS4_AB_WHAT"), name); }

int ps4_ab_arm(void) { return atomic_load(&g_ps4_ab_arm); }
