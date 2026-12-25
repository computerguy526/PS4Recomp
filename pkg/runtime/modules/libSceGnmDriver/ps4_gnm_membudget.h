// GPU memory accounting and budget (docs/gpu-memory-budget.md).
//
// Guest memory reaches Metal as no-copy MTLBuffers over 64 MiB windows (ps4_gnm_guest_window.h).
// Such a buffer is counted in full by MTLDevice.currentAllocatedSize, and the first command
// buffer using it wires every page of its range (also pages the guest never touched) until the
// buffer is released. The wiring is not part of the process footprint, so it stays invisible in
// the usual memory statistics while it takes physical memory from the whole system.
//
// This module holds the pure accounting and policy decisions (tested in
// tests/host/gpu_membudget_test.mm) plus the few system queries they are fed with. The renderer
// (ps4_gnm_draw.mm) owns the buffers, the sampler thread and the eviction.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// One measurement. Byte counts unless noted.
typedef struct ps4_gpumem_sample {
    uint64_t t_ns;            // monotonic time of the sample
    uint64_t wired;           // system-wide wired memory (host_statistics64)
    uint64_t footprint;       // this process's phys_footprint (TASK_VM_INFO)
    uint64_t device;          // MTLDevice.currentAllocatedSize (includes no-copy lengths)
    uint64_t nocopy_count;    // live no-copy guest buffers
    uint64_t nocopy_sum;      // sum of their lengths (buffers spanning several windows overlap)
    uint64_t nocopy_distinct; // guest memory they cover (each window once)
} ps4_gpumem_sample;

// Memory charged against the budget: the device's own allocations (textures, private and
// shared buffers: currentAllocatedSize without the no-copy lengths, which it counts once per
// buffer) plus the guest memory pinned by no-copy buffers (each window once). That is the
// memory the GPU keeps resident or wired on behalf of this process.
uint64_t ps4_gpumem_charged(const ps4_gpumem_sample *s);

typedef struct ps4_gpumem_policy {
    uint64_t mem_total;   // hw.memsize
    uint64_t budget;      // charged bytes allowed
    uint64_t nocopy_warn; // no-copy ranges longer than this are created with a warning (1 GiB)
    uint64_t nocopy_max;  // longest no-copy range created at all (2 GiB, as before the budget)
    uint64_t idle_ns;     // windows unused this long are released (lazy residency)
    uint64_t press_ns;    // over budget: windows unused this long are released
} ps4_gpumem_policy;

// budget_pct / budget_mb are the values of PS4_GNM_GPU_BUDGET_PCT / PS4_GNM_GPU_BUDGET_MB
// (NULL when unset). A valid MB value wins over the percentage; the percentage defaults to 40
// (also when it is not a positive number) and is clamped to [5, 90]. With mem_total 0 (unknown)
// and no MB value there is no budget (UINT64_MAX). idle_s is PS4_GNM_GPU_WINDOW_IDLE_S (default 30, 0 = never).
void ps4_gpumem_policy_init(ps4_gpumem_policy *p, uint64_t mem_total, const char *budget_pct,
                            const char *budget_mb, const char *idle_s);

enum ps4_gpumem_admit {
    PS4_GPUMEM_ADMIT = 0,
    PS4_GPUMEM_ADMIT_LARGE = 1,      // longer than nocopy_warn: created, with a warning
    PS4_GPUMEM_REFUSE_TOO_LARGE = 2, // longer than nocopy_max
    PS4_GPUMEM_REFUSE_HOLES = 3,     // part of the range is unmapped or not readable
};
// Decides whether a no-copy buffer of `length` bytes over a range with (has_holes != 0) or
// without holes may be created. The size decides first, so a caller can pass has_holes 0 to
// reject a too large range before it walks the VM regions. Ranges between nocopy_warn and
// nocopy_max are admitted: they were bound before the budget existed and no copy could stand
// in for them, so refusing them would turn working bindings into dummies.
enum ps4_gpumem_admit ps4_gpumem_admit_nocopy(const ps4_gpumem_policy *p, uint64_t length, int has_holes);

