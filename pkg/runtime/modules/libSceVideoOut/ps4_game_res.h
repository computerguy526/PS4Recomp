// SPDX-License-Identifier: GPL-2.0-or-later
//
// PS4_GAME_RES=900: a title that draws at 1080p on a base PS4 but carries a 1600x900 mode of its own
// (the Pro's 60 fps mode) is asked for that mode. The engine reads which mode is wanted from one
// variable per frame and then changes its targets, viewports and compute grids by itself; the HUD and
// the display buffers stay at 1080p.
// It makes the smaller versions of its targets only when sceKernelIsNeoMode says "Pro". That one call,
// known by the address it returns to, is answered with yes; every other call gets the true answer, so
// memory budget, output size, options and menus stay those of a base PS4.
// PS4_GAME_RES=720 (for base Macs, e.g. the 8 GB profile): the same mode, but before the engine reads
// the sizes of its sets, the 1600x900 entry of its size table (read once, when the renderer is made)
// is changed to 1280x720; the engine makes that set at 1280x720 and stretches it to the 1080p
// display in its last draw, with the HUD drawn at 1080p as before.
// PS4_GAME_RES_AB=<seconds>: debug, the smaller size and 1080p in turn.
//
// Guards: nothing is answered or written unless the code at the places this relies on is, byte for
// byte, the code it was found in (hashes below); nothing is written unless the smaller targets were
// made, or when the title (or its command line) has a wish of its own.
// Pure C; one caller at a time (ps4_videoout.c has a lock for it).
#ifndef PS4_GAME_RES_H
#define PS4_GAME_RES_H

#include "ps4_game_fps.h" // the checks and the access to guest memory

#define PS4_GAME_RES_CHECKS 5
#define PS4_GAME_RES_CHECK_MAX 128

typedef struct ps4_game_res_site {
    const char *name;
    ps4_game_fps_check check[PS4_GAME_RES_CHECKS];
    uint64_t pro_ret;    // where the one sceKernelIsNeoMode call returns to
    uint64_t wish;       // u32: the mode that is wanted (the values below)
    uint64_t screen_ptr; // pointer to the object with the mode the engine is in, for the log
    uint32_t mode_off;
    uint64_t sizes;      // u32 x4: the smaller set's width, height, then 1920, 1080 (read once at renderer start)
} ps4_game_res_site;

enum { PS4_RES_NO_WISH = 0, PS4_RES_900 = 1, PS4_RES_4K = 2, PS4_RES_1080 = 3 };

static const ps4_game_res_site kPs4GameResSites[] = {
    {
        .name = "CUSA08034",
        .check = {{0x9fa9e, 20, 0xa32abfb1bef06c8aull},  // the question before the smaller targets are made
                  {0x90d1f, 39, 0xa6ed306e9620f6c9ull},  // the per-frame read of the wish
                  {0x956af, 35, 0x3dc732db99705dbdull},  // wish 1 -> the third set of targets
                  {0x9fbdd, 55, 0xc09466dbd3f1de49ull},  // the choice of the set
                  {0x95d8d, 80, 0xad716d2c31b78b6dull}}, // the sizes of the sets
        .pro_ret = 0x9faa3,
        .wish = 0x2ea93a0,
        .screen_ptr = 0x2ed3670,
        .mode_off = 0x3c,
        .sizes = 0xf9f300, // read only by the vmovups at 0x95d8d (checked above), after a sceKernelIsNeoMode
    },
};

typedef enum ps4_game_res_state {
    PS4_GAME_RES_NEW = 0,
    PS4_GAME_RES_KNOWN,   // the code is right
    PS4_GAME_RES_REFUSED, // for good
} ps4_game_res_state;

typedef struct ps4_game_res {
    unsigned ab_s;
    uint32_t height;  // of the smaller set: 900 or 720
    bool sized;       // 720: the size table holds 1280x720
    ps4_game_res_state state;
    const ps4_game_res_site *site;
    const char *why;  // of a refusal
    bool targets;     // the call was answered: the smaller targets exist
    uint32_t wrote;   // the wish last written
    uint32_t mode;    // the engine's mode last seen
    uint64_t writes;
    uint64_t start_ns;
} ps4_game_res;

// Reads the settings. Returns false for "off" (unset, 0 or 1080); anything but 900 or 720 is off with a message.
static inline bool ps4_game_res_init(ps4_game_res *g, const char *res, const char *ab) {
    memset(g, 0, sizeof(*g));
    if (!res || !*res || !strcmp(res, "0") || !strcmp(res, "1080")) return false;
    if (strcmp(res, "900") && strcmp(res, "720")) {
        fprintf(stderr, "[game-res] unknown PS4_GAME_RES=%s (900 or 720; 0 or 1080 = the title's own); ignored\n", res);
        return false;
    }
    g->height = res[0] == '7' ? 720 : 900;
    g->ab_s = ab ? (unsigned)strtoul(ab, NULL, 10) : 0;
    return true;
}

