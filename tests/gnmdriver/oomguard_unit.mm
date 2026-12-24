// Host test of PS4_GNM_OOM_GUARD (ps4_gnm_membudget.h): the decisions the completion handler and the encoder take
// after a Metal out-of-memory failure, driven with synthetic failures, plus the upload arena's admit hook.
// No GPU: the arena is given no device and only its refusal path is run.
#include "ps4_gnm_membudget.h"
#include "ps4_gnm_upload_arena.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            fails++;                                                     \
        }                                                                \
    } while (0)

static const uint64_t GiB = 1ull << 30, MiB = 1ull << 20, S = 1000000000ull;

static void test_words(void) {
    ps4_oomguard g;
    for (const char *w : {(const char *)NULL, "0", "yes", "11"}) {
        ps4_oomguard_init(&g, w, NULL, 8 * GiB);
        CHECK(!g.on && !g.capture_frame_bytes && !g.refuse_charged);
    }
    ps4_oomguard_init(&g, "1", NULL, 8 * GiB);
    CHECK(g.on && g.capture_frame_bytes == 256 * MiB && g.refuse_charged == 12 * GiB);
    ps4_oomguard_init(&g, "1", "64", 8 * GiB);
    CHECK(g.capture_frame_bytes == 64 * MiB);
    ps4_oomguard_init(&g, "1", "0", 8 * GiB);
    CHECK(g.capture_frame_bytes == 0);
    ps4_oomguard_init(&g, "1", "junk", 0);
    CHECK(g.capture_frame_bytes == 256 * MiB && g.refuse_charged == 0);
}

static void test_error_kind(void) {
    const char *m3 = "MTLCommandBufferErrorDomain", *m4 = "MTL4CommandQueueErrorDomain";
    CHECK(ps4_gpumem_is_oom(m3, 8, NULL, NULL));
    CHECK(ps4_gpumem_is_oom(m3, 1, "Insufficient Memory (00000008:kIOGPUCommandBufferCallbackErrorOutOfMemory)", NULL));
    CHECK(!ps4_gpumem_is_oom(m3, 2, "Caused GPU Timeout Error (00000002:kIOGPUCommandBufferCallbackErrorTimeout)", NULL));
    // Metal 4 as seen on the 8 GB M2: the top error says nothing, userInfo holds the cause
    CHECK(ps4_gpumem_is_oom(m4, 1, "The operation couldn\xe2\x80\x99t be completed.",
                            "{ NSMultipleUnderlyingErrorsKey = (\"Error Domain=MTL4CommandQueueErrorDomain Code=3 "
                            "Insufficient Memory (00000008:kIOGPUCommandBufferCallbackErrorOutOfMemory)\"); }"));
    CHECK(!ps4_gpumem_is_oom(m4, 1, "The operation couldn't be completed.", "{ Code=1 Timeout }"));
    CHECK(!ps4_gpumem_is_oom(m4, 8, NULL, NULL)); // 8 means out of memory only in the Metal 3 domain
    CHECK(!ps4_gpumem_is_oom(NULL, 1, NULL, NULL));
}

// 11 failures in one burst, as in the SotC run: the hold moves with the last one, the log stays short, and the
// renderer acts over budget until the hold ends.
static void test_failure_burst(void) {
    uint64_t until = 0, lines = 0;
    for (uint64_t n = 1; n <= 11; ++n) {
        const uint64_t now = 100 * S + n * S / 10;
        until = ps4_gpumem_oom_hold(now, until);
        CHECK(until == now + PS4_GNM_OOM_HOLD_NS);
        lines += ps4_gpumem_oom_log_due(n);
    }
    CHECK(lines == 5); // 1, 2, 3, 4, 8
    CHECK(ps4_gpumem_oom_hold(0, until) == until); // never earlier
    CHECK(ps4_gpumem_effective_over(0, until - 1, until));
    CHECK(!ps4_gpumem_effective_over(0, until, until));
    CHECK(!ps4_gpumem_oom_log_due(0));
    CHECK(ps4_gpumem_oom_log_due(2048) && !ps4_gpumem_oom_log_due(2748));
}

