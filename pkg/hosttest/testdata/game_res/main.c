// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host test of PS4_GAME_RES (ps4_game_res.h), driven by game_res_test.go: one case per run, named by
// argv[1]; prints PASS or FAIL lines, exits non-zero on failure. The guest memory, its "code", stack
// and variables are made up here.
#include "ps4_game_res.h"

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

enum { CODE = 0x100, WISH = 0x600, SCREEN_PTR = 0x610, SCREEN = 0x700, STACK = 0x800, SIZES = 0x900, RET = CODE + 5, OTHER_RET = CODE + 0x45 };

static uint8_t g_mem[0x1000];
static uint64_t g_mapped = sizeof(g_mem);
static int g_writes;

static bool mem_read(void *arg, uint64_t addr, void *out, size_t n) {
    (void)arg;
    if (addr > g_mapped || n > g_mapped - addr) return false;
    memcpy(out, g_mem + addr, n);
    return true;
}

static void mem_write32(void *arg, uint64_t addr, uint32_t v) {
    (void)arg;
    CHECK(addr == WISH || addr == SIZES || addr == SIZES + 4, "a write to %#llx", (unsigned long long)addr);
    memcpy(g_mem + addr, &v, 4);
    g_writes++;
}

static const ps4_game_fps_mem kMem = {mem_read, mem_write32, NULL};
static ps4_game_res_site g_site;
static ps4_game_res g_res;
static uint64_t g_now = 5000000000ull;

static void put32(uint64_t a, uint32_t v) { memcpy(g_mem + a, &v, 4); }
static void put64(uint64_t a, uint64_t v) { memcpy(g_mem + a, &v, 8); }
static uint32_t wish(void) { uint32_t v; memcpy(&v, g_mem + WISH, 4); return v; }

static uint32_t get32(uint64_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return v; }

static void setup_res(const char *res, const char *ab) {
    memset(g_mem, 0, sizeof(g_mem));
    for (int i = 0; i < 0x200; i++) g_mem[CODE + i] = (uint8_t)(i * 37 + 11);
    g_site = (ps4_game_res_site){.name = "test", .pro_ret = RET, .wish = WISH, .screen_ptr = SCREEN_PTR, .mode_off = 0x3c};
    for (int i = 0; i < PS4_GAME_RES_CHECKS; i++) {
        const uint32_t len = 20 + 10 * (uint32_t)i;
        g_site.check[i] = (ps4_game_fps_check){CODE + 0x60 * (uint64_t)i, len, ps4_game_fps_fnv(g_mem + CODE + 0x60 * i, len)};
    }
    g_site.sizes = SIZES;
    put32(SIZES, 1600), put32(SIZES + 4, 900), put32(SIZES + 8, 1920), put32(SIZES + 12, 1080);
    put64(SCREEN_PTR, SCREEN);
    put32(SCREEN + 0x3c, PS4_RES_1080);
    g_writes = 0;
    CHECK(ps4_game_res_init(&g_res, res, ab), "%s is on", res);
}

static void setup(const char *ab) { setup_res("900", ab); }

// The guest calls sceKernelIsNeoMode and the call returns to `ret`.
static bool asks(uint64_t ret) {
    put64(STACK, ret);
    return ps4_game_res_pro_call(&g_res, &kMem, &g_site, 1, STACK);
}

static void flip(double ms) {
    g_now += (uint64_t)(ms * 1e6);
    ps4_game_res_flip(&g_res, &kMem, &g_site, 1, g_now);
}

static void refused(const char *what) {
    const int before = g_writes;
    for (int i = 0; i < 5; i++) flip(33.3);
    CHECK(g_res.state == PS4_GAME_RES_REFUSED, "%s: not refused", what);
    CHECK(g_writes == before, "%s: something was written", what);
    CHECK(!asks(RET), "%s: the title is told it is on a Pro", what);
}

static void case_settings(void) {
    ps4_game_res g;
    CHECK(!ps4_game_res_init(&g, NULL, NULL), "unset is off");
    CHECK(!ps4_game_res_init(&g, "", NULL), "empty is off");
    CHECK(!ps4_game_res_init(&g, "0", NULL), "0 is off");
    CHECK(!ps4_game_res_init(&g, "1080", "10"), "1080 is off");
    CHECK(ps4_game_res_init(&g, "720", NULL) && g.height == 720, "720");
    CHECK(!ps4_game_res_init(&g, "540", NULL), "540 is refused");
    CHECK(!ps4_game_res_init(&g, "720p", NULL), "720p is refused");
    CHECK(!ps4_game_res_init(&g, "900p", NULL), "900p is refused");
    CHECK(ps4_game_res_init(&g, "900", NULL) && !g.ab_s && g.height == 900, "900");
    CHECK(ps4_game_res_init(&g, "900", "15") && g.ab_s == 15, "900, 15 s");
}

