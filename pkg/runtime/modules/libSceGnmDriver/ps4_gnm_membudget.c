// GPU memory accounting and budget decisions (see ps4_gnm_membudget.h).
#include "ps4_gnm_membudget.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/sysctl.h>
#endif

uint64_t ps4_gpumem_charged(const ps4_gpumem_sample *s) {
    const uint64_t own = s->device > s->nocopy_sum ? s->device - s->nocopy_sum : 0;
    return own + s->nocopy_distinct;
}

// Parses a positive decimal number; returns 0 for NULL, empty, junk or overflow.
static uint64_t parse_u64(const char *v) {
    if (!v || !*v) return 0;
    uint64_t n = 0;
    for (const char *c = v; *c; ++c) {
        if (*c < '0' || *c > '9') return 0;
        if (n > (UINT64_MAX - 9) / 10) return 0;
        n = n * 10 + (uint64_t)(*c - '0');
    }
    return n;
}

void ps4_gpumem_policy_init(ps4_gpumem_policy *p, uint64_t mem_total, const char *budget_pct,
                            const char *budget_mb, const char *idle_s) {
    memset(p, 0, sizeof(*p));
    p->mem_total = mem_total;
    const uint64_t mb = parse_u64(budget_mb);
    if (mb && mb <= (UINT64_MAX >> 20)) {
        p->budget = mb << 20;
    } else {
        uint64_t pct = parse_u64(budget_pct);
        if (!pct) pct = 65; // unset or not a number: 65% for PS4 unified memory
        if (pct < 5) pct = 5;
        if (pct > 90) pct = 90;
        // hw.memsize unknown: no budget rather than one of 0 that would always be exceeded
        p->budget = mem_total ? mem_total / 100 * pct : UINT64_MAX;
        if (mem_total >= (8ull << 30) && p->budget < (5300ull << 20)) {
            p->budget = 5300ull << 20; // Ensure 5.3 GB available for PS4 AAA titles on 8GB+ Mac
        }
    }
    p->nocopy_warn = 1ull << 30;
    p->nocopy_max = 2ull << 30;
    const uint64_t idle = idle_s ? parse_u64(idle_s) : 6;
    // "0" disables idle release; junk keeps the default
    const int idle_zero = idle_s && idle_s[0] == '0' && idle_s[1] == 0;
    p->idle_ns = idle_zero ? 0 : (idle ? idle : 6) * 1000000000ull;
    p->press_ns = 1000000000ull; // 1.0s under pressure to prevent per-frame window thrashing
}

void ps4_texcache_policy_init(ps4_texcache_policy *p, const ps4_gpumem_policy *gp, const char *tex_mb,
                              const char *keep_ms) {
    memset(p, 0, sizeof(*p));
    const uint64_t mb = parse_u64(tex_mb);
    const int mb_zero = tex_mb && tex_mb[0] == '0' && tex_mb[1] == 0;
    if (mb_zero) p->budget = UINT64_MAX;
    else if (mb && mb <= (UINT64_MAX >> 20)) p->budget = mb << 20;
    else {
        // Default: 1/3 of the GPU budget, with a floor of 1024 MiB (if memory permits)
        // to prevent thrashing in modern AAA titles that actively stream ~700-1000 MiB of textures.
        uint64_t b = gp->budget == UINT64_MAX ? UINT64_MAX : gp->budget / 3;
        if (b != UINT64_MAX && b < (1024ull << 20) && gp->mem_total >= (6ull << 30)) {
            b = 1024ull << 20;
        }
        p->budget = b;
    }
    p->low_water = p->budget == UINT64_MAX ? UINT64_MAX : p->budget / 10 * 9;
    uint64_t keep = keep_ms ? parse_u64(keep_ms) : 2000;
    if (!keep) keep = 2000;
    if (keep < 100) keep = 100;
    p->keep_ns = keep * 1000000ull;
    p->press_ns = gp->press_ns < 1000000000ull ? 1000000000ull : gp->press_ns;
}

int ps4_texcache_evict_due(const ps4_texcache_policy *p, uint64_t sampled_bytes, int gpu_over) {
    return gpu_over || sampled_bytes > p->budget;
}