// What a binding gets when its window span was refused (adm is a REFUSE value): 1 = a read-only
// copy of the bound range, 0 = nothing (the caller binds its dummy or fails, as before the budget).
// Only reads of ranges with holes, up to 64 MiB, are copied: GPU writes to a copy would never
// reach guest memory, and a span over nocopy_max implies a range far over the copy limit.
#define PS4_GPUMEM_COPY_MAX (64ull << 20)
int ps4_gpumem_refused_copy(enum ps4_gpumem_admit adm, int written, uint64_t size);

// Should a window last used at last_use_ns be released at now_ns? Windows idle for idle_ns are
// released always (idle_ns 0: never); while over budget, windows idle for press_ns.
int ps4_gpumem_should_release(const ps4_gpumem_policy *p, uint64_t now_ns, uint64_t last_use_ns,
                              int over_budget);

// Budget state with hysteresis: over when charged > budget, back under only below 90% of it,
// so a value at the limit does not flip the state (and the log) on every sample.
typedef struct ps4_gpumem_budget_state {
    int over;
    uint64_t times_over; // transitions into the over state
} ps4_gpumem_budget_state;
// Returns +1 when the state became over, -1 when it recovered, 0 when unchanged.
int ps4_gpumem_budget_update(ps4_gpumem_budget_state *st, const ps4_gpumem_policy *p, uint64_t charged);

// Over-budget purges with a back-off: the transient caches are purged at every over-budget sweep
// until 10 purges in a row did not lower the charged total (the memory over budget is then the
// device's own, e.g. textures, which purging cannot reach). The count restarts once the state is
// under budget or a purge helped again.
typedef struct ps4_gpumem_purge_state {
    uint32_t futile;          // consecutive purges without a lower charged total
    int have;                 // last_charged is valid
    uint64_t last_charged;    // charged total at the previous purge
} ps4_gpumem_purge_state;
// Returns 1 when a purge should run now (and records it).
int ps4_gpumem_purge_due(ps4_gpumem_purge_state *st, int over, uint64_t charged);

// Telemetry rate: a line is due on the first sample, every period_ns, and whenever one of
// wired, footprint, device or nocopy_distinct grew by step bytes since the last line.
typedef struct ps4_gpumem_log_state {
    int have;
    uint64_t t_ns;
    ps4_gpumem_sample last;
} ps4_gpumem_log_state;
int ps4_gpumem_log_due(ps4_gpumem_log_state *st, const ps4_gpumem_sample *s, uint64_t period_ns,
                       uint64_t step);

// Live no-copy buffers over guest windows: per-window reference counts give the distinct
// coverage without walking the buffers. The counters are written with atomic stores, so a
// sampler thread can read them (ps4_gpumem_windows_read) while the renderer adds and removes
// buffers; add/remove are called from one thread.
typedef struct ps4_gpumem_windows {
    uint16_t *refs;   // one count per window
    uint64_t nwin;    // windows in guest memory
    uint64_t win_size;
    uint64_t count, sum, distinct; // live buffers, their total length, covered bytes
} ps4_gpumem_windows;
int ps4_gpumem_windows_init(ps4_gpumem_windows *w, uint64_t mem_size, uint64_t win_size);
void ps4_gpumem_windows_free(ps4_gpumem_windows *w);
// A buffer of `length` bytes starting in window first_win and spanning n windows.
void ps4_gpumem_windows_add(ps4_gpumem_windows *w, uint64_t first_win, uint64_t n, uint64_t length);
void ps4_gpumem_windows_remove(ps4_gpumem_windows *w, uint64_t first_win, uint64_t n, uint64_t length);
// Copies the counters into s->nocopy_count / nocopy_sum / nocopy_distinct (any thread).
void ps4_gpumem_windows_read(const ps4_gpumem_windows *w, ps4_gpumem_sample *s);

