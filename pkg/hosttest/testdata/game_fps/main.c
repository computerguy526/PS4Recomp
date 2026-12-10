// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host test of PS4_GAME_FPS (ps4_game_fps.h), driven by game_fps_test.go: one case per run, named by
// argv[1]; prints PASS or FAIL lines, exits non-zero on failure. The guest memory, its "code" and the
// engine's variables are made up here.
#include "ps4_game_fps.h"

#include <math.h>

static int g_fail;

#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
            g_fail = 1;                                                                            \
        }                                                                                          \
    } while (0)

enum { CODE = 0x100, OBJ = 0x400, VALUE = OBJ + 0xd0, PTR = OBJ + 0x60, SCREEN_PTR = 0x600, SCREEN = 0x700, STEPS = 0x620 };

static uint8_t g_mem[0x1000];
static uint64_t g_mapped = sizeof(g_mem);
static int g_writes;

static bool mem_read(void *arg, uint64_t addr, void *out, size_t n) {
    (void)arg;
    if (addr + n > g_mapped) return false;
    memcpy(out, g_mem + addr, n);
    return true;
}

static void mem_write32(void *arg, uint64_t addr, uint32_t v) {
    (void)arg;
    CHECK(addr == VALUE || addr == SCREEN + 0x28, "a write to %#llx", (unsigned long long)addr);
    memcpy(g_mem + addr, &v, 4);
    g_writes++;
}

static const ps4_game_fps_mem kMem = {mem_read, mem_write32, NULL};
static ps4_game_fps_site g_site;
static ps4_game_fps g_fps;
static uint64_t g_now = 5000000000ull;