static int texcache_lru_cmp(const void *a, const void *b) {
    const ps4_texcache_item *x = (const ps4_texcache_item *)a, *y = (const ps4_texcache_item *)b;
    if (x->last_ns != y->last_ns) return x->last_ns < y->last_ns ? -1 : 1;
    if (x->last_seq != y->last_seq) return x->last_seq < y->last_seq ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

uint64_t ps4_texcache_select(ps4_texcache_item *items, uint64_t n, uint64_t total, const ps4_texcache_policy *p,
                             int gpu_over, uint64_t now_ns, uint64_t completed_seq, uint64_t *freed) {
    *freed = 0;
    if (!ps4_texcache_evict_due(p, total, gpu_over)) return 0;
    const uint64_t min_age = gpu_over ? p->press_ns : p->keep_ns;
    // candidates to the front
    uint64_t m = 0;
    for (uint64_t i = 0; i < n; ++i) {
        const ps4_texcache_item it = items[i];
        if (it.last_seq > completed_seq) continue;            // a command buffer may still use it
        if (now_ns < it.last_ns || now_ns - it.last_ns < min_age) continue; // used recently
        items[i] = items[m];
        items[m++] = it;
    }
    qsort(items, (size_t)m, sizeof(*items), texcache_lru_cmp);
    const uint64_t target =
        (gpu_over && p->low_water != UINT64_MAX) ? p->low_water / 2 : p->low_water;
    const uint64_t max_count = (gpu_over || (p->budget != UINT64_MAX && total > p->budget * 2)) ? UINT64_MAX : 64ull;
    const uint64_t max_bytes = (gpu_over || (p->budget != UINT64_MAX && total > p->budget * 2)) ? UINT64_MAX : (32ull << 20);
    uint64_t k = 0;
    while (k < m && *freed < total && total - *freed > target && k < max_count && *freed < max_bytes)
        *freed += items[k++].bytes;
    return k;
}

enum ps4_gpumem_admit ps4_gpumem_admit_nocopy(const ps4_gpumem_policy *p, uint64_t length, int has_holes) {
    if (length > p->nocopy_max) return PS4_GPUMEM_REFUSE_TOO_LARGE;
    if (has_holes) return PS4_GPUMEM_REFUSE_HOLES;
    return length > p->nocopy_warn ? PS4_GPUMEM_ADMIT_LARGE : PS4_GPUMEM_ADMIT;
}

int ps4_gpumem_refused_copy(enum ps4_gpumem_admit adm, int written, uint64_t size) {
    return adm == PS4_GPUMEM_REFUSE_HOLES && !written && size <= PS4_GPUMEM_COPY_MAX;
}

int ps4_gpumem_should_release(const ps4_gpumem_policy *p, uint64_t now_ns, uint64_t last_use_ns,
                              int over_budget) {
    if (now_ns < last_use_ns) return 0;
    const uint64_t idle = now_ns - last_use_ns;
    if (p->idle_ns && idle >= p->idle_ns) return 1;
    return over_budget && idle >= p->press_ns;
}

int ps4_gpumem_budget_update(ps4_gpumem_budget_state *st, const ps4_gpumem_policy *p, uint64_t charged) {
    if (!st->over && charged > p->budget) {
        st->over = 1;
        st->times_over++;
        return 1;
    }
    if (st->over && charged < p->budget / 10 * 9) {
        st->over = 0;
        return -1;
    }
    return 0;
}

int ps4_gpumem_purge_due(ps4_gpumem_purge_state *st, int over, uint64_t charged) {
    if (!over) {
        st->futile = 0;
        st->have = 0;
        return 0;
    }
    if (st->have) {
        if (charged < st->last_charged) st->futile = 0;
        else st->futile++;
    }
    if (st->futile >= 10) {
        st->last_charged = charged; // a later drop (e.g. textures freed) re-enables purging
        return 0;
    }
    st->have = 1;
    st->last_charged = charged;
    return 1;
}

int ps4_gpumem_log_due(ps4_gpumem_log_state *st, const ps4_gpumem_sample *s, uint64_t period_ns,
                       uint64_t step) {
    int due = !st->have || s->t_ns - st->t_ns >= period_ns;
    const uint64_t now[4] = {s->wired, s->footprint, s->device, s->nocopy_distinct};
    const uint64_t was[4] = {st->last.wired, st->last.footprint, st->last.device, st->last.nocopy_distinct};
    for (int i = 0; i < 4 && !due; ++i) due = now[i] >= was[i] + step;
    if (!due) return 0;
    st->have = 1;
    st->t_ns = s->t_ns;
    st->last = *s;
    return 1;
}

int ps4_gpumem_windows_init(ps4_gpumem_windows *w, uint64_t mem_size, uint64_t win_size) {
    memset(w, 0, sizeof(*w));
    if (!win_size) return 0;
    w->win_size = win_size;
    w->nwin = (mem_size + win_size - 1) / win_size;
    w->refs = (uint16_t *)calloc(w->nwin ? w->nwin : 1, sizeof(uint16_t));
    return w->refs != NULL;
}

void ps4_gpumem_windows_free(ps4_gpumem_windows *w) {
    free(w->refs);
    memset(w, 0, sizeof(*w));
}

void ps4_gpumem_windows_add(ps4_gpumem_windows *w, uint64_t first_win, uint64_t n, uint64_t length) {
    uint64_t newly = 0;
    for (uint64_t i = first_win; i < first_win + n && i < w->nwin; ++i)
        if (w->refs[i]++ == 0) newly++;
    __atomic_store_n(&w->count, w->count + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&w->sum, w->sum + length, __ATOMIC_RELAXED);
    __atomic_store_n(&w->distinct, w->distinct + newly * w->win_size, __ATOMIC_RELAXED);
}

void ps4_gpumem_windows_remove(ps4_gpumem_windows *w, uint64_t first_win, uint64_t n, uint64_t length) {
    uint64_t freed = 0;
    for (uint64_t i = first_win; i < first_win + n && i < w->nwin; ++i)
        if (w->refs[i] && --w->refs[i] == 0) freed++;
    __atomic_store_n(&w->count, w->count ? w->count - 1 : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&w->sum, w->sum > length ? w->sum - length : 0, __ATOMIC_RELAXED);
    const uint64_t fb = freed * w->win_size;
    __atomic_store_n(&w->distinct, w->distinct > fb ? w->distinct - fb : 0, __ATOMIC_RELAXED);
}

void ps4_gpumem_windows_read(const ps4_gpumem_windows *w, ps4_gpumem_sample *s) {
    s->nocopy_count = __atomic_load_n(&w->count, __ATOMIC_RELAXED);
    s->nocopy_sum = __atomic_load_n(&w->sum, __ATOMIC_RELAXED);
    s->nocopy_distinct = __atomic_load_n(&w->distinct, __ATOMIC_RELAXED);
}

#if defined(__APPLE__)
// Walks the VM regions over [p, p + len): fn gets each readable piece. Returns the bytes passed
// to fn; *hole is set when some part is unmapped or not readable.
static uint64_t walk_regions(const void *p, uint64_t len, int *hole,
                             void (*fn)(void *ctx, uint64_t offset, uint64_t n), void *ctx) {
    const mach_vm_address_t start = (mach_vm_address_t)(uintptr_t)p, end = start + len;
    mach_vm_address_t cur = start;
    uint64_t good = 0;
    *hole = 0;
    while (cur < end) {
        mach_vm_address_t addr = cur;
        mach_vm_size_t size = 0;
        vm_region_basic_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t obj = MACH_PORT_NULL;
        const kern_return_t kr = mach_vm_region(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                                                (vm_region_info_t)&info, &count, &obj);
        if (kr != KERN_SUCCESS || addr >= end) { // nothing mapped from cur to the end
            *hole = 1;
            break;
        }
        if (addr > cur) *hole = 1; // unmapped gap before this region
        const mach_vm_address_t a = addr, b = addr + size < end ? addr + size : end;
        if (info.protection & VM_PROT_READ) {
            if (fn) fn(ctx, a - start, b - a);
            good += b - a;
        } else {
            *hole = 1;
        }
        cur = b;
    }
    return good;
}
#endif

int ps4_gpumem_range_has_holes(const void *p, uint64_t len) {
#if defined(__APPLE__)
    int hole = 0;
    walk_regions(p, len, &hole, NULL, NULL);
    return hole;
#else
    (void)p;
    (void)len;
    return 0;
#endif
}

uint64_t ps4_gpumem_for_each_readable(const void *p, uint64_t len,
                                      void (*fn)(void *ctx, uint64_t offset, uint64_t n), void *ctx) {
#if defined(__APPLE__)
    int hole = 0;
    return walk_regions(p, len, &hole, fn, ctx);
#else
    if (fn) fn(ctx, 0, len);
    return len;
#endif
}

uint64_t ps4_gpumem_wired_bytes(void) {
#if defined(__APPLE__)
    vm_statistics64_data_t st;
    mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&st, &n) != KERN_SUCCESS) return 0;
    return (uint64_t)st.wire_count * vm_kernel_page_size;