// 1 if [p, p + len) has a hole: a page that is not mapped or not readable. That is what
// newBufferWithBytesNoCopy rejects (it accepts read-only pages); a copy must skip such pages.
// Read-only pages are not reported: host guest memory is always read-write (guest mprotect only
// changes bookkeeping), so a GPU-written binding over one cannot arise today.
int ps4_gpumem_range_has_holes(const void *p, uint64_t len);

// Calls fn(ctx, offset, n) for each mapped readable piece of [p, p + len), in order; returns
// the number of readable bytes. Used to copy a range with holes (the holes read as zero).
uint64_t ps4_gpumem_for_each_readable(const void *p, uint64_t len,
                                      void (*fn)(void *ctx, uint64_t offset, uint64_t n), void *ctx);

// ---- Texture cache eviction ----
// Sampled textures are detiled copies of guest memory: an evicted one is created and uploaded
// again on its next use. GPU-owned surfaces (render targets, depth, storage images) hold the only
// copy of what the GPU wrote; the cache evicts them only when superseded
// (TextureCache::EvictSuperseded), never by this policy.
typedef struct ps4_texcache_policy {
    uint64_t budget;   // sampled texture bytes kept; above it the cache evicts down to low_water
    uint64_t low_water;// 90% of budget
    uint64_t keep_ns;  // cache over its budget: textures used within keep_ns stay
    uint64_t press_ns; // GPU memory over budget: textures used within press_ns stay, all others go
} ps4_texcache_policy;
// tex_mb: PS4_GNM_TEX_CACHE_MB (NULL when unset; "0" = no cache budget, only GPU budget
// pressure evicts). Default: a twelfth of the GPU budget gp->budget, 546 MiB on 16 GB (U4 chapter 1
// keeps its 2 s working set under 512 MiB without an fps cost; 256 MiB thrashes). UINT64_MAX stays unlimited.
// keep_ms: PS4_GNM_TEX_KEEP_MS (default 2000). Both ages are at least 100 ms: a texture just
// looked up for the open command buffer is never a candidate, even before it is bound.
void ps4_texcache_policy_init(ps4_texcache_policy *p, const ps4_gpumem_policy *gp, const char *tex_mb,
                              const char *keep_ms);

// 1 when an eviction pass is worth running: GPU memory over budget, or the sampled bytes over
// the cache budget.
int ps4_texcache_evict_due(const ps4_texcache_policy *p, uint64_t sampled_bytes, int gpu_over);

typedef struct ps4_texcache_item {
    uint64_t last_ns;  // time of the last lookup (the commit time it was stamped with)
    uint64_t last_seq; // sequence number of the command buffer that last used it
    uint64_t bytes;
    uint64_t id;       // caller's handle
} ps4_texcache_item;
// Chooses the textures to evict out of items[0..n), whose bytes sum to `total`: it reorders
// items so that the victims come first and returns their count (their bytes in *freed).
// A texture is a candidate only when every command buffer that may use it has completed
// (last_seq <= completed_seq) and it was not used within keep_ns (press_ns when gpu_over).
// Least recently used candidates go first, until total - freed <= low_water; with gpu_over,
// every candidate goes.
uint64_t ps4_texcache_select(ps4_texcache_item *items, uint64_t n, uint64_t total, const ps4_texcache_policy *p,
                             int gpu_over, uint64_t now_ns, uint64_t completed_seq, uint64_t *freed);

// System inputs of a sample: wired (system-wide), phys_footprint, hw.memsize.
uint64_t ps4_gpumem_wired_bytes(void);
uint64_t ps4_gpumem_footprint_bytes(void);
uint64_t ps4_gpumem_mem_total(void);

// Formats one telemetry line (without newline) into buf.
void ps4_gpumem_format(char *buf, unsigned long size, const ps4_gpumem_sample *s, uint64_t wired_base,
                       const ps4_gpumem_policy *p);

// What this process's memory consists of, as one line: the dirty (and swapped) bytes of its VM regions,
// those in guest memory [guest, guest + guest_size) first (direct memory, which is shared with its
// physical backing; other pages; of these the ones at guest addresses with nothing mapped, `unmapped`:
// n sorted disjoint [start, end) ranges), then the largest VM tags (VM_MEMORY_*, <mach/vm_statistics.h>).
void ps4_gpumem_map_line(char *buf, unsigned long size, const void *guest, uint64_t guest_size,
                         const uint64_t (*unmapped)[2], uint64_t n);