// Every other question is answered truthfully: the memory budget, the output buffers, the options.
static void case_one_call(void) {
    setup(NULL);
    for (uint64_t ret = CODE - 0x40; ret < CODE + 0x200; ret++)
        CHECK(asks(ret) == (ret == RET), "a call that returns to %#llx", (unsigned long long)ret);
    CHECK(asks(RET), "the call again");
    put64(STACK, RET);
    CHECK(!ps4_game_res_pro_call(&g_res, &kMem, &g_site, 1, sizeof(g_mem) - 4), "a stack that is not mapped");
    CHECK(!g_writes, "a question writes nothing");
}

static void case_code_differs(void) {
    setup(NULL);
    g_mem[CODE + 0x60 * 2 + 3] ^= 1;
    CHECK(!asks(RET), "another executable is not told it is on a Pro");
    refused("one bit of the code differs");
    g_mem[CODE + 0x60 * 2 + 3] ^= 1; // a refusal is for good
    refused("the code is right again");
}

// Every single byte of every checked place counts.
static void case_every_byte(void) {
    setup(NULL);
    CHECK(ps4_game_res_site_matches(&g_site, &kMem), "the code matches");
    for (int i = 0; i < PS4_GAME_RES_CHECKS; i++)
        for (uint32_t k = 0; k < g_site.check[i].len; k++) {
            uint8_t *p = g_mem + g_site.check[i].addr + k;
            *p ^= 0x80;
            CHECK(!ps4_game_res_site_matches(&g_site, &kMem), "check %d, byte %u", i, k);
            *p ^= 0x80;
        }
    g_site.check[1].len = 0;
    CHECK(!ps4_game_res_site_matches(&g_site, &kMem), "an empty check matches nothing");
    g_site.check[1].len = PS4_GAME_RES_CHECK_MAX + 1;
    CHECK(!ps4_game_res_site_matches(&g_site, &kMem), "a check that is too long matches nothing");
}

static void case_unmapped(void) {
    setup(NULL);
    g_mapped = CODE + 8; // another, smaller executable
    refused("the code is not mapped");
}

// The smaller targets do not exist (the question was not asked, or only elsewhere): the engine would
// stay at 1080p without a word.
static void case_no_targets(void) {
    setup(NULL);
    asks(OTHER_RET);
    refused("no smaller targets");
}

static void case_sets_900(void) {
    setup(NULL);
    asks(OTHER_RET);
    CHECK(asks(RET), "the call");
    for (int i = 0; i < 50; i++) flip(33.3);
    CHECK(wish() == PS4_RES_900 && g_writes == 1, "wish %u after %d writes, want 1 after one", wish(), g_writes);
    put32(WISH, PS4_RES_NO_WISH); // the engine's settings are set up again
    flip(33.3);
    CHECK(wish() == PS4_RES_900 && g_writes == 2, "900p again");
}

// 900: the size table is never touched.
static void case_900_sizes(void) {
    setup(NULL);
    asks(OTHER_RET);
    asks(RET);
    for (int i = 0; i < 10; i++) flip(33.3);
    CHECK(get32(SIZES) == 1600 && get32(SIZES + 4) == 900 && !g_res.sized, "900 changed the size table");
}

// 720: the table holds 1280x720 from the first question on (the engine reads it after one), the
// 1080p entry stays, and the mode itself is asked for as with 900.
static void case_sets_720(void) {
    setup_res("720", NULL);
    CHECK(!asks(OTHER_RET), "another call is told Pro");
    CHECK(get32(SIZES) == 1280 && get32(SIZES + 4) == 720 && g_res.sized, "after the first question: %ux%u",
          get32(SIZES), get32(SIZES + 4));
    CHECK(get32(SIZES + 8) == 1920 && get32(SIZES + 12) == 1080, "the 1080p entry changed");
    CHECK(asks(RET), "the call");
    for (int i = 0; i < 50; i++) flip(33.3);
    CHECK(wish() == PS4_RES_900 && g_writes == 3, "wish %u after %d writes, want 1 after 3", wish(), g_writes);
    put32(SCREEN + 0x3c, PS4_RES_900);
    flip(33.3);
    CHECK(g_res.mode == PS4_RES_900, "mode seen");
}

// 720 with a table that holds anything else: refused, nothing written, no Pro answer.
static void case_sizes_differ(void) {
    for (int k = 0; k < 4; k++) {
        setup_res("720", NULL);
        put32(SIZES + 4 * (uint64_t)k, get32(SIZES + 4 * (uint64_t)k) + 1);
        CHECK(!asks(RET), "entry %d: told Pro", k);
        CHECK(g_res.state == PS4_GAME_RES_REFUSED && !g_writes && !g_res.sized, "entry %d: not refused or written", k);
        refused("the size table differs");
    }
    setup_res("720", NULL);
    g_site.sizes = sizeof(g_mem) - 8;
    CHECK(!asks(RET) && !g_writes, "a size table that is not mapped");
    setup_res("720", NULL);
    g_site.sizes = 0;
    CHECK(!asks(RET) && !g_writes, "no size table");
}

