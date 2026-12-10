// SPDX-License-Identifier: GPL-2.0-or-later
//
// PS4_GAME_FPS=60: a title that limits itself to 30 fps on a base PS4 but carries a 60 fps mode (for
// the Pro) is asked for that mode. The engine keeps its target in a variable (1 = 60 fps, 2 = 30 fps),
// reads it once per frame and derives everything from it: the flip rate and its own frame rate number,
// 1 / which is the time step of the physics. Changing the flip rate alone would leave the 33 ms physics
// step and run the physics twice as fast; so the runtime changes the engine's variable and nothing else.
//
// PS4_GAME_FPS_STEP=real: also keeps the engine's frame rate number at the frame rate the title really
// reaches (30 to 60). The physics take one step of 1 / that number per frame, however long the frame
// took, so at 45 of 60 fps they would run at 3/4 speed (as they do on the console below 30 fps).
// PS4_GAME_FPS_AB=<seconds>: debug, 60 and 30 fps in turn.
//
// Guards: nothing is written unless the code at the places this relies on is, byte for byte, the code it
// was found in (hashes below), and the variable holds a value it can hold.
// Pure C; one caller at a time (the flips are serialised by the video-out lock).
#ifndef PS4_GAME_FPS_H
#define PS4_GAME_FPS_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct ps4_game_fps_check {
    uint64_t addr;
    uint32_t len; // at most PS4_GAME_FPS_CHECK_MAX
    uint64_t fnv; // FNV-1a 64 of the bytes
} ps4_game_fps_check;

#define PS4_GAME_FPS_CHECK_MAX 64
#define PS4_GAME_FPS_CHECKS 5

typedef struct ps4_game_fps_site {
    const char *name;
    ps4_game_fps_check check[PS4_GAME_FPS_CHECKS];
    uint64_t target_obj, target_obj_size; // the variable's object; its value lies inside
    uint64_t target_ptr;                  // where the pointer to the value is
    uint64_t rate_obj_ptr;                // pointer to the object with the frame rate number (float)
    uint32_t rate_off;
    uint64_t steps; // count of the 1/60 s steps of the title's logic (its clock), for the log; 0 = none
} ps4_game_fps_site;

enum { PS4_TARGET_60 = 1, PS4_TARGET_30 = 2, PS4_TARGET_MAX = 3 };

static const ps4_game_fps_site kPs4GameFpsSites[] = {
    {
        .name = "CUSA08034",
        .check = {{0x25aee5, 17, 0x5829c5407f034ccaull},  // the per-frame read of the target
                  {0x95fc9, 58, 0xf332871bfbb021d8ull},   // 0/1, 2, 3 -> 59.94, 29.97, 19.98 and the flip rate
                  {0x70a79b, 27, 0x715a8288abd0096ull},   // the options code: 2 on a base console
                  {0x25c79e, 16, 0xd627c43e495a66c2ull},  // the fixed step: 1 / frame rate number
                  {0x578dff, 6, 0x18650e216732f244ull}},  // the step count
        .target_obj = 0x2eed7a0,
        .target_obj_size = 0x100,
        .target_ptr = 0x2eed800,
        .rate_obj_ptr = 0x2ed3670,
        .rate_off = 0x28,
        .steps = 0x2f2971c,
    },
};

typedef enum ps4_game_fps_state {
    PS4_GAME_FPS_NEW = 0,
    PS4_GAME_FPS_WAITING, // the code is right, the variable is not set up yet
    PS4_GAME_FPS_ON,
    PS4_GAME_FPS_REFUSED, // for good: nothing is written any more
} ps4_game_fps_state;

// Guest memory. `read` copies and returns false when a page is not mapped; `write32` is only called
// for addresses `read` has just read.
typedef struct ps4_game_fps_mem {
    bool (*read)(void *arg, uint64_t addr, void *out, size_t n);
    void (*write32)(void *arg, uint64_t addr, uint32_t v);
    void *arg;
} ps4_game_fps_mem;