// Bytes of [lo, hi) that lie in the n sorted disjoint ranges.
uint64_t ps4_gpumem_overlap(uint64_t lo, uint64_t hi, const uint64_t (*ranges)[2], uint64_t n);

// ---- Low-memory mode (PS4_LOW_MEMORY, docs/gpu-memory-budget.md) ----
// One switch for Macs with 8 GB (or tight 16 GB): smaller GPU and texture budgets, guest windows released after
// 2 s unused, pages at unmapped guest addresses given back every 10 s. word: PS4_LOW_MEMORY (NULL/"0"/junk = off,
// "1" = on, "auto" = on when hw.memsize <= 8 GiB). Each value is only a default: the explicit word
// (PS4_GNM_GPU_BUDGET_MB, PS4_GNM_TEX_CACHE_MB, PS4_GNM_GPU_WINDOW_IDLE_S, PS4_GNM_MEM_SCRUB) still wins.
// GPU budget: 30% of RAM clamped to [1536, 3072] MiB (2430 MiB on 8 GB); texture cache: a quarter of it, at least
// 512 MiB (607 MiB on 8 GB).
typedef struct ps4_lowmem_preset {
    int on;
    uint64_t gpu_budget_mb, tex_cache_mb, window_idle_s, scrub_s, window_mb;
    uint64_t staging_idle_s; // PS4_GNM_STAGING_IDLE_S default (10)
    uint64_t arena_keep;     // PS4_GNM_ARENA_KEEP default (4 free 4 MiB upload chunks instead of 16)
} ps4_lowmem_preset;
void ps4_lowmem_preset_init(ps4_lowmem_preset *p, uint64_t mem_total, const char *word);
// The value to use for one word: the environment's when set, else the preset's (as text in buf), else NULL.
const char *ps4_lowmem_pick(const char *env, int preset_on, uint64_t preset_value, char *buf, unsigned long size);

// A size cap under the preset (GPU budget, texture cache): the smaller of the explicit word and the preset's value.
// A title profile that raises a cache for big Macs (SotC: PS4_GNM_TEX_CACHE_MB=2560) must not undo the 8 GB caps;
// an explicit "0" (= no cache budget) or junk counts as unlimited, so the preset value is used. Preset off: as
// ps4_lowmem_pick. PS4_LOW_MEMORY_KEEP_WORDS=1 (keep_words) restores "explicit word wins" for the caps.
const char *ps4_lowmem_pick_cap(const char *env, int preset_on, uint64_t preset_value, int keep_words, char *buf,
                                unsigned long size);

// Idle-release words (PS4_GNM_STAGING_IDLE_S, PS4_GNM_PSO_IDLE_S, PS4_GNM_TEMPLATE_LAZY): seconds as a decimal
// integer in [1, 3600]; NULL/"0"/junk = off (0) unless the preset gives a default (preset_s, used only when env is
// NULL). Returns nanoseconds.
uint64_t ps4_gnm_idle_word_ns(const char *env, uint64_t preset_s);
// 1 when something last used at last_ns is idle at now_ns (idle_ns 0: never; a last use after now: not idle).
int ps4_gnm_idle_due(uint64_t now_ns, uint64_t last_ns, uint64_t idle_ns);

