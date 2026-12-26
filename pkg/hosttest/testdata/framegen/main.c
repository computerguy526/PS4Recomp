// SPDX-License-Identifier: GPL-2.0-or-later
// Host test of the frame generation policy (pkg/runtime/modules/libSceVideoOut/ps4_framegen.h): words, working
// size, pyramid, the presentation plan on fixed and fast displays, the flip-rate floor, the interpolator history
// (cuts, warm-up, frames shown as they are), the 10 s line and the dump word.
#include <stdio.h>
#include <string.h>
#include "ps4_framegen.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                               \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)
#define NEAR(a, b) (fabs((a) - (b)) < 1e-9)

static const double V60 = 1.0 / 60.0, V120 = 1.0 / 120.0;

static void words(void) {
    ps4_fg_words w = ps4_fg_parse(NULL, NULL, NULL, NULL);
    CHECK(w.on == 0 && w.lines == 720 && NEAR(w.min_ms, 45.0) && w.log);
    w = ps4_fg_parse("1", "540", "30", "0");
    CHECK(w.on == 1 && w.lines == 540 && NEAR(w.min_ms, 30.0) && !w.log);
    w = ps4_fg_parse("yes", "2000", "-1", "1"); // unknown on, out-of-range lines/ms -> defaults
    CHECK(w.on == 0 && w.lines == 720 && NEAR(w.min_ms, 45.0) && w.log);
    w = ps4_fg_parse("1", "720x", "4o", NULL);
    CHECK(w.on == 1 && w.lines == 720 && NEAR(w.min_ms, 45.0));
}

static void size(void) {
    unsigned w = 0, h = 0;
    CHECK(ps4_fg_size(1920, 1080, 720, &w, &h) && w == 1280 && h == 720);
    CHECK(ps4_fg_size(1280, 720, 1080, &w, &h) && w == 1280 && h == 720); // never larger than the picture
    CHECK(ps4_fg_size(1920, 1080, 540, &w, &h) && w == 960 && h == 540);
    CHECK(ps4_fg_size(1921, 1081, 721, &w, &h) && (w & 1) == 0 && (h & 1) == 0);
    CHECK(!ps4_fg_size(0, 1080, 720, &w, &h));
    CHECK(!ps4_fg_size(8, 8, 720, &w, &h));
    unsigned lw, lh;
    ps4_fg_level_size(1280, 720, 1, &lw, &lh);
    CHECK(lw == 640 && lh == 360);
    ps4_fg_level_size(1280, 720, 4, &lw, &lh);
    CHECK(lw == 80 && lh == 45);
    ps4_fg_level_size(1279, 719, 4, &lw, &lh); // rounded up
    CHECK(lw == 80 && lh == 45);
    int r, win;
    ps4_fg_level_search(4, &r, &win);
    CHECK(r == 3 && win == 2);
    ps4_fg_level_search(1, &r, &win);
    CHECK(r == 1 && win == 1);
}

static void plan60(void) {
    ps4_fg_words w = ps4_fg_parse("1", NULL, NULL, NULL);
    // 20 fps on 60 Hz: k = 3 -> generated after 1 refresh, real after 2 more
    ps4_fg_plan p = ps4_fg_plan_frame(&w, 0.050, V60, 2 * V60);
    CHECK(p.generate && p.k == 3 && NEAR(p.gen_min_s, V60) && NEAR(p.real_min_s, 2 * V60) && !p.cut);
    // 15 fps: k = 4 -> 2 + 2 (30 shown, even)
    p = ps4_fg_plan_frame(&w, 0.0667, V60, 2 * V60);
    CHECK(p.generate && p.k == 4 && NEAR(p.gen_min_s, 2 * V60) && NEAR(p.real_min_s, 2 * V60));
    // jittered 20 fps (48 ms) still k = 3
    p = ps4_fg_plan_frame(&w, 0.048, V60, 0);
    CHECK(p.generate && p.k == 3);
    // 30 fps: k = 2, under 45 ms -> shown as it is, the pacing's duration kept
    p = ps4_fg_plan_frame(&w, 0.0333, V60, 2 * V60);
    CHECK(!p.generate && p.k == 2 && NEAR(p.real_min_s, 2 * V60));
    // off: never
    ps4_fg_words off = ps4_fg_parse("0", NULL, NULL, NULL);
    p = ps4_fg_plan_frame(&off, 0.050, V60, 2 * V60);
    CHECK(!p.generate && NEAR(p.real_min_s, 2 * V60));
    // unknown refresh = 60 Hz
    p = ps4_fg_plan_frame(&w, 0.050, 0, 0);
    CHECK(p.generate && p.k == 3 && NEAR(p.gen_min_s, V60));
    // a 4-refresh flip-rate floor on a 3-refresh frame: the real frame waits for the rest
    p = ps4_fg_plan_frame(&w, 0.050, V60, 4 * V60);
    CHECK(p.generate && NEAR(p.gen_min_s + p.real_min_s, 4 * V60));
    // min_ms lowered to 30: 30 fps frames are doubled to 60
    ps4_fg_words w30 = ps4_fg_parse("1", NULL, "30", NULL);
    p = ps4_fg_plan_frame(&w30, 0.0333, V60, 2 * V60);
    CHECK(p.generate && p.k == 2 && NEAR(p.gen_min_s, V60) && NEAR(p.real_min_s, V60));
}