#else
    return 0;
#endif
}

uint64_t ps4_gpumem_footprint_bytes(void) {
#if defined(__APPLE__)
    task_vm_info_data_t info;
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &n) != KERN_SUCCESS) return 0;
    return info.phys_footprint;
#else
    return 0;
#endif
}

uint64_t ps4_gpumem_mem_total(void) {
#if defined(__APPLE__)
    uint64_t v = 0;
    size_t sz = sizeof(v);
    if (sysctlbyname("hw.memsize", &v, &sz, NULL, 0) != 0) return 0;
    return v;
#else
    return 0;
#endif
}

void ps4_gpumem_format(char *buf, unsigned long size, const ps4_gpumem_sample *s, uint64_t wired_base,
                       const ps4_gpumem_policy *p) {
    const long long wired_delta = ((long long)s->wired - (long long)wired_base) >> 20;
    snprintf(buf, size,
             "charged %llu/%llu MiB (device %llu MiB incl. no-copy %llu MiB; no-copy buffers %llu covering %llu MiB); "
             "wired %llu MiB (%+lld since start); footprint %llu MiB",
             (unsigned long long)(ps4_gpumem_charged(s) >> 20), (unsigned long long)(p->budget >> 20),
             (unsigned long long)(s->device >> 20), (unsigned long long)(s->nocopy_sum >> 20),
             (unsigned long long)s->nocopy_count, (unsigned long long)(s->nocopy_distinct >> 20),
             (unsigned long long)(s->wired >> 20), wired_delta, (unsigned long long)(s->footprint >> 20));
}