// Renderer activity clock for the idle decisions taken at Commit (guest windows, guest pages, staging, textures,
// pipelines: g_mem.tick). It follows the wall clock from commit to commit, but one gap longer than max_step_ns
// (a stall: a live compile, a GPU command buffer of a second, the process stopped by vmmap or a debugger) adds
// only max_step_ns. Otherwise a stall ages every window past press_ns at once, the first commit after it releases
// them all, and the next binds re-make them while the released buffers still live for the open command buffer:
// the no-copy total doubles past the working-set limit (sotcoom 12-24). max_step_ns 0: the wall clock as before.
// A wall clock that did not move (or went back) leaves the clock where it is.
uint64_t ps4_gpumem_activity_step(uint64_t act_ns, uint64_t prev_wall_ns, uint64_t wall_ns, uint64_t max_step_ns);
// PS4_GNM_IDLE_STALL_MS=<ms> (0..10000; 0 = off): max_step_ns of the activity clock. Unset or not a number: 250 ms
// in low-memory mode (preset_on), off otherwise.
uint64_t ps4_gpumem_stall_word_ns(const char *env, int preset_on);
// Free 4 MiB upload-arena chunks kept: PS4_GNM_ARENA_KEEP (positive) wins, else the preset's arena_keep, else stock.
unsigned long ps4_gnm_arena_keep(const char *env, const ps4_lowmem_preset *preset, unsigned long stock);

// Size of the shared no-copy window a small guest range is bound through (PS4_GNM_WINDOW_MB; 16 MiB stock, 4 MiB
// with the low-memory preset). A no-copy buffer wires every page it covers, so a smaller window pins less. `env`
// is the word (NULL = unset); a value that is not a power of two in [2, 64] is ignored. Returns bytes.
#define PS4_GNM_SUBWINDOW_DEFAULT_MB 16ull
uint64_t ps4_gnm_subwindow_bytes(const char *env, const ps4_lowmem_preset *preset);
// PS4_GNM_WINDOW_KB (default off): a small-range window below 2 MiB, a power of two in [64, 1024] KiB; it wins over
// the size above (`mb_bytes`, from ps4_gnm_subwindow_bytes). Anything else (NULL, "", not a power of two, out of the
// range) keeps `mb_bytes`. SotC 8 GB census (PS4_GNM_MEM_KINDS): binds asked for about a quarter of the 4 MiB windows.
uint64_t ps4_gnm_subwindow_kb_bytes(const char *env, uint64_t mb_bytes);
// The alignment of a small range that crosses a sub-window boundary: 2 MiB, or the sub-window when it is smaller.
uint64_t ps4_gnm_cross_align_bytes(uint64_t subwindow);
// The grain the no-copy accounting counts distinct bytes in: 2 MiB, or the sub-window down to 256 KiB, so windows
// smaller than 2 MiB are not counted as 2 MiB each.
uint64_t ps4_gnm_acct_grain_bytes(uint64_t subwindow);

// ---- System memory pressure (PS4_GNM_MEMPRESSURE, or on with PS4_LOW_MEMORY) ----
// A DISPATCH_SOURCE_TYPE_MEMORYPRESSURE event holds the renderer in its over-budget state (idle windows and
// sampled textures released, staging caches purged) for a while, as if the GPU budget were exceeded.
// level: the dispatch flags (1 NORMAL, 2 WARN, 4 CRITICAL). Returns the new hold end: WARN 10 s, CRITICAL 30 s
// after now_ns (never earlier than the current until_ns); NORMAL ends the hold (0).
uint64_t ps4_gpumem_pressure_until(unsigned long level, uint64_t now_ns, uint64_t until_ns);
// Over-budget state the renderer acts on: the budget's own, or a pressure hold not yet ended.
int ps4_gpumem_effective_over(int budget_over, uint64_t now_ns, uint64_t pressure_until_ns);

