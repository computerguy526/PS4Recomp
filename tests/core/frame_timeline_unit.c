// Unit test of the frame timeline writer (pkg/runtime/core/ps4_frame_timeline.c): path rules, the
// file it writes, and per-thread samples of a busy thread. No game, no GPU.
#include "ps4_frame_timeline.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c, what) do { if (c) printf("PASS %s\n", what); else { printf("FAIL %s\n", what); fails++; } } while (0)

static volatile int g_stop;
static void *spin(void *a) {
    (void)a;
    pthread_setname_np("busy test thread");
    volatile unsigned long x = 0;
    while (!g_stop) x++;
    return NULL;
}

int main(void) {
    char b[256];
    CHECK(ps4_ab_what_match(NULL, "even") && ps4_ab_what_match("", "even"), "AB_WHAT unset = even");
    CHECK(!ps4_ab_what_match(NULL, "spin") && !ps4_ab_what_match(NULL, "upscale"), "AB_WHAT unset: not spin/upscale");
    CHECK(ps4_ab_what_match("spin", "spin") && !ps4_ab_what_match("spin", "even"), "AB_WHAT=spin toggles only spin");
    CHECK(ps4_ab_what_match("upscale", "upscale") && !ps4_ab_what_match("upscale", "even"), "AB_WHAT=upscale: not even");
    CHECK(!ps4_ab_what_match("none", "even") && !ps4_ab_what_match("none", "spin"), "AB_WHAT=none toggles nothing");
    ps4_tl_resolve_path(NULL, "/r/frames", b, sizeof b);
    CHECK(!b[0], "unset = off");
    ps4_tl_resolve_path("0", "/r/frames", b, sizeof b);
    CHECK(!b[0], "0 = off");
    ps4_tl_resolve_path("1", "/runs/x/frames", b, sizeof b);
    CHECK(!strcmp(b, "/runs/x/timeline.txt"), "1 = run dir (frames' parent)");
    ps4_tl_resolve_path("1", "/runs/x/frames/", b, sizeof b);
    CHECK(!strcmp(b, "/runs/x/timeline.txt"), "trailing slash");
    ps4_tl_resolve_path("1", NULL, b, sizeof b);
    CHECK(!strcmp(b, "timeline.txt"), "1 without dumps = cwd");
    ps4_tl_resolve_path("/tmp/a.txt", "/r/frames", b, sizeof b);
    CHECK(!strcmp(b, "/tmp/a.txt"), "explicit path");

    char path[] = "/tmp/ps4tlXXXXXX";
    int fd = mkstemp(path);
    close(fd);
    setenv("PS4_FRAME_TIMELINE", path, 1);
    setenv("PS4_FRAME_TIMELINE_SAMPLE_MS", "20", 1);
    CHECK(ps4_tl_enabled(), "enabled with a path");
    pthread_t t;
    pthread_create(&t, NULL, spin, NULL);
    const double t0 = ps4_tl_now_ms();
    ps4_tl_printf("F %d %.3f\n", 7, t0);
    usleep(300000);
    g_stop = 1;
    pthread_join(t, NULL);
    ps4_tl_printf("P %d\n", 7);
    usleep(1100000);
    ps4_tl_printf("P %d\n", 8); // flushed (> 1 s since the last flush)
    FILE *f = fopen(path, "r");
    char line[512];
    int h = 0, fl = 0, busy = 0;
    double busy_ms = 0;
    while (f && fgets(line, sizeof line, f)) {
        if (!strncmp(line, "H 1 start", 9)) h++;
        if (!strncmp(line, "F 7 ", 4)) fl++;
        if (line[0] == 'T' && strstr(line, "busy_test_thread")) {
            busy++;
            double tt, ms;
            unsigned long long tid;
            if (sscanf(line, "T %lf %llu %lf", &tt, &tid, &ms) == 3) busy_ms += ms;
        }
    }
    if (f) fclose(f);
    CHECK(h == 1 && fl == 1, "header and record written");
    CHECK(busy >= 2, "busy thread sampled (name with spaces -> _)");
    CHECK(busy_ms > 50 && busy_ms < 400, "busy thread CPU counted (<= 300 ms wall)");
    printf("(busy samples %d, %.0f ms)\n", busy, busy_ms);
    unlink(path);
    printf("frame_timeline_unit: %d failed\n", fails);
    return fails != 0;
}