uint64_t ps4_gpumem_overlap(uint64_t lo, uint64_t hi, const uint64_t (*ranges)[2], uint64_t n) {
    uint64_t a = 0, b = n, sum = 0; // the first range that ends above lo
    while (a < b) {
        const uint64_t mid = a + (b - a) / 2;
        if (ranges[mid][1] <= lo) a = mid + 1;
        else b = mid;
    }
    for (; a < n && ranges[a][0] < hi; ++a) {
        const uint64_t s = ranges[a][0] > lo ? ranges[a][0] : lo, e = ranges[a][1] < hi ? ranges[a][1] : hi;
        if (e > s) sum += e - s;
    }
    return sum;
}

void ps4_gpumem_map_line(char *buf, unsigned long size, const void *guest, uint64_t guest_size,
                         const uint64_t (*unmapped)[2], uint64_t n) {
#if defined(__APPLE__)
    uint64_t tag[256] = {0}, direct = 0, other = 0, stray = 0, regions = 0;
    const uint64_t g0 = (uint64_t)(uintptr_t)guest, g1 = g0 + guest_size;
    mach_vm_address_t addr = 0;
    natural_t depth = 0;
    for (;;) {
        mach_vm_size_t len = 0;
        vm_region_submap_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (mach_vm_region_recurse(mach_task_self(), &addr, &len, &depth, (vm_region_recurse_info_t)&info, &count) != KERN_SUCCESS)
            break;
        if (info.is_submap) { // the shared cache: look inside
            depth++;
            continue;
        }
        regions++;
        const uint64_t dirty = ((uint64_t)info.pages_dirtied + info.pages_swapped_out) * vm_kernel_page_size;
        if (addr >= g0 && addr < g1) {
            if (info.share_mode == SM_SHARED || info.share_mode == SM_TRUESHARED) {
                direct += dirty;
            } else {
                other += dirty;
                // a region may be partly unmapped for the guest: its dirty pages are split by length
                if (dirty && len) stray += (uint64_t)((double)dirty * (double)ps4_gpumem_overlap(addr - g0, addr - g0 + len, unmapped, n) / (double)len);
            }
        } else {
            tag[info.user_tag & 255] += dirty;
        }
        addr += len;
    }
    int at = snprintf(buf, size, "process map: guest direct memory %llu MiB, other guest pages %llu MiB (about %llu MiB where "
                                 "nothing is mapped); %llu regions; MiB by VM tag:",
                      (unsigned long long)(direct >> 20), (unsigned long long)(other >> 20),
                      (unsigned long long)(stray >> 20), (unsigned long long)regions);
    for (int k = 0; k < 10 && at > 0 && (unsigned long)at < size; ++k) {
        int best = 0;
        for (int i = 1; i < 256; ++i)
            if (tag[i] > tag[best]) best = i;
        if (tag[best] < (1ull << 20)) break;
        at += snprintf(buf + at, size - (unsigned long)at, " %d:%llu", best, (unsigned long long)(tag[best] >> 20));
        tag[best] = 0;
    }
#else
    (void)guest; (void)guest_size; (void)unmapped; (void)n;
    if (size) buf[0] = 0;
#endif
}

