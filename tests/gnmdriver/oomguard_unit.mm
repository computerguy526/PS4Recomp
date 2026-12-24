// Host test of PS4_GNM_OOM_GUARD (ps4_gnm_membudget.h): the decisions the completion handler and the encoder take
// after a Metal out-of-memory failure, driven with synthetic failures, plus the upload arena's admit hook.
// No GPU: the arena is given no device and only its refusal path is run.
#include "ps4_gnm_tessellator.h"
#include "ps4_gnm_membudget.h"
#include "ps4_gnm_upload_arena.h"
#include "ps4_gnm_nocopy_index.h"

#include <random>
#include <sys/mman.h>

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

// PS4_GNM_NOCOPY_DEDUP (ps4_gnm_nocopy_index.h): binds served by a covering window, else a merged window over the
// union with the live ones it overlaps (released), else the wanted span. The live windows stay disjoint, so the
// summed length (what Metal counts) equals the bytes covered; every bound range lies inside the window it got.
static void test_nocopy_dedup(void) {
    using namespace ps4gnm;
    CHECK(!NocopyDedupWord(nullptr) && !NocopyDedupWord("0") && NocopyDedupWord("1"));
    CHECK(NocopyDedupMaxBytes(nullptr) == 1024 * MiB && NocopyDedupMaxBytes("8") == 64 * MiB &&
          NocopyDedupMaxBytes("4096") == 2048 * MiB && NocopyDedupMaxBytes("256") == 256 * MiB);
    const auto yes = [](uint64_t, uint64_t) { return true; };
    std::vector<std::pair<uint64_t, uint64_t>> over;
    uint64_t nb = 0, ne = 0, sum, dist;
    {   // the shapes GuestBuffer makes: a 16 MiB sub-window, then its 64 MiB page window, then a 2 MiB-aligned span across
        NocopyIndex ix;
        ix.Add(80 * MiB, 96 * MiB);
        CHECK(PlanNocopy(ix, 84 * MiB, 4096, 80 * MiB, 96 * MiB, GiB, yes, &nb, &ne, &over) == NocopyPlan::kCover &&
              nb == 80 * MiB && ne == 96 * MiB);
        // the page window crosses the sub-window: merged, the sub-window replaced
        CHECK(PlanNocopy(ix, 64 * MiB, 64 * MiB, 64 * MiB, 128 * MiB, GiB, yes, &nb, &ne, &over) == NocopyPlan::kMerge);
        CHECK(nb == 64 * MiB && ne == 128 * MiB && over.size() == 1 && over[0].first == 80 * MiB);
        ix.Remove(80 * MiB, 96 * MiB);
        ix.Add(64 * MiB, 128 * MiB);
        // a range beside a live window: the wanted span is cut back, nothing merged
        CHECK(PlanNocopy(ix, 130 * MiB, MiB, 112 * MiB, 144 * MiB, GiB, yes, &nb, &ne, &over) == NocopyPlan::kPlain);
        CHECK(nb == 128 * MiB && ne == 144 * MiB && over.empty());
        // a span across the window end merges; too long or with holes: the cut span overlaps (counted)
        CHECK(PlanNocopy(ix, 126 * MiB, 4 * MiB, 126 * MiB, 130 * MiB, GiB, yes, &nb, &ne, &over) == NocopyPlan::kMerge);
        CHECK(nb == 64 * MiB && ne == 130 * MiB);
        CHECK(PlanNocopy(ix, 126 * MiB, 4 * MiB, 126 * MiB, 130 * MiB, 64 * MiB, yes, &nb, &ne, &over) ==
                  NocopyPlan::kSteal &&
              over.size() == 1 && nb == 126 * MiB && ne == 130 * MiB);
        CHECK(PlanNocopy(ix, 126 * MiB, 4 * MiB, 126 * MiB, 130 * MiB, GiB, [](uint64_t, uint64_t) { return false; },
                         &nb, &ne, &over) == NocopyPlan::kOverlap &&
              over.empty());
        // touching windows are not merged; a range across two live windows merges both, a third beside it is cut off
        CHECK(PlanNocopy(ix, 128 * MiB, MiB, 128 * MiB, 192 * MiB, GiB, yes, &nb, &ne, &over) == NocopyPlan::kPlain);
        ix.Add(130 * MiB, 192 * MiB);
        ix.Add(200 * MiB, 210 * MiB);
        ix.Add(212 * MiB, 220 * MiB);
        CHECK(PlanNocopy(ix, 191 * MiB, 10 * MiB, 190 * MiB, 216 * MiB, GiB, yes, &nb, &ne, &over) == NocopyPlan::kMerge);
        CHECK(nb == 130 * MiB && ne == 212 * MiB && over.size() == 2); // the cut span keeps its own part
        // the shortest covering window serves
        ix.Add(64 * MiB, 72 * MiB);
        CHECK(ix.Cover(65 * MiB, 66 * MiB, &nb, &ne) && nb == 64 * MiB && ne == 72 * MiB);
        ix.Measure(&sum, &dist);
        CHECK(sum == 64 * MiB + 62 * MiB + 10 * MiB + 8 * MiB + 8 * MiB && dist == 64 * MiB + 62 * MiB + 10 * MiB + 8 * MiB);
    }
    // synthetic SotC-like stream: random sub-windows, cross spans, page windows and idle releases. Without the plan
    // every wanted span is its own buffer (overlapping); with it the counted bytes equal the union except for the
    // windows made across a hole (kOverlap), each overlapping by at most its own length.
    std::mt19937_64 rng(1224);
    NocopyIndex ix, plain;
    uint64_t merges = 0, covers = 0, cuts = 0, steals = 0, overlaps = 0, overlap_bytes = 0, worst_plain_ratio_x100 = 0;
    const uint64_t W = 64 * MiB, SUB = 16 * MiB, X = 2 * MiB, PAGE = 16384;
    for (int i = 0; i < 20000; ++i) {
        const uint64_t a = (W + rng() % (40 * W)) & ~(PAGE - 1);
        uint64_t size, base, end;
        switch (rng() % 4) {
        case 0: size = 4096 + rng() % MiB; break;              // small: a sub-window
        case 1: size = MiB + rng() % (31 * MiB); break;         // up to 32 MiB: 2 MiB-aligned span
        case 2: size = W - (a & (W - 1)); break;                // to the page end: the page window
        default: size = 33 * MiB + rng() % (100 * MiB); break; // whole windows
        }
        if ((a & ~(SUB - 1)) == ((a + size - 1) & ~(SUB - 1))) base = a & ~(SUB - 1), end = base + SUB;
        else if (size <= 32 * MiB) base = a & ~(X - 1), end = (a + size + X - 1) & ~(X - 1);
        else base = a & ~(W - 1), end = (a + size + W - 1) & ~(W - 1);
        // a hole at 20 W: no window longer than W across it
        const auto fits = [&](uint64_t lo, uint64_t hi) { return !(lo <= 20 * W && hi >= 20 * W && hi - lo > W); };
        uint64_t pb, pe;
        if (!plain.Cover(base, end, &pb, &pe) || pb != base || pe != end) plain.Add(base, end);
        const NocopyPlan pl = PlanNocopy(ix, a, size, base, end, GiB, fits, &nb, &ne, &over);
        CHECK(nb <= a && a + size <= ne && ((nb | ne) & (PAGE - 1)) == 0);
        if (pl == NocopyPlan::kCover) {
            covers++;
        } else {
            CHECK(base <= nb && ne <= end || pl == NocopyPlan::kMerge);
            if (pl == NocopyPlan::kMerge) merges++;
            else if (pl == NocopyPlan::kSteal) steals++;
            else if (pl == NocopyPlan::kOverlap) overlaps++, overlap_bytes += ne - nb;
            else cuts += nb != base || ne != end;
            for (auto [b, e] : over) ix.Remove(b, e);
            ix.Add(nb, ne);
            CHECK(ne - nb <= GiB || pl != NocopyPlan::kMerge);
        }
        if (rng() % 50 == 0 && !ix.spans.empty()) { // idle release of a random live window
            auto it = ix.spans.begin();
            std::advance(it, rng() % ix.spans.size());
            ix.Remove(it->first, it->second);
        }
        if (!overlaps) {
            ix.Measure(&sum, &dist);
            CHECK(sum == dist);
        }
        uint64_t ps, pd;
        plain.Measure(&ps, &pd);
        if (pd) worst_plain_ratio_x100 = std::max(worst_plain_ratio_x100, ps * 100 / pd);
    }
    ix.Measure(&sum, &dist);
    CHECK(sum - dist <= overlap_bytes);
    CHECK(covers > merges && merges > 0 && cuts > 0 && steals > 0);
    CHECK(worst_plain_ratio_x100 > 150); // the stream without the plan does overcount
    printf("nocopy dedup stream: covers %llu cuts %llu merges %llu steals %llu overlaps %llu; live %zu windows, %llu MiB over %llu "
           "MiB; without: up to %.2fx\n",
           (unsigned long long)covers, (unsigned long long)cuts, (unsigned long long)merges, (unsigned long long)steals,
           (unsigned long long)overlaps,
           ix.spans.size(), (unsigned long long)(sum >> 20), (unsigned long long)(dist >> 20),
           worst_plain_ratio_x100 / 100.0);

    // On the device: two overlapping no-copy buffers are each counted in full; one buffer over their union once.
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) return;
        const size_t len = 96 * MiB;
        void* mem = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        CHECK(mem != MAP_FAILED);
        memset(mem, 1, len);
        const uint64_t d0 = dev.currentAllocatedSize;
        id<MTLBuffer> a = [dev newBufferWithBytesNoCopy:mem length:64 * MiB options:MTLResourceStorageModeShared
                                            deallocator:nil];
        id<MTLBuffer> b = [dev newBufferWithBytesNoCopy:(uint8_t*)mem + 32 * MiB length:64 * MiB
                                                options:MTLResourceStorageModeShared deallocator:nil];
        const uint64_t d_overlap = dev.currentAllocatedSize - d0;
        CHECK(a && b);
        a = nil;
        b = nil;
        const uint64_t d1 = dev.currentAllocatedSize;
        id<MTLBuffer> u = [dev newBufferWithBytesNoCopy:mem length:len options:MTLResourceStorageModeShared
                                            deallocator:nil];
        const uint64_t d_union = dev.currentAllocatedSize - d1;
        CHECK(u);
        printf("nocopy on the device: two overlapping 64 MiB buffers count %llu MiB; one over their 96 MiB union %llu MiB\n",
               (unsigned long long)(d_overlap >> 20), (unsigned long long)(d_union >> 20));
        CHECK(d_overlap >= 120 * MiB); // 128 MiB counted for 96 MiB of memory
        CHECK(d_union <= 100 * MiB);
        u = nil;
        munmap(mem, len);
    }
}