static inline bool ps4_game_res_site_matches(const ps4_game_res_site *s, const ps4_game_fps_mem *m) {
    uint8_t b[PS4_GAME_RES_CHECK_MAX];
    for (int i = 0; i < PS4_GAME_RES_CHECKS; i++) {
        const ps4_game_fps_check *c = &s->check[i];
        if (!c->len || c->len > sizeof(b) || !m->read(m->arg, c->addr, b, c->len) ||
            ps4_game_fps_fnv(b, c->len) != c->fnv)
            return false;
    }
    return true;
}

static inline void ps4_game_res_refuse(ps4_game_res *g, const char *why) {
    g->state = PS4_GAME_RES_REFUSED;
    g->why = why;
    fprintf(stderr, "[game-res] PS4_GAME_RES refused: %s; nothing is changed any more\n", why);
}

static inline bool ps4_game_res_known(ps4_game_res *g, const ps4_game_fps_mem *m, const ps4_game_res_site *sites,
                                      size_t n_sites) {
    if (g->state == PS4_GAME_RES_NEW) {
        for (size_t i = 0; i < n_sites && !g->site; i++)
            if (ps4_game_res_site_matches(&sites[i], m)) g->site = &sites[i];
        if (!g->site) {
            ps4_game_res_refuse(g, "this executable is not one it was made for (the code differs)");
            return false;
        }
        if (g->height == 720) {
            static const uint32_t kOwn[4] = {1600, 900, 1920, 1080};
            uint32_t sz[4];
            if (!g->site->sizes || !m->read(m->arg, g->site->sizes, sz, sizeof(sz)) || memcmp(sz, kOwn, sizeof(sz))) {
                ps4_game_res_refuse(g, "the size table does not hold 1600x900 and 1920x1080");
                return false;
            }
            m->write32(m->arg, g->site->sizes, 1280);
            m->write32(m->arg, g->site->sizes + 4, 720);
            g->sized = true;
            fprintf(stderr, "[game-res] the smaller set is 1280x720 (size table at %#llx)\n",
                    (unsigned long long)g->site->sizes);
        }
        g->state = PS4_GAME_RES_KNOWN;
        fprintf(stderr, "[game-res] %s: the code is as expected%s\n", g->site->name,
                g->ab_s ? (g->sized ? "; 720p and 1080p in turn" : "; 900p and 1080p in turn") : "");
    }
    return g->state == PS4_GAME_RES_KNOWN;
}

// At each sceKernelIsNeoMode, rsp being the guest's stack pointer: is this the one call to answer with yes?
static inline bool ps4_game_res_pro_call(ps4_game_res *g, const ps4_game_fps_mem *m, const ps4_game_res_site *sites,
                                         size_t n_sites, uint64_t rsp) {
    uint64_t ret = 0;
    if (!ps4_game_res_known(g, m, sites, n_sites) || !m->read(m->arg, rsp, &ret, sizeof(ret)) ||
        ret != g->site->pro_ret)
        return false;
    if (!g->targets) fprintf(stderr, "[game-res] the title makes its %s targets\n", g->sized ? "1280x720" : "1600x900");
    return g->targets = true;
}

// Called at every flip.
static inline void ps4_game_res_flip(ps4_game_res *g, const ps4_game_fps_mem *m, const ps4_game_res_site *sites,
                                     size_t n_sites, uint64_t now_ns) {
    if (!ps4_game_res_known(g, m, sites, n_sites)) return;
    if (!g->targets) { // the engine would stay at 1080p without a word
        ps4_game_res_refuse(g, "the title has not made its smaller targets");
        return;
    }
    const ps4_game_res_site *s = g->site;
    uint32_t wish = 0;
    if (!m->read(m->arg, s->wish, &wish, sizeof(wish)) || wish > PS4_RES_1080) {
        ps4_game_res_refuse(g, "the wish has a value it cannot have");
        return;
    }
    if (wish != PS4_RES_NO_WISH && wish != g->wrote) {
        ps4_game_res_refuse(g, "the title has a wish of its own");
        return;
    }
    if (!g->start_ns) g->start_ns = now_ns;
    const double t = (double)(now_ns - g->start_ns) / 1e9;
    const bool arm900 = !g->ab_s || (uint64_t)t / g->ab_s % 2 == 0;
    const uint32_t want = arm900 ? PS4_RES_900 : PS4_RES_NO_WISH;
    if (wish != want) {
        m->write32(m->arg, s->wish, want);
        g->wrote = want;
        g->writes++;
        if (g->writes == 1 || g->ab_s) fprintf(stderr, "[game-res] t=%.1f s: %s asked for\n", t, arm900 ? (g->sized ? "720p" : "900p") : "1080p");
    }
    uint64_t obj = 0;
    uint32_t mode = 0;
    if (m->read(m->arg, s->screen_ptr, &obj, sizeof(obj)) && obj && !(obj & 3) &&
        m->read(m->arg, obj + s->mode_off, &mode, sizeof(mode)) && mode != g->mode) {
        g->mode = mode;
        fprintf(stderr, "[game-res] t=%.1f s: the title draws at %s\n", t,
                mode == PS4_RES_900 ? (g->sized ? "720p" : "900p") : mode == PS4_RES_1080 ? "1080p" : "another size");
    }
}

#endif