// A wish of the title itself, or of its command line, is left alone.
static void case_own_wish(void) {
    for (uint32_t v = PS4_RES_900; v <= PS4_RES_1080; v++) {
        setup(NULL);
        asks(RET);
        put32(WISH, v);
        refused("a wish from the start");
        CHECK(wish() == v, "%u became %u", v, wish());
    }
    setup(NULL);
    asks(RET);
    flip(33.3);
    put32(WISH, PS4_RES_1080);
    refused("a wish later on");
    CHECK(wish() == PS4_RES_1080, "it became %u", wish());
}

static void case_bad_value(void) {
    setup(NULL);
    asks(RET);
    put32(WISH, 4);
    refused("a wish of 4");
    setup(NULL);
    asks(RET);
    g_site.wish = sizeof(g_mem) - 2;
    refused("a wish that is not mapped");
}

static void case_in_turn(void) {
    setup("10");
    asks(RET);
    flip(33.3);
    CHECK(wish() == PS4_RES_900, "900p first");
    for (int i = 0; i < 290; i++) flip(33.3);
    CHECK(wish() == PS4_RES_900, "for 10 s");
    for (int i = 0; i < 20; i++) flip(33.3);
    CHECK(wish() == PS4_RES_NO_WISH, "then the title's own");
    for (int i = 0; i < 300; i++) flip(33.3);
    CHECK(wish() == PS4_RES_900 && g_writes == 3, "then 900p again: wish %u, %d writes", wish(), g_writes);
}

static void case_mode_unknown(void) { // the log's source not being there stops nothing
    setup(NULL);
    asks(RET);
    put64(SCREEN_PTR, 0);
    flip(33.3);
    put64(SCREEN_PTR, 0xfffffffffffffff0ull);
    flip(33.3);
    CHECK(wish() == PS4_RES_900 && g_res.mode == 0, "900p without the engine's mode");
}

// The built-in table: complete entries, and no entry matches memory that holds something else.
static void case_sites(void) {
    memset(g_mem, 0, sizeof(g_mem));
    for (size_t k = 0; k < sizeof(kPs4GameResSites) / sizeof(kPs4GameResSites[0]); k++) {
        const ps4_game_res_site *s = &kPs4GameResSites[k];
        for (int i = 0; i < PS4_GAME_RES_CHECKS; i++)
            CHECK(s->check[i].addr && s->check[i].len >= 16 && s->check[i].len <= PS4_GAME_RES_CHECK_MAX && s->check[i].fnv,
                  "site %zu check %d", k, i);
        CHECK(s->pro_ret > s->check[0].addr && s->pro_ret < s->check[0].addr + s->check[0].len,
              "site %zu: the call is inside the first checked place", k);
        CHECK(s->wish && !(s->wish & 3) && s->screen_ptr && !(s->mode_off & 3) && s->sizes && !(s->sizes & 3),
              "site %zu: variables", k);
        CHECK(!ps4_game_res_site_matches(s, &kMem), "site %zu matches empty memory", k);
    }
}

static const struct {
    const char *name;
    void (*fn)(void);
} kCases[] = {
    {"settings", case_settings},     {"one-call", case_one_call},   {"code-differs", case_code_differs},
    {"every-byte", case_every_byte}, {"unmapped", case_unmapped},   {"no-targets", case_no_targets},
    {"sets-900", case_sets_900},     {"own-wish", case_own_wish},   {"bad-value", case_bad_value},
    {"in-turn", case_in_turn},       {"mode-unknown", case_mode_unknown}, {"sites", case_sites},
    {"900-sizes", case_900_sizes},   {"sets-720", case_sets_720},   {"sizes-differ", case_sizes_differ},
};

int main(int argc, char **argv) {
    // "image <file>": do the built-in checks match this executable image? (by hand; not in the Go test)
    if (argc == 3 && !strcmp(argv[1], "image")) {
        FILE *f = fopen(argv[2], "rb");
        if (!f) return 2;
        for (size_t k = 0; k < sizeof(kPs4GameResSites) / sizeof(kPs4GameResSites[0]); k++)
            for (int i = 0; i < PS4_GAME_RES_CHECKS; i++) {
                const ps4_game_fps_check *c = &kPs4GameResSites[k].check[i];
                uint8_t b[PS4_GAME_RES_CHECK_MAX];
                const bool ok = !fseek(f, (long)c->addr, SEEK_SET) && fread(b, 1, c->len, f) == c->len &&
                                ps4_game_fps_fnv(b, c->len) == c->fnv;
                printf("%s check %d: %s\n", kPs4GameResSites[k].name, i, ok ? "match" : "DIFFERENT");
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