// PS4_GNM_TESS=auto: a stream of completions; only the first out-of-memory failure of a buffer with mesh draws
// switches, once; off never switches (the laptop default path is untouched).
static void test_tess_auto(void) {
    ps4_tess_auto off;
    const char *const words[] = {NULL, "", "mesh", "compute", "0", "AUTO", "auto1"};
    for (const char *w : words) {
        ps4_tess_auto_init(&off, w);
        CHECK(!off.on);
        CHECK(!ps4_tess_auto_note(&off, 1, 1, 500));
        CHECK(!off.switched && !off.oom_mesh_failures);
    }
    ps4_tess_auto t;
    ps4_tess_auto_init(&t, "auto");
    CHECK(t.on && !t.switched);
    for (int i = 0; i < 1000; ++i) CHECK(!ps4_tess_auto_note(&t, 0, 0, 192)); // passing buffers (laptop run)
    CHECK(!ps4_tess_auto_note(&t, 1, 1, 0));   // out of memory without mesh draws (SotC-like): not tessellation
    CHECK(!ps4_tess_auto_note(&t, 1, 0, 300)); // a timeout / fault with mesh draws: not this cause
    CHECK(!t.switched && !t.oom_mesh_failures);
    // the failure as Metal 4 reports it, through the same classifier the completion handler uses
    const int oom = ps4_gpumem_is_oom("MTL4CommandQueueErrorDomain", 1, "The operation couldn't be completed.",
                                      "{ NSUnderlyingError = { Code=8 kIOGPUCommandBufferCallbackErrorOutOfMemory } }");
    CHECK(oom);
    CHECK(ps4_tess_auto_note(&t, 1, oom, 2)); // smallest failed buffer of the probe run held 2 object threadgroups
    CHECK(t.switched && t.oom_mesh_failures == 1);
    for (int i = 0; i < 5; ++i) CHECK(!ps4_tess_auto_note(&t, 1, 1, 192)); // buffers already in flight: no 2nd switch
    CHECK(t.switched && t.oom_mesh_failures == 6);
    CHECK(!ps4_tess_auto_note(&t, 0, 0, 0)); // sticky: later good buffers do not switch back
    CHECK(t.switched);
}