void ps4_lowmem_preset_init(ps4_lowmem_preset *p, uint64_t mem_total, const char *word) {
    memset(p, 0, sizeof(*p));
    if (!word) return;
    if (strcmp(word, "1") == 0) p->on = 1;
    else if (strcmp(word, "auto") == 0) p->on = mem_total && mem_total <= (8ull << 30);
    if (!p->on) return;
    uint64_t mb = mem_total ? (mem_total >> 20) / 100 * 30 : 2048;
    if (mb < 1536) mb = 1536;
    if (mb > 3072) mb = 3072;
    p->gpu_budget_mb = mb;
    p->tex_cache_mb = mb / 4 < 512 ? 512 : mb / 4;
    p->window_idle_s = 2;
    p->scrub_s = 10;
    p->window_mb = 4;
    p->staging_idle_s = 10;
    p->arena_keep = 4;
}

const char *ps4_lowmem_pick_cap(const char *env, int preset_on, uint64_t preset_value, int keep_words, char *buf,
                                unsigned long size) {
    if (!preset_on || keep_words || !buf || size < 2) return ps4_lowmem_pick(env, preset_on, preset_value, buf, size);
    if (env) {
        char *e = NULL;
        const unsigned long long v = strtoull(env, &e, 10);
        if (e != env && e && !*e && v > 0 && v <= preset_value) return env;
    }
    snprintf(buf, size, "%llu", (unsigned long long)preset_value);
    return buf;
}

uint64_t ps4_gnm_idle_word_ns(const char *env, uint64_t preset_s) {
    uint64_t s = env ? 0 : preset_s;
    if (env && *env) {
        char *e = NULL;
        const unsigned long long v = strtoull(env, &e, 10);
        if (e && !*e && v >= 1 && v <= 3600) s = v;
    }
    return s * 1000000000ull;
}

int ps4_gnm_idle_due(uint64_t now_ns, uint64_t last_ns, uint64_t idle_ns) {
    return idle_ns && now_ns >= last_ns && now_ns - last_ns >= idle_ns;
}

uint64_t ps4_gpumem_activity_step(uint64_t act_ns, uint64_t prev_wall_ns, uint64_t wall_ns, uint64_t max_step_ns) {
    if (wall_ns <= prev_wall_ns) return act_ns;
    uint64_t d = wall_ns - prev_wall_ns;
    if (max_step_ns && d > max_step_ns) d = max_step_ns;
    return act_ns + d;
}

uint64_t ps4_gpumem_stall_word_ns(const char *env, int preset_on) {
    const uint64_t def = preset_on ? 250ull * 1000000ull : 0;
    if (!env || !*env) return def;
    char *e = NULL;
    const unsigned long long v = strtoull(env, &e, 10);
    if (e == env || !e || *e) return def;
    return v <= 10000 ? v * 1000000ull : 0;
}

unsigned long ps4_gnm_arena_keep(const char *env, const ps4_lowmem_preset *preset, unsigned long stock) {
    if (env && *env) {
        char *e = NULL;
        const unsigned long long v = strtoull(env, &e, 10);
        if (e && !*e && v > 0 && v <= 4096) return (unsigned long)v;
    }
    if (preset && preset->on && preset->arena_keep) return (unsigned long)preset->arena_keep;
    return stock;
}

uint64_t ps4_gnm_subwindow_bytes(const char *env, const ps4_lowmem_preset *preset) {
    uint64_t mb = PS4_GNM_SUBWINDOW_DEFAULT_MB;
    if (preset && preset->on && preset->window_mb) mb = preset->window_mb;
    if (env && *env) {
        char *e = NULL;
        const unsigned long long v = strtoull(env, &e, 10);
        if (e && !*e && v >= 2 && v <= 64 && (v & (v - 1)) == 0) mb = v;
    }
    return mb << 20;
}