static void test_capture_cap(void) {
    ps4_oomguard off, on;
    ps4_oomguard_init(&off, NULL, NULL, 8 * GiB);
    ps4_oomguard_init(&on, "1", NULL, 8 * GiB);
    ps4_capture_window w{};
    for (int i = 0; i < 100; ++i) CHECK(ps4_capture_admit(&w, &off, 1, S, 64 * MiB));
    for (int i = 0; i < 4; ++i) CHECK(ps4_capture_admit(&w, &on, 1, S, 64 * MiB));
    CHECK(!ps4_capture_admit(&w, &on, 1, S, 1));       // the frame is full
    CHECK(ps4_capture_admit(&w, &on, 2, S, 64 * MiB)); // the next frame starts empty
    CHECK(!ps4_capture_admit(&w, &on, 2, S, 257 * MiB));
    CHECK(ps4_capture_admit(&w, &on, 2, S, 192 * MiB)); // a refused draw counts nothing
    CHECK(!ps4_capture_admit(&w, &on, 2, S + S / 2, 1));
    CHECK(ps4_capture_admit(&w, &on, 2, 2 * S, 1)); // no present for 1 s: a new window
    CHECK(!ps4_capture_admit(&w, &on, 2, 2 * S, UINT64_MAX));
}

static uint64_t s_charged;
static ps4_oomguard s_guard;
static int s_asked;

static void test_refuse_and_arena(void) {
    ps4_oomguard_init(&s_guard, "1", NULL, 8 * GiB);
    CHECK(!ps4_oomguard_refuse(&s_guard, 12 * GiB, 64 * MiB));
    CHECK(ps4_oomguard_refuse(&s_guard, 12 * GiB + 1, 64 * MiB));
    CHECK(!ps4_oomguard_refuse(&s_guard, 37 * GiB, 16 * MiB)); // small buffers always
    ps4_oomguard off;
    ps4_oomguard_init(&off, NULL, NULL, 8 * GiB);
    CHECK(!ps4_oomguard_refuse(&off, 37 * GiB, 64 * MiB));

    ps4draw::UploadArena arena;
    arena.admit = +[](size_t size) {
        s_asked++;
        return !ps4_oomguard_refuse(&s_guard, s_charged, size);
    };
    s_charged = 37 * GiB;
    id<MTLBuffer> b = nil;
    size_t off_ = 0;
    void *p = NULL;
    CHECK(!arena.Alloc(nil, 64 * MiB, 16, &b, &off_, &p));
    CHECK(s_asked == 1 && !b && arena.cur.empty() && !arena.made);
}

