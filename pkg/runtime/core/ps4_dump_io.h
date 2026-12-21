// Dump / screenshot writers: make the folder first (mkdir -p, 0755), and say so when a file still can not be written.
// PS4_SCREENSHOT_DIR (frames, targets, timeline, gputrace) and PS4_GNM_MSL_DUMP that did not exist made fopen / CGImageDestination fail
// without a word: the run produced nothing and nothing in the log said why. Header only, plain C (also included from .m / .mm).
#ifndef PS4_DUMP_IO_H_
#define PS4_DUMP_IO_H_

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

// mkdir -p dir (0755); true when it exists afterwards. Thread-safe (mkdir/EEXIST is atomic; nothing is shared).
static inline int ps4_mkdir_p(const char *dir) {
    if (!dir || !*dir) return 1;
    char tmp[1100];
    size_t n = strlen(dir);
    if (n >= sizeof(tmp)) return 0;
    memcpy(tmp, dir, n + 1);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0; // trailing slashes
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { *p = '/'; return 0; }
        *p = '/';
    }
    if (mkdir(tmp, 0755) == 0) return 1;
    struct stat st;
    return errno == EEXIST && stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}

// The folder of a file path, made.
static inline int ps4_mkdir_parent(const char *file) {
    char tmp[1100];
    const size_t n = file ? strlen(file) : 0;
    if (!n || n >= sizeof(tmp)) return 0;
    memcpy(tmp, file, n + 1);
    char *slash = strrchr(tmp, '/');
    if (!slash) return 1;
    if (slash == tmp) return 1;
    *slash = 0;
    return ps4_mkdir_p(tmp);
}

static _Atomic unsigned long long g_ps4_dump_failures;

static inline unsigned long long ps4_dump_failures(void) { return atomic_load(&g_ps4_dump_failures); }

// "[ps4-dump] FAILED to write <file>: <reason>": the first 8, then every 256th.
static inline void ps4_dump_report_failure(const char *file, int err) {
    const unsigned long long n = atomic_fetch_add(&g_ps4_dump_failures, 1) + 1;
    if (n <= 8 || n % 256 == 0) fprintf(stderr, "[ps4-dump] FAILED to write %s: %s (failure %llu)\n", file, strerror(err), n);
}

// fopen after making the folder; NULL (reported) when it still fails. The caller prints its "saved" line only for a non-NULL result.
static inline FILE *ps4_dump_fopen(const char *file, const char *mode) {
    if (ps4_mkdir_parent(file)) {
        FILE *f = fopen(file, mode);
        if (f) return f;
    }
    ps4_dump_report_failure(file, errno);
    return NULL;
}

#ifdef __cplusplus
}
#endif
#endif