uint64_t ps4_gnm_subwindow_kb_bytes(const char *env, uint64_t mb_bytes) {
    if (env && *env) {
        char *e = NULL;
        const unsigned long long v = strtoull(env, &e, 10);
        if (e && !*e && v >= 64 && v <= 1024 && (v & (v - 1)) == 0) return (uint64_t)v << 10;
    }
    return mb_bytes;
}

uint64_t ps4_gnm_cross_align_bytes(uint64_t subwindow) {
    const uint64_t two = 2ull << 20;
    return subwindow && subwindow < two ? subwindow : two;
}

uint64_t ps4_gnm_acct_grain_bytes(uint64_t subwindow) {
    const uint64_t g = ps4_gnm_cross_align_bytes(subwindow);
    return g < (256ull << 10) ? (256ull << 10) : g;
}

const char *ps4_lowmem_pick(const char *env, int preset_on, uint64_t preset_value, char *buf, unsigned long size) {
    if (env) return env;
    if (!preset_on || !buf || size < 2) return NULL;
    snprintf(buf, size, "%llu", (unsigned long long)preset_value);
    return buf;
}

uint64_t ps4_gpumem_pressure_until(unsigned long level, uint64_t now_ns, uint64_t until_ns) {
    uint64_t hold = 0;
    if (level & 4ul) hold = 30000000000ull;      // DISPATCH_MEMORYPRESSURE_CRITICAL
    else if (level & 2ul) hold = 10000000000ull; // DISPATCH_MEMORYPRESSURE_WARN
    else if (level & 1ul) return 0;              // DISPATCH_MEMORYPRESSURE_NORMAL: pressure is over
    else return until_ns;
    const uint64_t end = now_ns + hold;
    return end > until_ns ? end : until_ns;
}

int ps4_gpumem_effective_over(int budget_over, uint64_t now_ns, uint64_t pressure_until_ns) {
    return budget_over || now_ns < pressure_until_ns;
}

void ps4_oomguard_init(ps4_oomguard *g, const char *word, const char *capture_mb, uint64_t mem_total) {
    memset(g, 0, sizeof(*g));
    if (!word || strcmp(word, "1") != 0) return;
    g->on = 1;
    uint64_t mb = parse_u64(capture_mb);
    const int zero = capture_mb && capture_mb[0] == '0' && capture_mb[1] == 0;
    if (!zero && (!mb || mb > (UINT64_MAX >> 20))) mb = 256;
    g->capture_frame_bytes = mb << 20;
    g->refuse_charged = mem_total / 2 * 3; // 0 when the size is unknown: never
}

int ps4_gpumem_is_oom(const char *domain, long code, const char *description, const char *user_info) {
    if (code == 8 && domain && strcmp(domain, "MTLCommandBufferErrorDomain") == 0) return 1;
    return (description && strstr(description, "OutOfMemory") != NULL) ||
           (user_info && strstr(user_info, "OutOfMemory") != NULL);
}

uint64_t ps4_gpumem_oom_hold(uint64_t now_ns, uint64_t until_ns) {
    const uint64_t end = now_ns + PS4_GNM_OOM_HOLD_NS;
    return end > until_ns ? end : until_ns;
}

int ps4_gpumem_oom_log_due(uint64_t n) { return n && (n <= 3 || (n & (n - 1)) == 0); }

int ps4_capture_admit(ps4_capture_window *w, const ps4_oomguard *g, uint64_t frame, uint64_t now_ns, uint64_t bytes) {
    if (!g->on || !g->capture_frame_bytes) return 1;
    if (frame != w->frame || now_ns - w->start_ns >= 1000000000ull) {
        w->frame = frame;
        w->start_ns = now_ns;
        w->used = 0;
    }
    if (bytes > g->capture_frame_bytes || w->used > g->capture_frame_bytes - bytes) return 0;
    w->used += bytes;
    return 1;
}

int ps4_oomguard_refuse(const ps4_oomguard *g, uint64_t charged, uint64_t bytes) {
    return g->on && g->refuse_charged && bytes > PS4_GNM_OOM_REFUSE_BYTES && charged > g->refuse_charged;
}

