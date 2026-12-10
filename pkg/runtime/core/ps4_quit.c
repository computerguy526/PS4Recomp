// SPDX-License-Identifier: GPL-2.0-or-later
#include "ps4_quit.h"

#include <dirent.h>
#include <dispatch/dispatch.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

bool ps4_quit_may_end(double waited, bool writing, double age) {
  if (waited >= PS4_QUIT_SAVE_CAP_S) return true;
  if (writing) return false;
  return !(age >= 0.0 && age < PS4_QUIT_SAVE_QUIET_S);
}

static void newest_file(const char *dir, int depth, struct timespec *newest, bool *any) {
  DIR *d = opendir(dir);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d)) != NULL) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char path[PATH_MAX];
    const int n = snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
    struct stat st;
    if (n <= 0 || (size_t)n >= sizeof(path) || lstat(path, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      if (depth > 0) newest_file(path, depth - 1, newest, any);
    } else if (S_ISREG(st.st_mode)) {
      const struct timespec t = st.st_mtimespec;
      if (!*any || t.tv_sec > newest->tv_sec || (t.tv_sec == newest->tv_sec && t.tv_nsec > newest->tv_nsec)) *newest = t;
      *any = true;
    }
  }
  closedir(d);
}

double ps4_quit_newest_file_age(const char *dir) {
  struct timespec newest = {0, 0}, now;
  bool any = false;
  if (!dir || !*dir) return -1.0;
  newest_file(dir, 6, &newest, &any);
  if (!any) return -1.0;
  clock_gettime(CLOCK_REALTIME, &now);
  return (double)(now.tv_sec - newest.tv_sec) + (double)(now.tv_nsec - newest.tv_nsec) / 1e9;
}

static double mono_s(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

double ps4_quit_wait_for_saves(const ps4_quit_saves *saves) {
  const double t0 = mono_s();
  bool said = false;
  for (;;) {
    const double waited = mono_s() - t0;
    const bool writing = saves->writing();
    if (ps4_quit_may_end(waited, writing, saves->age())) {
      if (said) fprintf(stderr, "[quit] went on after %.1f s%s\n", waited, writing ? ": the save is still open" : "");
      return waited;
    }
    if (!said) fprintf(stderr, "[quit] waiting for the save to be written\n");
    said = true;
    usleep(50000);
  }
}

static void (*g_term_quit)(int code);

static void *term_thread(void *arg) {
  (void)arg;
  g_term_quit(128 + SIGTERM);
  return NULL;
}

// On the source's queue, one call at a time.
static void term_event(void *source) {
  static bool asked;
  // several signals may have come as one event
  const bool again = asked || dispatch_source_get_data((dispatch_source_t)source) > 1;
  if (again) {
    fprintf(stderr, "[quit] told to end a second time: ending at once\n");
    _exit(128 + SIGTERM);
  }
  asked = true;
  fprintf(stderr, "[quit] told to end (SIGTERM)\n");
  pthread_t t;
  if (pthread_create(&t, NULL, term_thread, NULL) != 0) _exit(128 + SIGTERM);
  pthread_detach(t);
}

void ps4_quit_on_term(void (*quit)(int code)) {
  g_term_quit = quit;
  dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0,
                                               dispatch_queue_create("ps4-quit", DISPATCH_QUEUE_SERIAL));
  if (!s) return; // then SIGTERM ends the process as before
  signal(SIGTERM, SIG_IGN); // the source sees it all the same
  dispatch_set_context(s, s);
  dispatch_source_set_event_handler_f(s, term_event);
  dispatch_resume(s);
}