static void plan120(void) {
    ps4_fg_words w = ps4_fg_parse("1", NULL, NULL, NULL);
    // 20 fps on ProMotion 120: k = 6 -> 3 + 3 (40 shown, even)
    ps4_fg_plan p = ps4_fg_plan_frame(&w, 0.050, V120, 0);
    CHECK(p.generate && p.k == 6 && NEAR(p.gen_min_s, 3 * V120) && NEAR(p.real_min_s, 3 * V120));
    // 22 fps (45.5 ms): k = 5 -> 2 + 3
    p = ps4_fg_plan_frame(&w, 0.0455, V120, 0);
    CHECK(p.generate && p.k == 5 && NEAR(p.gen_min_s, 2 * V120) && NEAR(p.real_min_s, 3 * V120));
}

static void cuts(void) {
    ps4_fg_words w = ps4_fg_parse("1", NULL, NULL, NULL);
    ps4_fg_plan p = ps4_fg_plan_frame(&w, 0, V60, V60); // first frame
    CHECK(p.cut && !p.generate && NEAR(p.real_min_s, V60));
    p = ps4_fg_plan_frame(&w, 0.300, V60, 0); // a load stall
    CHECK(p.cut && !p.generate);
    p = ps4_fg_plan_frame(&w, 0.200, V60, 0); // 12 refreshes: no cut, but nothing generated
    CHECK(!p.cut && !p.generate && p.k == 12);
}

static void history(void) {
    ps4_fg_history h = {0, 0};
    int reset;
    CHECK(!ps4_fg_history_frame(&h, 1, 1, &reset) && !reset); // first frame: nothing before it
    CHECK(ps4_fg_history_frame(&h, 0, 1, &reset) && reset);   // first evaluation resets the interpolator
    CHECK(!ps4_fg_history_showable(&h));
    CHECK(ps4_fg_history_frame(&h, 0, 1, &reset) && !reset);
    CHECK(ps4_fg_history_frame(&h, 0, 1, &reset) && !reset);
    CHECK(!ps4_fg_history_showable(&h)); // 3 warm-up evaluations
    CHECK(!ps4_fg_history_frame(&h, 0, 0, &reset) && !reset); // a fast frame: ring only, history kept
    CHECK(ps4_fg_history_frame(&h, 0, 1, &reset) && !reset);
    CHECK(ps4_fg_history_showable(&h));
    // a cut starts over: no previous frame, then a reset and the warm-up again
    CHECK(!ps4_fg_history_frame(&h, 1, 1, &reset));
    CHECK(ps4_fg_history_frame(&h, 0, 1, &reset) && reset && !ps4_fg_history_showable(&h));
    // fast frames only after a cut: never an evaluation, never a reset
    ps4_fg_history f = {0, 0};
    for (int i = 0; i < 5; i++) CHECK(!ps4_fg_history_frame(&f, i == 0, 0, &reset) && !reset);
    CHECK(f.evals == 0 && f.frames == 2);
}

static void line(void) {
    ps4_fg_interval iv;
    memset(&iv, 0, sizeof iv);
    iv.real = 200;
    iv.generated = 190;
    iv.warmup = 3;
    iv.fast = 7;
    iv.gpu_ms[0] = 4.0;
    iv.gpu_ms[1] = 2.0;
    iv.gpu_ms[2] = 3.0;
    iv.gpu_n = 3;
    char buf[384];
    ps4_fg_format_line(&iv, 10.0, 55.2, buf, sizeof buf);
    CHECK(strstr(buf, "200 real, 190 generated (39.0 shown/s)") != NULL);
    CHECK(strstr(buf, "GPU 3.00 ms median, 4.00 max (3 samples); 55.2 MiB") != NULL);
    memset(&iv, 0, sizeof iv);
    ps4_fg_format_line(&iv, 0, 0, buf, sizeof buf); // empty, no division by zero
    CHECK(strstr(buf, "(0.0 shown/s)") != NULL);
}

static void dump(void) {
    char d[64];
    double skip;
    long n;
    CHECK(ps4_fg_dump_parse("/tmp/x:30:12", d, sizeof d, &skip, &n) && !strcmp(d, "/tmp/x") && NEAR(skip, 30) && n == 12);
    CHECK(ps4_fg_dump_parse("/a:b/c:1.5:2", d, sizeof d, &skip, &n) && !strcmp(d, "/a:b/c") && NEAR(skip, 1.5) && n == 2);
    CHECK(!ps4_fg_dump_parse("/tmp/x:30", d, sizeof d, &skip, &n));
    CHECK(!ps4_fg_dump_parse("/tmp/x:30:0", d, sizeof d, &skip, &n));
    CHECK(!ps4_fg_dump_parse(":30:2", d, sizeof d, &skip, &n));
    CHECK(!ps4_fg_dump_parse(NULL, d, sizeof d, &skip, &n));
    char small[4];
    CHECK(!ps4_fg_dump_parse("/tmp/x:1:1", small, sizeof small, &skip, &n));
}

int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "words")) words();
    else if (!strcmp(c, "size")) size();
    else if (!strcmp(c, "plan-60hz")) plan60();
    else if (!strcmp(c, "plan-120hz")) plan120();
    else if (!strcmp(c, "cuts")) cuts();
    else if (!strcmp(c, "history")) history();
    else if (!strcmp(c, "line")) line();
    else if (!strcmp(c, "dump")) dump();
    else {
        fprintf(stderr, "unknown case %s\n", c);
        return 2;
    }
    if (fails) return 1;
    printf("PASS %s\n", c);
    return 0;
}