static void test_probe(void) {
    CHECK(!ps4_oomprobe_log_due(0));
    CHECK(ps4_oomprobe_log_due(1) && ps4_oomprobe_log_due(8));
    CHECK(!ps4_oomprobe_log_due(9) && ps4_oomprobe_log_due(16) && !ps4_oomprobe_log_due(17));

    ps4_oomprobe_stats st;
    ps4_oomprobe_stats_init(&st);
    ps4_oomprobe_cb cb = {};
    ps4_oomprobe_stats_add(&st, &cb, 1);
    cb.mesh_draws = 1;
    cb.mesh_groups = 900;
    ps4_oomprobe_stats_add(&st, &cb, 1);
    cb.mesh_groups = 500;
    ps4_oomprobe_stats_add(&st, &cb, 1);
    cb.mesh_groups = 600;
    ps4_oomprobe_stats_add(&st, &cb, 0);
    cb.mesh_groups = 100;
    ps4_oomprobe_stats_add(&st, &cb, 0);
    CHECK(st.plain_failed == 1 && st.plain_ok == 0 && st.mesh_failed == 2 && st.mesh_ok == 2);
    CHECK(st.min_failed_groups == 500 && st.max_passed_groups == 600);

    ps4_oomprobe_site sites[PS4_OOMPROBE_SITES] = {};
    ps4_oomprobe_site_add(sites, 10, "small", 100);
    ps4_oomprobe_site_add(sites, 10 + PS4_OOMPROBE_SITES, "collides", 8 * MiB);
    ps4_oomprobe_site_add(sites, 10, "small", 100);
    ps4_oomprobe_site_add(sites, 10 + PS4_OOMPROBE_SITES, "collides", 6 * MiB);
    char text[512];
    CHECK(ps4_oomprobe_site_format(text, sizeof(text), sites, 1) == 2);
    CHECK(strstr(text, "collides:74 n=2 14.0 MiB (big 2 14.0 MiB, max 8.0)") && !strstr(text, "small"));
    CHECK(ps4_oomprobe_site_format(text, 8, sites, 2) == 2 && strlen(text) < 8);

    // the arena reports each request with its caller, also one that is refused
    static size_t s_size;
    static int s_line;
    ps4draw::UploadArena arena;
    arena.note = +[](size_t size, int line, const char *fn) {
        s_size = size;
        s_line = fn && strcmp(fn, "test_probe") == 0 ? line : -1;
    };
    arena.admit = +[](size_t) { return false; };
    id<MTLBuffer> b = nil;
    size_t off_ = 0;
    void *p = NULL;
    const int here = __LINE__ + 1;
    CHECK(!arena.Alloc(nil, 5 * MiB, 16, &b, &off_, &p));
    CHECK(s_size == 5 * MiB && s_line == here);
}