static uint64_t arena_mb(const char *v, uint64_t dflt) {
    if (v && v[0] == '0' && v[1] == 0) return 0;
    const uint64_t mb = parse_u64(v);
    return mb && mb <= (UINT64_MAX >> 20) ? mb << 20 : dflt << 20;
}

void ps4_arena_cap_init(ps4_arena_cap *c, const char *word, const char *frame_mb, const char *inflight_mb) {
    memset(c, 0, sizeof(*c));
    if (!word || strcmp(word, "1") != 0) return;
    c->on = 1;
    c->frame_bytes = arena_mb(frame_mb, 256);
    c->inflight_bytes = arena_mb(inflight_mb, 1024);
}

int ps4_arena_admit(const ps4_arena_cap *c, ps4_capture_window *w, uint64_t frame, uint64_t now_ns, uint64_t size,
                    int big, uint64_t inflight, uint64_t device_bytes, uint64_t workset_bytes) {
    if (!c->on) return 1;
    if (c->inflight_bytes && (size > c->inflight_bytes || inflight > c->inflight_bytes - size)) return 0;
    if (!big) return 1;
    if (frame != w->frame || now_ns - w->start_ns >= 1000000000ull) {
        w->frame = frame;
        w->start_ns = now_ns;
        w->used = 0;
    }
    if (c->frame_bytes && (size > c->frame_bytes || w->used > c->frame_bytes - size)) return 0;
    if (workset_bytes && (size > workset_bytes || device_bytes > workset_bytes - size)) return 0;
    w->used += size;
    return 1;
}

int ps4_gnm_exit_hold_due(int crashing, const char *word, int owned_depth) {
    if (!crashing || owned_depth > 0) return 0;
    return !(word && strcmp(word, "0") == 0);
}

void ps4_oomprobe_stats_init(ps4_oomprobe_stats *s) {
    memset(s, 0, sizeof(*s));
    s->min_failed_groups = UINT64_MAX;
}

void ps4_oomprobe_stats_add(ps4_oomprobe_stats *s, const ps4_oomprobe_cb *cb, int oom_failed) {
    if (!cb->mesh_draws) {
        if (oom_failed) s->plain_failed++;
        else s->plain_ok++;
        return;
    }
    if (oom_failed) {
        s->mesh_failed++;
        if (cb->mesh_groups < s->min_failed_groups) s->min_failed_groups = cb->mesh_groups;
    } else {
        s->mesh_ok++;
        if (cb->mesh_groups > s->max_passed_groups) s->max_passed_groups = cb->mesh_groups;
    }
}

int ps4_oomprobe_log_due(uint64_t n) { return n && (n <= 8 || (n & (n - 1)) == 0); }

void ps4_oomprobe_site_add(ps4_oomprobe_site t[PS4_OOMPROBE_SITES], int line, const char *fn, uint64_t bytes) {
    for (int i = 0; i < PS4_OOMPROBE_SITES; i++) {
        ps4_oomprobe_site *e = &t[((unsigned)line + (unsigned)i) % PS4_OOMPROBE_SITES];
        if (e->line && e->line != line) continue;
        e->line = line;
        e->fn = fn;
        e->count++;
        e->bytes += bytes;
        if (bytes > PS4_OOMPROBE_BIG) {
            e->big_count++;
            e->big_bytes += bytes;
            if (bytes > e->big_largest) e->big_largest = bytes;
        }
        return;
    }
}

int ps4_oomprobe_site_format(char *out, size_t cap, const ps4_oomprobe_site t[PS4_OOMPROBE_SITES], int top) {
    int used = 0;
    unsigned char done[PS4_OOMPROBE_SITES] = {0};
    size_t at = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < PS4_OOMPROBE_SITES; i++) used += t[i].line != 0;
    for (int k = 0; k < top && k < used; k++) {
        int best = -1;
        for (int i = 0; i < PS4_OOMPROBE_SITES; i++)
            if (t[i].line && !done[i] && (best < 0 || t[i].bytes > t[best].bytes)) best = i;
        done[best] = 1;
        const ps4_oomprobe_site *e = &t[best];
        const int n = snprintf(out + at, cap - at, "%s%s:%d n=%llu %.1f MiB (big %llu %.1f MiB, max %.1f)",
                               k ? "; " : "", e->fn ? e->fn : "?", e->line, (unsigned long long)e->count,
                               (double)e->bytes / 1048576.0, (unsigned long long)e->big_count,
                               (double)e->big_bytes / 1048576.0, (double)e->big_largest / 1048576.0);
        if (n < 0 || (size_t)n >= cap - at) break;
        at += (size_t)n;
    }
    return used;
}