// ---- GPU out-of-memory guard (PS4_GNM_OOM_GUARD=1, default off) ----
// A command buffer that Metal fails with an out-of-memory error loses its GPU work; the game then reads garbage
// and can ask for huge draw captures, so device memory runs away. With the guard, such a failure holds the
// renderer over budget for 30 s and asks for an immediate purge, draw captures are capped per frame, and while
// the charged total is above 1.5 x RAM no new device buffer over 16 MiB is made.
typedef struct ps4_oomguard {
    int on;
    uint64_t capture_frame_bytes; // captured vertices per frame at most (0 = no cap)
    uint64_t refuse_charged;      // charged total above which large buffers are refused (0 = never)
} ps4_oomguard;
#define PS4_GNM_OOM_HOLD_NS 30000000000ull
#define PS4_GNM_OOM_REFUSE_BYTES (16ull << 20)
// word: PS4_GNM_OOM_GUARD ("1" = on). capture_mb: PS4_GNM_CAPTURE_FRAME_MB (NULL or junk = 256, "0" = no cap).
void ps4_oomguard_init(ps4_oomguard *g, const char *word, const char *capture_mb, uint64_t mem_total);
// 1 for Metal's out-of-memory failure: MTLCommandBufferErrorOutOfMemory (8 in MTLCommandBufferErrorDomain), or a
// description or userInfo text naming it. Metal 4 reports the failed commit as MTL4CommandQueueErrorDomain error 1
// ("The operation couldn't be completed") and names the out-of-memory only in the underlying errors of userInfo.
// Any argument may be NULL.
int ps4_gpumem_is_oom(const char *domain, long code, const char *description, const char *user_info);
// The hold end after a failure at now_ns (never earlier than until_ns).
uint64_t ps4_gpumem_oom_hold(uint64_t now_ns, uint64_t until_ns);
// Which failures get a log line: the first 3, then the powers of two (n counts from 1).
int ps4_gpumem_oom_log_due(uint64_t n);
// Captured vertex bytes of the current frame. A new window starts with a new frame, or after 1 s without one
// (a game that stopped presenting must not lose every later capture).
typedef struct ps4_capture_window {
    uint64_t frame, start_ns, used;
} ps4_capture_window;
// 1 and counted when `bytes` more may be captured in this frame; 0 when the draw must be skipped.
int ps4_capture_admit(ps4_capture_window *w, const ps4_oomguard *g, uint64_t frame, uint64_t now_ns, uint64_t bytes);
// 1 when a new device buffer of `bytes` must not be made.
int ps4_oomguard_refuse(const ps4_oomguard *g, uint64_t charged, uint64_t bytes);

// ---- upload arena cap (PS4_GNM_ARENA_CAP=1, default off) ----
// The upload arena's buffers (4 MiB chunks, and a buffer of its own for a request over 4 MiB) are held until their
// command buffer completes. With the cap, a buffer a request needs is admitted against: the arena's buffers in
// flight (PS4_GNM_ARENA_INFLIGHT_MB, default 1024; chunks and large ones), and for a large one also the frame's
// large-request bytes (PS4_GNM_ARENA_FRAME_MB, default 256) and the device's working-set limit
// (recommendedMaxWorkingSetSize). A refused buffer fails its Alloc: the draw is skipped (SkipReason::Arena)
// instead of device memory running away (SotC 8 GB after out-of-memory failures). "0" = that bound off.
typedef struct ps4_arena_cap {
    int on;
    uint64_t frame_bytes, inflight_bytes; // 0 = no bound
} ps4_arena_cap;
void ps4_arena_cap_init(ps4_arena_cap *c, const char *word, const char *frame_mb, const char *inflight_mb);
// 1 (a large one counted in the window) when the buffer may be handed out. size: the buffer's bytes (a chunk's for a
// small request); inflight: the arena's bytes in flight; device_bytes / workset_bytes: currentAllocatedSize and
// recommendedMaxWorkingSetSize (workset 0 = no bound). The window is ps4_capture_admit's (a new frame, or 1 s
// without one, starts it empty).
int ps4_arena_admit(const ps4_arena_cap *c, ps4_capture_window *w, uint64_t frame, uint64_t now_ns, uint64_t size,
                    int big, uint64_t inflight, uint64_t device_bytes, uint64_t workset_bytes);

// ---- exit after a crash (encq::HoldForCrashExit) ----
// 1 when the exit thread must take the encoder's state before the exit handlers go on: only after a crash,
// not when this thread owns it already (owned_depth > 0), not with word "0" (PS4_GNM_EXIT_HOLD=0).
int ps4_gnm_exit_hold_due(int crashing, const char *word, int owned_depth);