// PS4_GNM_TESS_FIT (ps4gnm_tess::FitCapacity): compute tessellation capacities from the feedback
static void test_tess_fit(void) {
    using ps4gnm_tess::FitCapacity;
    const uint32_t lo = 1u << 16, hi = 1u << 24, flo = 1u << 10;
    bool f = false;
    // off: the old rule (floor, power-of-two growth, never shrinking)
    CHECK(FitCapacity(0, 0, lo, hi, false, flo, &f) == lo && !f);
    CHECK(FitCapacity(lo, 300, lo, hi, false, flo, &f) == lo);
    CHECK(FitCapacity(lo, lo + 1, lo, hi, false, flo, &f) == lo * 2);
    CHECK(FitCapacity(hi, hi * 2u - 1u, lo, hi, false, flo, &f) == hi);
    // on, before the first report: the default floor
    f = false;
    uint32_t c = FitCapacity(0, 0, lo, hi, true, flo, &f);
    CHECK(c == lo && !f);
    // first report (Spider-Man-like: a draw needs ~600 points): one shrink to 2x need, power of two
    c = FitCapacity(c, 600, lo, hi, true, flo, &f);
    CHECK(c == 2048 && f);
    // smaller needs later: no shrink
    c = FitCapacity(c, 10, lo, hi, true, flo, &f);
    CHECK(c == 2048);
    // a bigger draw: grows to 2x its need
    c = FitCapacity(c, 3000, lo, hi, true, flo, &f);
    CHECK(c == 8192);
    // tiny need: the fit floor
    bool g = false;
    CHECK(FitCapacity(lo, 3, lo, hi, true, flo, &g) == flo && g);
    // the ceiling holds
    bool h = false;
    CHECK(FitCapacity(lo, hi, lo, hi, true, flo, &h) == hi);
    // a reset feedback (need 0 again) keeps the fitted value
    CHECK(FitCapacity(8192, 0, lo, hi, true, flo, &f) == 8192);
}