void ps4_tess_auto_init(ps4_tess_auto *t, const char *word) {
    memset(t, 0, sizeof(*t));
    t->on = word && strcmp(word, "auto") == 0;
}

int ps4_tess_auto_note(ps4_tess_auto *t, int failed, int oom, uint32_t mesh_draws) {
    if (!t->on || !failed || !oom || !mesh_draws) return 0;
    t->oom_mesh_failures++;
    if (t->switched) return 0;
    t->switched = 1;
    return 1;
}

uint64_t ps4_gnm_exit_quiesce_ms(const char *word, const char *ms) {
    if (word && strcmp(word, "0") == 0) return 0;
    const uint64_t v = parse_u64(ms);
    return v >= 1 && v <= 30000 ? v : 3000;
}

uint64_t ps4_gpumem_hard_cap(const char *env_mb, int lowmem_on, uint64_t workset, uint64_t wired_limit_mb) {
    if (env_mb && strcmp(env_mb, "0") == 0) return 0;
    const uint64_t mb = parse_u64(env_mb);
    if (mb && mb <= (UINT64_MAX >> 20)) return mb << 20;
    if (!lowmem_on) return 0;
    uint64_t cap = workset;
    if (wired_limit_mb && wired_limit_mb <= (UINT64_MAX >> 20) && (!cap || (wired_limit_mb << 20) < cap))
        cap = wired_limit_mb << 20;
    return cap / 100 * 80;
}

void ps4_oomguard_init2(ps4_oomguard *g, const char *word, const char *capture_mb, uint64_t mem_total, int lowmem_on,
                        uint64_t hard_cap) {
    const int on = word && strcmp(word, "1") == 0 ? 1 : word && strcmp(word, "0") == 0 ? 0 : lowmem_on != 0;
    ps4_oomguard_init(g, on ? "1" : NULL, capture_mb, mem_total);
    if (g->on && hard_cap) g->refuse_charged = hard_cap;
}

uint64_t ps4_gnm_oom_backoff_ns(const char *env, int guard_on) {
    if (!guard_on || (env && strcmp(env, "0") == 0)) return 0;
    const uint64_t ms = parse_u64(env);
    return (ms >= 1 && ms <= 60000 ? ms : 10000) * 1000000ull;
}

int ps4_gnm_backoff_due(uint64_t now_ns, uint64_t until_ns, uint64_t inflight) {
    return now_ns < until_ns && inflight > 0;
}

uint64_t ps4_gnm_window_reuse_ns(const char *env, int lowmem_on) {
    if (env && strcmp(env, "0") == 0) return 0;
    const uint64_t s = parse_u64(env);
    if (s >= 1 && s <= 600) return s * 1000000000ull;
    return lowmem_on ? 10ull * 1000000000ull : 0;
}

int ps4_gnm_window_bounced(uint64_t released_at_ns, uint64_t now_ns, uint64_t reuse_ns) {
    return reuse_ns && released_at_ns && now_ns >= released_at_ns && now_ns - released_at_ns < reuse_ns;
}

int ps4_gpumem_should_release2(const ps4_gpumem_policy *p, uint64_t now_ns, uint64_t last_use_ns, int over_budget,
                               int sticky, int hard_over, uint64_t reuse_ns) {
    if (!sticky || !reuse_ns) return ps4_gpumem_should_release(p, now_ns, last_use_ns, over_budget);
    if (now_ns < last_use_ns) return 0;
    const uint64_t idle = now_ns - last_use_ns;
    if (hard_over) return idle >= p->press_ns;
    return idle >= reuse_ns;
}

uint64_t ps4_gpumem_hard_bytes(uint64_t charged, uint64_t device) { return charged > device ? charged : device; }

uint64_t ps4_gpumem_hard_purge_gap(uint64_t prev_gap_ns, uint64_t before, uint64_t after) {
    const uint64_t base = 2000000000ull, max = 32000000000ull;
    if (!prev_gap_ns || after + (64ull << 20) <= before) return base;
    const uint64_t g = prev_gap_ns * 2;
    return g > max ? max : g;
}