// ---- 8 GB hard cap, guard default, back-off, window reuse (box8panic: the 3 kernel panics on an 8 GB M2 all came
// from runs at the IOGPU wired cap with out-of-memory command buffers and heavy no-copy window churn) ----
// Hard cap on the charged total (PS4_GNM_HARD_CAP_MB): env "0" = off, a positive number = that many MiB; unset or
// junk: in low-memory mode 80 % of the GPU's working-set limit (recommendedMaxWorkingSetSize = the IOGPU wired cap,
// 5461 MiB on 8 GB -> 4369 MiB), or of iogpu.wired_limit_mb when that is set lower; otherwise off (0). Above it the
// renderer refuses large new device buffers, purges at once and gives sticky windows up (see below).
uint64_t ps4_gpumem_hard_cap(const char *env_mb, int lowmem_on, uint64_t workset, uint64_t wired_limit_mb);
// What the hard cap is compared with: the larger of the charged total and MTLDevice.currentAllocatedSize. The GPU driver
// counts every no-copy buffer at its full length (overlapping windows more than once), as currentAllocatedSize does, so
// the charged total alone (each window once) stayed under the cap while the driver sat at its limit (box8 ofprep_sm:
// charged 4121, device 4782 MiB, accelerator 5416 of 5461 MiB).
uint64_t ps4_gpumem_hard_bytes(uint64_t charged, uint64_t device);
// Gap to the next purge while over the hard cap: 2 s after a purge that lowered the hard bytes by 64 MiB or more, else
// twice the previous gap up to 32 s (a purge that cannot help must not churn the caches every 2 s). prev_gap 0: 2 s.
uint64_t ps4_gpumem_hard_purge_gap(uint64_t prev_gap_ns, uint64_t before, uint64_t after);
// The out-of-memory guard with its 8 GB default: word "1" on, "0" off, unset/junk on in low-memory mode. Large
// buffers are refused above hard_cap (0: 1.5 x RAM, as ps4_oomguard_init).
void ps4_oomguard_init2(ps4_oomguard *g, const char *word, const char *capture_mb, uint64_t mem_total, int lowmem_on,
                        uint64_t hard_cap);
// Back-off after an out-of-memory command buffer (PS4_GNM_OOM_BACKOFF_MS, 1..60000; unset/junk 10000 with the
// guard on; "0" or the guard off = none): for that long a new command buffer first waits (bounded) for the ones in
// flight, so the renderer does not keep queueing work at the cap. Returns ns.
uint64_t ps4_gnm_oom_backoff_ns(const char *env, int guard_on);
// 1 when a new command buffer must wait: inside the back-off (now < until) with command buffers in flight.
int ps4_gnm_backoff_due(uint64_t now_ns, uint64_t until_ns, uint64_t inflight);
// No-copy window reuse (PS4_GNM_WINDOW_REUSE seconds, 1..600; unset/junk 10 in low-memory mode, else off; "0"
// off): a window made again within that time after its release "bounced" and becomes sticky: it is kept while
// bound within the reuse time instead of being released after press_ns / idle_ns, unless the hard cap is passed.
// Each bounce wired and unwired its pages and changed the residency sets (952 windows, 5.4 GB in 151 s, box8).
uint64_t ps4_gnm_window_reuse_ns(const char *env, int lowmem_on);
int ps4_gnm_window_bounced(uint64_t released_at_ns, uint64_t now_ns, uint64_t reuse_ns);
// ps4_gpumem_should_release with stickiness: a sticky window (reuse_ns != 0) is released only once idle for
// reuse_ns, or over the hard cap (hard_over) after press_ns; any other window as ps4_gpumem_should_release.
int ps4_gpumem_should_release2(const ps4_gpumem_policy *p, uint64_t now_ns, uint64_t last_use_ns, int over_budget,
                               int sticky, int hard_over, uint64_t reuse_ns);

// ---- GPU quiesce at exit (PS4_GNM_EXIT_QUIESCE, default on) ----
// On the way out (ps4_host_quit, the crash exit) the backend commits nothing more and waits up to the returned
// milliseconds for the command buffers in flight: an exit with work on the GPU raced the driver's teardown into
// a kernel panic on an 8 GB M2 (box8panic). word "0" = off (returns 0); ms: PS4_GNM_EXIT_QUIESCE_MS, 1..30000,
// unset or junk = 3000.
uint64_t ps4_gnm_exit_quiesce_ms(const char *word, const char *ms);