// sotcoom (12-24): a stall (live compile, a 1-s GPU command buffer, the process stopped by vmmap) between two commits
// aged every window past press_ns at once; the first commit after it released them all, the next binds re-made them
// while the released ones still lived for the open command buffer: no-copy counted 5.4-5.7 GB over 2.3-2.4 GB covered,
// past the 5,461 MiB working set -> GPU out-of-memory failures (s8base after vmmap 2.1 s, s8fast after a 1.67-s frame).
static void test_stall_clock(void) {
    // the word: low-memory mode on by default (250 ms), off elsewhere; =0 off; ms value; junk = default
    CHECK(ps4_gpumem_stall_word_ns(NULL, 1) == 250000000ull);
    CHECK(ps4_gpumem_stall_word_ns(NULL, 0) == 0);
    CHECK(ps4_gpumem_stall_word_ns("0", 1) == 0);
    CHECK(ps4_gpumem_stall_word_ns("100", 0) == 100000000ull);
    CHECK(ps4_gpumem_stall_word_ns("x", 1) == 250000000ull);
    CHECK(ps4_gpumem_stall_word_ns("99999", 0) == 0);
    // ordinary commits: the activity clock is the wall clock
    uint64_t act = 5 * S, wall = 5 * S;
    for (int i = 0; i < 600; ++i) {
        const uint64_t w = wall + 3 * 1000000ull; // a commit every 3 ms
        act = ps4_gpumem_activity_step(act, wall, w, 250000000ull);
        wall = w;
    }
    CHECK(act == wall);
    CHECK(ps4_gpumem_activity_step(act, wall, wall, 250000000ull) == act);     // same time
    CHECK(ps4_gpumem_activity_step(act, wall, wall - 1, 250000000ull) == act); // clock went back: nothing
    // the s8base case: windows bound at the last commit before a 2.1-s freeze, over budget (press 1 s)
    ps4_gpumem_policy p{};
    p.idle_ns = 2 * S;
    p.press_ns = S;
    const uint64_t last_use = act;
    const uint64_t after = wall + 2100000000ull;
    CHECK(ps4_gpumem_should_release(&p, after - wall + act, last_use, 1)); // wall clock (word off): all released
    const uint64_t a1 = ps4_gpumem_activity_step(act, wall, after, 250000000ull);
    CHECK(a1 == act + 250000000ull);
    CHECK(!ps4_gpumem_should_release(&p, a1, last_use, 1)); // stall-aware: kept
    CHECK(ps4_gpumem_activity_step(act, wall, after, 0) == act + 2100000000ull); // word 0: the old clock
    // the windows still age while frames go on: unused for 1 s of commits after the stall -> released
    uint64_t a = a1, w = after;
    for (int i = 0; i < 300; ++i) {
        a = ps4_gpumem_activity_step(a, w, w + 4000000ull, 250000000ull);
        w += 4000000ull;
    }
    CHECK(ps4_gpumem_should_release(&p, a, last_use, 1));
    // the s8fast case: a 1.67-s frame of one kernel wait (1,288 ms) between two commits
    CHECK(!ps4_gpumem_should_release(&p, ps4_gpumem_activity_step(act, wall, wall + 1672000000ull, 250000000ull), last_use, 1));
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
    test_nocopy_dedup();
    test_tess_auto();
    test_tess_fit();
    test_stall_clock();
    if (fails) return fprintf(stderr, "oomguard_unit: %d failures\n", fails), 1;
    puts("oomguard_unit: ok");
    return 0;
}