static void put32(uint64_t a, uint32_t v) { memcpy(g_mem + a, &v, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(g_mem + a, &v, 8); }
static void putf(uint64_t a, float v) { memcpy(g_mem + a, &v, 4); }
static uint32_t get32(uint64_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return v; }
static float getf(uint64_t a) { float v; memcpy(&v, g_mem + a, 4); return v; }

static void setup(const char *step, const char *ab) {
    for (int i = 0; i < 0x100; i++) g_mem[CODE + i] = (uint8_t)(i * 37 + 11);
    g_site = (ps4_game_fps_site){.name = "test", .target_obj = OBJ, .target_obj_size = 0x100, .target_ptr = PTR,
                                 .rate_obj_ptr = SCREEN_PTR, .rate_off = 0x28, .steps = STEPS};
    for (int i = 0; i < PS4_GAME_FPS_CHECKS; i++) {
        const uint32_t len = 6 + 8 * (uint32_t)i;
        g_site.check[i] = (ps4_game_fps_check){CODE + 0x30 * (uint64_t)i, len, ps4_game_fps_fnv(g_mem + CODE + 0x30 * i, len)};
    }
    put64(PTR, VALUE);
    put32(VALUE, PS4_TARGET_30);
    put64(SCREEN_PTR, SCREEN);
    putf(SCREEN + 0x28, PS4_RATE_30);
    CHECK(ps4_game_fps_init(&g_fps, "60", step, ab), "60 is on");
}

static void flip(double ms) {
    g_now += (uint64_t)(ms * 1e6);
    ps4_game_fps_flip(&g_fps, &kMem, &g_site, 1, g_now);
}

static void case_settings(void) {
    ps4_game_fps g;
    CHECK(!ps4_game_fps_init(&g, NULL, NULL, NULL), "unset is off");
    CHECK(!ps4_game_fps_init(&g, "", NULL, NULL), "empty is off");
    CHECK(!ps4_game_fps_init(&g, "0", "real", NULL), "0 is off");
    CHECK(!ps4_game_fps_init(&g, "30", NULL, NULL), "30 is off");
    CHECK(!ps4_game_fps_init(&g, "120", NULL, NULL), "120 is refused");
    CHECK(ps4_game_fps_init(&g, "60", NULL, NULL) && !g.step_real && !g.ab_s, "60: fixed step");
    CHECK(ps4_game_fps_init(&g, "60", "real", "15") && g.step_real && g.ab_s == 15, "60, real, 15 s");
    CHECK(ps4_game_fps_init(&g, "60", "x", NULL) && !g.step_real, "an unknown step is fixed");
}

static void refused(const char *what) {
    const int before = g_writes;
    for (int i = 0; i < 5; i++) flip(16.7);
    CHECK(g_fps.state == PS4_GAME_FPS_REFUSED, "%s: not refused", what);
    CHECK(g_writes == before, "%s: something was written", what);
}

static void case_code_differs(void) {
    setup(NULL, NULL);
    g_mem[CODE + 0x30 * 2 + 3] ^= 1;
    refused("one bit of the code differs");
    g_mem[CODE + 0x30 * 2 + 3] ^= 1; // a refusal is for good
    refused("the code is right again");
}

// Every single byte of every checked place counts.
static void case_every_byte(void) {
    setup(NULL, NULL);
    CHECK(ps4_game_fps_site_matches(&g_site, &kMem), "the code matches");
    for (int i = 0; i < PS4_GAME_FPS_CHECKS; i++)
        for (uint32_t k = 0; k < g_site.check[i].len; k++) {
            uint8_t *p = g_mem + g_site.check[i].addr + k;
            *p ^= 0x80;
            CHECK(!ps4_game_fps_site_matches(&g_site, &kMem), "check %d, byte %u", i, k);
            *p ^= 0x80;
        }
    g_site.check[1].len = 0;
    CHECK(!ps4_game_fps_site_matches(&g_site, &kMem), "an empty check matches nothing");
    g_site.check[1].len = PS4_GAME_FPS_CHECK_MAX + 1;
    CHECK(!ps4_game_fps_site_matches(&g_site, &kMem), "a check that is too long matches nothing");
}

static void case_unmapped(void) {
    setup(NULL, NULL);
    g_mapped = CODE + 8; // another, smaller executable
    refused("the code is not mapped");
}

static void case_waits(void) {
    setup(NULL, NULL);
    put64(PTR, 0); // the engine has not constructed the variable
    for (int i = 0; i < 100; i++) flip(16.7);
    CHECK(g_fps.state == PS4_GAME_FPS_WAITING && !g_writes, "waiting, nothing written");
    put64(PTR, VALUE);
    put32(VALUE, 0); // constructed, the options are not read
    flip(16.7);
    CHECK(get32(VALUE) == 0 && !g_writes, "the start value is left alone");
    put32(VALUE, PS4_TARGET_30);
    flip(16.7);
    CHECK(get32(VALUE) == PS4_TARGET_60, "60 once the options are read");
}

static void case_sets_60(void) {
    setup(NULL, NULL);
    for (int i = 0; i < 50; i++) flip(16.7);
    CHECK(get32(VALUE) == PS4_TARGET_60, "target %u", get32(VALUE));
    CHECK(g_writes == 1, "%d writes, want one", g_writes);
    CHECK(getf(SCREEN + 0x28) == PS4_RATE_30, "the frame rate number is the engine's to change");
}

static void case_options_again(void) {
    setup(NULL, NULL);
    flip(16.7);
    put32(VALUE, PS4_TARGET_30); // the options menu
    flip(16.7);
    CHECK(get32(VALUE) == PS4_TARGET_60 && g_writes == 2, "60 again after the options");
}

static void case_other_values(void) {
    setup("real", NULL);
    flip(16.7);
    for (uint32_t v = 0; v <= PS4_TARGET_MAX; v += 3) { // unlocked, 20 fps: the title's business
        put32(VALUE, v);
        flip(16.7);
        CHECK(get32(VALUE) == v, "%u became %u", v, get32(VALUE));
    }
}

static void case_bad_value(void) {
    setup(NULL, NULL);
    put32(VALUE, 4);
    refused("a target of 4");
}

static void case_bad_pointer(void) {
    setup(NULL, NULL);
    put64(PTR, OBJ + 0x100);
    refused("a value outside its object");
    setup(NULL, NULL);
    put64(PTR, VALUE + 2);
    refused("a misaligned value");
    setup(NULL, NULL);
    put64(PTR, ~0ull - 1);
    refused("a wild pointer");
}

static void case_step_fixed(void) {
    setup(NULL, NULL);
    flip(22);
    putf(SCREEN + 0x28, PS4_RATE_60);
    for (int i = 0; i < 60; i++) flip(22);
    CHECK(getf(SCREEN + 0x28) == PS4_RATE_60, "the fixed step is left as the engine has it");
}

static void case_step_real(void) {
    setup("real", NULL);
    flip(22.2);
    CHECK(getf(SCREEN + 0x28) == PS4_RATE_30, "not before the engine is at 60");
    putf(SCREEN + 0x28, PS4_RATE_60);
    for (int i = 0; i < 100; i++) flip(22.2);
    CHECK(fabsf(getf(SCREEN + 0x28) - 45.0f) < 0.2f, "45 fps: step 1/%.2f", getf(SCREEN + 0x28));
    for (int i = 0; i < 100; i++) flip(50);
    CHECK(getf(SCREEN + 0x28) == PS4_RATE_LEAST, "20 fps: step 1/%.2f, the 30 fps one", getf(SCREEN + 0x28));
    for (int i = 0; i < 100; i++) flip(16.683);
    CHECK(getf(SCREEN + 0x28) == PS4_RATE_60, "60 fps: step 1/%.2f", getf(SCREEN + 0x28));
    for (int i = 0; i < 100; i++) flip(22.2);
    flip(5000); // a loading screen does not count
    CHECK(fabsf(getf(SCREEN + 0x28) - 45.0f) < 0.2f, "after a hitch: step 1/%.2f", getf(SCREEN + 0x28));
    const float rate = 19.98f; // the engine's own change is not overwritten
    putf(SCREEN + 0x28, rate);
    flip(22.2);
    CHECK(getf(SCREEN + 0x28) == rate, "the engine's own rate stays");
}

// Back at 30 fps the physics must not keep a 60 fps (or 45 fps) step.
static void case_step_real_30(void) {
    setup("real", "10");
    flip(22.2);
    putf(SCREEN + 0x28, PS4_RATE_60);
    for (int i = 0; i < 100; i++) flip(22.2);
    CHECK(get32(VALUE) == PS4_TARGET_60, "the first 10 s: 60");
    flip(9000);
    CHECK(get32(VALUE) == PS4_TARGET_30, "then 30");
    CHECK(getf(SCREEN + 0x28) == PS4_RATE_30, "step 1/%.2f, want the 30 fps one", getf(SCREEN + 0x28));
    for (int i = 0; i < 30; i++) flip(33.3);
    CHECK(getf(SCREEN + 0x28) == PS4_RATE_30, "and it stays");
}

// The built-in table: complete entries, and no entry matches memory that holds something else.
static void case_sites(void) {
    memset(g_mem, 0, sizeof(g_mem));
    for (size_t k = 0; k < sizeof(kPs4GameFpsSites) / sizeof(kPs4GameFpsSites[0]); k++) {
        const ps4_game_fps_site *s = &kPs4GameFpsSites[k];
        for (int i = 0; i < PS4_GAME_FPS_CHECKS; i++)
            CHECK(s->check[i].addr && s->check[i].len >= 4 && s->check[i].len <= PS4_GAME_FPS_CHECK_MAX && s->check[i].fnv,
                  "site %zu check %d", k, i);
        CHECK(s->target_ptr >= s->target_obj && s->target_ptr < s->target_obj + s->target_obj_size, "site %zu: pointer", k);
        CHECK(s->rate_obj_ptr && !(s->rate_off & 3), "site %zu: rate", k);
        CHECK(!ps4_game_fps_site_matches(s, &kMem), "site %zu matches empty memory", k);
    }
}

static const struct {
    const char *name;
    void (*fn)(void);
} kCases[] = {
    {"settings", case_settings},         {"code-differs", case_code_differs}, {"every-byte", case_every_byte},
    {"unmapped", case_unmapped},         {"waits", case_waits},               {"sets-60", case_sets_60},
    {"options-again", case_options_again}, {"other-values", case_other_values}, {"bad-value", case_bad_value},
    {"bad-pointer", case_bad_pointer},   {"step-fixed", case_step_fixed},     {"step-real", case_step_real},
    {"step-real-30", case_step_real_30}, {"sites", case_sites},
};

int main(int argc, char **argv) {
    // "real <image>": do the built-in checks match this executable image? (by hand; not in the Go test)
    if (argc == 3 && !strcmp(argv[1], "image")) {
        FILE *f = fopen(argv[2], "rb");
        if (!f) return 2;
        for (size_t k = 0; k < sizeof(kPs4GameFpsSites) / sizeof(kPs4GameFpsSites[0]); k++)
            for (int i = 0; i < PS4_GAME_FPS_CHECKS; i++) {
                const ps4_game_fps_check *c = &kPs4GameFpsSites[k].check[i];
                uint8_t b[PS4_GAME_FPS_CHECK_MAX];
                const bool ok = !fseek(f, (long)c->addr, SEEK_SET) && fread(b, 1, c->len, f) == c->len &&
                                ps4_game_fps_fnv(b, c->len) == c->fnv;
                printf("%s check %d: %s\n", kPs4GameFpsSites[k].name, i, ok ? "match" : "DIFFERENT");
                g_fail |= !ok;
            }
        fclose(f);
        return g_fail;
    }
    if (argc != 2) {
        fprintf(stderr, "usage: %s <case> | image <file>\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); i++) {
        if (strcmp(argv[1], kCases[i].name) != 0) continue;
        kCases[i].fn();
        if (!g_fail) printf("PASS %s\n", argv[1]);
        return g_fail;
    }
    fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