// ---- GPU out-of-memory probe (PS4_GNM_OOM_PROBE=1, default off; log only) ----
// What a command buffer held, carried with its completion record.
typedef struct ps4_oomprobe_cb {
    uint32_t draws, mesh_draws, dispatches, passes;
    uint64_t mesh_groups, patches;       // mesh draws: object threadgroups (DrawMesh's first argument), patches
    uint64_t arena_bytes, arena_largest; // upload arena memory asked for, the largest request
    uint64_t chunk_bytes;                // the arena buffers it holds until it completes
    uint64_t arena_made, arena_made_bytes; // arena buffers made since start, at its commit
} ps4_oomprobe_cb;
// Which command buffers passed and which failed out of memory, by their mesh draws.
typedef struct ps4_oomprobe_stats {
    uint64_t mesh_ok, mesh_failed, plain_ok, plain_failed;
    uint64_t min_failed_groups, max_passed_groups; // over buffers with mesh draws; min is UINT64_MAX before one fails
} ps4_oomprobe_stats;
void ps4_oomprobe_stats_init(ps4_oomprobe_stats *s);
void ps4_oomprobe_stats_add(ps4_oomprobe_stats *s, const ps4_oomprobe_cb *cb, int oom_failed);
// Which failures get a probe line: the first 8, then the powers of two (n counts from 1).
int ps4_oomprobe_log_due(uint64_t n);
// Upload arena use per call site (keyed by source line). Requests over PS4_OOMPROBE_BIG are counted apart.
#define PS4_OOMPROBE_SITES 64
#define PS4_OOMPROBE_BIG (4ull << 20)
typedef struct ps4_oomprobe_site {
    int line; // 0: free slot
    const char *fn;
    uint64_t count, bytes, big_count, big_bytes, big_largest;
} ps4_oomprobe_site;
void ps4_oomprobe_site_add(ps4_oomprobe_site t[PS4_OOMPROBE_SITES], int line, const char *fn, uint64_t bytes);
// "fn:line n=N X.X MiB (big N max M MiB); ..." of the `top` sites with the most bytes. Returns the sites in use.
int ps4_oomprobe_site_format(char *out, size_t cap, const ps4_oomprobe_site t[PS4_OOMPROBE_SITES], int top);

// ---- Tessellation path fallback (PS4_GNM_TESS=auto, default off) ----
// On a machine whose GPU fails command buffers holding mesh-shader tessellation draws out of memory (8 GB M2:
// 0 of 76k buffers without mesh draws failed, ~half of those with them; at 3.8-4.3 of 5.5 GB allocated, so not a
// working-set or per-buffer size limit), the mesh path loses whole command buffers (missing effects). With
// "auto" the mesh tessellator runs until the first such failure; from then on, for the rest of the process,
// tessellated draws take the compute tessellator. Sticky: the failures are device-wide and do not stop once begun,
// a re-probe would cost a failed buffer (and its picture) each time, and the compute pipelines stay built.
typedef struct ps4_tess_auto {
    int on;        // PS4_GNM_TESS=auto
    int switched;  // the compute tessellator was chosen
    uint64_t oom_mesh_failures; // out-of-memory failures of buffers with mesh draws seen (incl. those after)
} ps4_tess_auto;
// word: PS4_GNM_TESS.
void ps4_tess_auto_init(ps4_tess_auto *t, const char *word);
// A completed command buffer: failed / out of memory / the mesh draws it held. 1 exactly once: at the first
// out-of-memory failure of a buffer with mesh draws while on (the caller switches and logs). Not thread-safe:
// callers serialise (one completion thread, or a lock).
int ps4_tess_auto_note(ps4_tess_auto *t, int failed, int oom, uint32_t mesh_draws);

#ifdef __cplusplus
}
#endif