// PS4_GNM_ARENA_CAP (ps4/sotc-runaway): the bounds, then the arena's in-flight count and its hook
static void test_arena_cap(void) {
    ps4_arena_cap c;
    ps4_arena_cap_init(&c, NULL, NULL, NULL);
    CHECK(!c.on);
    ps4_arena_cap_init(&c, "0", "64", "64");
    CHECK(!c.on);
    ps4_arena_cap_init(&c, "1", NULL, "junk");
    CHECK(c.on && c.frame_bytes == 256 * MiB && c.inflight_bytes == 1024 * MiB);
    ps4_arena_cap_init(&c, "1", "0", "100");
    CHECK(c.frame_bytes == 0 && c.inflight_bytes == 100 * MiB);

    ps4_capture_window w = {};
    ps4_arena_cap off = {};
    CHECK(ps4_arena_admit(&off, &w, 1, S, 64 * GiB, 1, 64 * GiB, 64 * GiB, 5461 * MiB)); // off: everything
    ps4_arena_cap_init(&c, "1", NULL, NULL);
    const uint64_t ws = 5461 * MiB, ch = 4 * MiB;
    // chunks: only the in-flight bound
    CHECK(ps4_arena_admit(&c, &w, 1, S, ch, 0, 1020 * MiB, 9 * GiB, ws));
    CHECK(!ps4_arena_admit(&c, &w, 1, S, ch, 0, 1021 * MiB, 0, ws));
    CHECK(w.used == 0); // chunks are not counted in the frame's large bytes
    // large: 256 MiB a frame (the SotC runaway asked several GiB per second in captures)
    for (int i = 0; i < 4; ++i) CHECK(ps4_arena_admit(&c, &w, 1, S, 64 * MiB, 1, 0, 2 * GiB, ws));
    CHECK(!ps4_arena_admit(&c, &w, 1, S, 5 * MiB, 1, 0, 2 * GiB, ws));
    CHECK(ps4_arena_admit(&c, &w, 2, S, 5 * MiB, 1, 0, 2 * GiB, ws));        // a new frame
    CHECK(ps4_arena_admit(&c, &w, 2, S + S, 200 * MiB, 1, 0, 2 * GiB, ws)); // 1 s without a frame
    CHECK(!ps4_arena_admit(&c, &w, 3, 3 * S, 257 * MiB, 1, 0, 0, ws));      // over the frame alone
    CHECK(!ps4_arena_admit(&c, &w, 4, 4 * S, 8 * MiB, 1, 0, ws - 4 * MiB, ws)); // past the working-set limit
    CHECK(ps4_arena_admit(&c, &w, 4, 4 * S, 8 * MiB, 1, 0, ws - 8 * MiB, ws));
    CHECK(ps4_arena_admit(&c, &w, 5, 5 * S, 8 * MiB, 1, 0, 64 * GiB, 0));     // limit unknown
    CHECK(!ps4_arena_admit(&c, &w, 6, 6 * S, 8 * MiB, 1, 1020 * MiB, 0, ws)); // in flight

    // the arena: no device, so a refused buffer is all that can be shown without one
    static uint64_t s_inflight;
    static int s_big, s_calls;
    ps4draw::UploadArena arena;
    arena.admit_buf = +[](size_t, bool big, uint64_t inflight) {
        s_calls++;
        s_big = big;
        s_inflight = inflight;
        return false;
    };
    id<MTLBuffer> b = nil;
    size_t off_ = 0;
    void *p = NULL;
    CHECK(!arena.Alloc(nil, 100, 16, &b, &off_, &p) && s_calls == 1 && !s_big && s_inflight == 0);
    CHECK(!arena.Alloc(nil, 5 * MiB, 16, &b, &off_, &p) && s_calls == 2 && s_big);
    CHECK(arena.cur.empty() && !arena.made && arena.inflight.load() == 0);

    // with a device (any Mac has one; the buffers are never used by a GPU): in flight from the hand-out to Recycle
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev) return;
    ps4draw::UploadArena a2;
    a2.admit_buf = +[](size_t size, bool big, uint64_t inflight) {
        static ps4_arena_cap cap = {1, 0, 12ull << 20};
        static ps4_capture_window win = {};
        return ps4_arena_admit(&cap, &win, 0, 0, size, big, inflight, 0, 0) != 0;
    };
    CHECK(a2.Alloc(dev, 100, 16, &b, &off_, &p) && a2.inflight.load() == 4 * MiB);
    CHECK(a2.Alloc(dev, 200, 16, &b, &off_, &p) && a2.inflight.load() == 4 * MiB); // same chunk
    CHECK(a2.Alloc(dev, 6 * MiB, 16, &b, &off_, &p) && a2.inflight.load() == 10 * MiB);
    CHECK(!a2.Alloc(dev, 4 * MiB, 16, &b, &off_, &p)); // a new chunk would make 14 MiB > 12
    std::vector<id<MTLBuffer>> held;
    a2.Take(&held);
    CHECK(held.size() == 2 && a2.inflight.load() == 10 * MiB); // committed, not completed
    {
        std::lock_guard<std::mutex> lk(a2.free_mu);
        for (id<MTLBuffer> x : held) a2.Recycle(x);
    }
    CHECK(a2.inflight.load() == 0);
    CHECK(a2.Alloc(dev, 3 * MiB, 16, &b, &off_, &p) && a2.inflight.load() == 4 * MiB); // a kept chunk counts again
}

// The crash exit's hold of the encoder (encq::HoldForCrashExit): only after a crash, not by a thread that owns the
// encoder's state, not with PS4_GNM_EXIT_HOLD=0.
static void test_exit_hold(void) {
    CHECK(!ps4_gnm_exit_hold_due(0, NULL, 0));
    CHECK(ps4_gnm_exit_hold_due(1, NULL, 0));
    CHECK(ps4_gnm_exit_hold_due(1, "1", 0));
    CHECK(!ps4_gnm_exit_hold_due(1, "0", 0));
    CHECK(!ps4_gnm_exit_hold_due(1, NULL, 1));
}

int main(void) {
    test_words();
    test_error_kind();
    test_failure_burst();
    test_capture_cap();
    test_refuse_and_arena();
    test_probe();
    test_arena_cap();
    test_exit_hold();
    if (fails) return fprintf(stderr, "oomguard_unit: %d failures\n", fails), 1;
    puts("oomguard_unit: ok");
    return 0;
}