typedef struct ps4_game_fps {
    bool step_real;
    unsigned ab_s;
    ps4_game_fps_state state;
    const ps4_game_fps_site *site;
    const char *why;      // of a refusal
    uint32_t rate_bits;   // the frame rate number last written; 0 = none
    uint64_t writes;      // times the target was changed
    uint64_t start_ns, last_ns;
    double avg_s; // smoothed frame time
    // the log line
    uint64_t log_ns;
    unsigned log_flips;
    uint32_t log_steps;
    double log_physics_s;
} ps4_game_fps;

#define PS4_RATE_60 59.94f
#define PS4_RATE_30 29.97f
#define PS4_RATE_LEAST 29.98f // the least written: not the engine's own number for 30 fps

static inline uint64_t ps4_game_fps_fnv(const uint8_t *p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static inline bool ps4_game_fps_site_matches(const ps4_game_fps_site *s, const ps4_game_fps_mem *m) {
    uint8_t b[PS4_GAME_FPS_CHECK_MAX];
    for (int i = 0; i < PS4_GAME_FPS_CHECKS; i++) {
        const ps4_game_fps_check *c = &s->check[i];
        if (!c->len || c->len > sizeof(b) || !m->read(m->arg, c->addr, b, c->len) ||
            ps4_game_fps_fnv(b, c->len) != c->fnv)
            return false;
    }
    return true;
}

static inline void ps4_game_fps_refuse(ps4_game_fps *g, const char *why) {
    g->state = PS4_GAME_FPS_REFUSED;
    g->why = why;
    fprintf(stderr, "[game-fps] PS4_GAME_FPS refused: %s; nothing is changed any more\n", why);
}

// Reads the settings. Returns false for "off" (unset, 0 or 30); anything but 60 is off with a message.
static inline bool ps4_game_fps_init(ps4_game_fps *g, const char *fps, const char *step, const char *ab) {
    memset(g, 0, sizeof(*g));
    if (!fps || !*fps || !strcmp(fps, "0") || !strcmp(fps, "30")) return false;
    if (strcmp(fps, "60")) {
        fprintf(stderr, "[game-fps] unknown PS4_GAME_FPS=%s (60; 0 or 30 = the title's own); ignored\n", fps);
        return false;
    }
    g->step_real = step && !strcmp(step, "real");
    if (step && *step && !g->step_real && strcmp(step, "fixed"))
        fprintf(stderr, "[game-fps] unknown PS4_GAME_FPS_STEP=%s (real, fixed); using fixed\n", step);
    g->ab_s = ab ? (unsigned)strtoul(ab, NULL, 10) : 0;
    return true;
}

// The frame rate number for a smoothed frame time.
static inline float ps4_game_fps_rate(double avg_s) {
    const double hz = avg_s > 0 ? 1.0 / avg_s : PS4_RATE_60;
    return hz > 57.0 ? PS4_RATE_60 : hz < PS4_RATE_LEAST ? PS4_RATE_LEAST : (float)hz;
}

// Called at every flip.
static inline void ps4_game_fps_flip(ps4_game_fps *g, const ps4_game_fps_mem *m, const ps4_game_fps_site *sites,
                                     size_t n_sites, uint64_t now_ns) {
    if (g->state == PS4_GAME_FPS_REFUSED) return;
    if (g->state == PS4_GAME_FPS_NEW) {
        for (size_t i = 0; i < n_sites && !g->site; i++)
            if (ps4_game_fps_site_matches(&sites[i], m)) g->site = &sites[i];
        if (!g->site) {
            ps4_game_fps_refuse(g, "this executable is not one it was made for (the code differs)");
            return;
        }
        fprintf(stderr, "[game-fps] %s: the code is as expected; time step %s%s\n", g->site->name,
                g->step_real ? "real" : "fixed", g->ab_s ? ", 60 and 30 fps in turn" : "");
        g->state = PS4_GAME_FPS_WAITING;
        g->start_ns = g->last_ns = g->log_ns = now_ns;
        if (g->site->steps) m->read(m->arg, g->site->steps, &g->log_steps, sizeof(g->log_steps));
    }
    const ps4_game_fps_site *s = g->site;
    uint64_t p = 0;
    uint32_t target = 0;
    if (!m->read(m->arg, s->target_ptr, &p, sizeof(p)) || !p) return; // not constructed yet
    if (p < s->target_obj || p + 4 > s->target_obj + s->target_obj_size || (p & 3)) {
        ps4_game_fps_refuse(g, "the target's value is not where it should be");
        return;
    }
    if (!m->read(m->arg, p, &target, sizeof(target)) || target > PS4_TARGET_MAX) {
        ps4_game_fps_refuse(g, "the target has a value it cannot have");
        return;
    }
    // 0 (the start of the title, before its options are read) and 3 are left alone
    const bool arm60 = !g->ab_s || ((now_ns - g->start_ns) / 1000000000ull / g->ab_s) % 2 == 0;
    const uint32_t want = arm60 ? PS4_TARGET_60 : PS4_TARGET_30;
    if ((target == PS4_TARGET_60 || target == PS4_TARGET_30) && target != want) {
        m->write32(m->arg, p, want);
        if (g->writes++ == 0 || g->ab_s)
            fprintf(stderr, "[game-fps] target %u -> %u (%s fps)\n", target, want, want == PS4_TARGET_60 ? "60" : "30");
        target = want;
    }
    if (target == want) g->state = PS4_GAME_FPS_ON;

    const double dt = (double)(now_ns - g->last_ns) / 1e9;
    g->last_ns = now_ns;
    if (dt > 0 && dt < 0.1) g->avg_s = g->avg_s > 0 ? g->avg_s + (dt - g->avg_s) / 8 : dt;

    // the frame rate number: only while it is the engine's 60 fps one, or the one written here
    uint64_t obj = 0;
    uint32_t bits = 0;
    float rate = 0;
    if (m->read(m->arg, s->rate_obj_ptr, &obj, sizeof(obj)) && obj && !(obj & 3) &&
        m->read(m->arg, obj + s->rate_off, &bits, sizeof(bits))) {
        memcpy(&rate, &bits, sizeof(rate));
        const bool ours = g->rate_bits && bits == g->rate_bits;
        if (g->step_real && g->state == PS4_GAME_FPS_ON) {
            if (target == PS4_TARGET_60 && (ours || rate == PS4_RATE_60)) {
                rate = ps4_game_fps_rate(g->avg_s);
                memcpy(&g->rate_bits, &rate, sizeof(rate));
                m->write32(m->arg, obj + s->rate_off, g->rate_bits);
            } else if (target == PS4_TARGET_30 && ours && rate != PS4_RATE_60) {
                rate = PS4_RATE_30; // as the engine itself writes it
                memcpy(&bits, &rate, sizeof(rate));
                m->write32(m->arg, obj + s->rate_off, bits);
                g->rate_bits = 0;
            }
        }
    }

    // the log: the frame rate, and how fast the title's clock and its physics run against real time
    g->log_flips++;
    if (rate > 1) g->log_physics_s += 1.0 / rate;
    if (now_ns - g->log_ns >= 5000000000ull) {
        const double t = (double)(now_ns - g->log_ns) / 1e9;
        uint32_t steps = 0;
        if (s->steps) m->read(m->arg, s->steps, &steps, sizeof(steps));
        fprintf(stderr, "[game-fps] t=%.0f s: %.1f fps, target %u, game clock %.2fx, physics %.2fx real time (step 1/%.1f s)\n",
                (double)(now_ns - g->start_ns) / 1e9, g->log_flips / t, target,
                (double)(uint32_t)(steps - g->log_steps) / 60.0 / t, g->log_physics_s / t, rate);
        g->log_ns = now_ns;
        g->log_flips = 0;
        g->log_steps = steps;
        g->log_physics_s = 0;
    }
}

#endif
