// PS4_GNM_NOCOPY_DEDUP=1 (default off): no overlapping no-copy guest buffers (see GuestBuffer in
// ps4_gnm_draw.mm). Metal counts every no-copy MTLBuffer by its full length in currentAllocatedSize, so
// windows that overlap (a 16 MiB sub-window inside a 64 MiB page window, 2 MiB aligned spans across a
// window boundary next to both windows, tight ranges) count the same guest bytes two or three times
// (SotC 8 GB: 4,038 MiB counted over 2,462 MiB real) and push the device past
// recommendedMaxWorkingSetSize, where command buffers fail out of memory.
// With the word a bind is served, in this order, by: a live window that covers its range (the range is
// an offset into it); else a new window over the union of the wanted span and every live window that
// overlaps it (those are released: they stay alive until the command buffers using them complete); else,
// when the union is too long or has holes, the wanted span as before (an overlap, counted).
// The live windows then stay pairwise disjoint, so the counted size is the real size.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <utility>
#include <vector>

namespace ps4gnm {

// PS4_GNM_NOCOPY_DEDUP=1: on. PS4_GNM_NOCOPY_DEDUP_MAX_MB: longest merged window (default 1024 = the
// no-copy warning size; clamped to [64, 2048]).
inline bool NocopyDedupWord(const char* v) { return v && strcmp(v, "1") == 0; }
inline uint64_t NocopyDedupMaxBytes(const char* v) {
    long mb = v ? strtol(v, nullptr, 10) : 0;
    if (mb <= 0) mb = 1024;
    if (mb < 64) mb = 64;
    if (mb > 2048) mb = 2048;
    return (uint64_t)mb << 20;
}

// The live no-copy windows by base: [base, end), 16 KiB aligned. Overlaps may exist (fallbacks), so a
// base may hold several.
struct NocopyIndex {
    std::multimap<uint64_t, uint64_t> spans; // base -> end
    uint64_t max_len = 0;                    // longest span ever added (bounds the backward scan)

    void Add(uint64_t base, uint64_t end) {
        spans.emplace(base, end);
        if (end - base > max_len) max_len = end - base;
    }
    void Remove(uint64_t base, uint64_t end) {
        auto r = spans.equal_range(base);
        for (auto it = r.first; it != r.second; ++it)
            if (it->second == end) {
                spans.erase(it);
                return;
            }
    }
    void Clear() {
        spans.clear();
        max_len = 0;
    }
    // first span that may reach `lo` (its base >= lo - max_len)
    std::multimap<uint64_t, uint64_t>::const_iterator From(uint64_t lo) const {
        return spans.lower_bound(lo > max_len ? lo - max_len : 0);
    }
    // A live span covering [lo, hi): the shortest one. Returns false if none.
    bool Cover(uint64_t lo, uint64_t hi, uint64_t* base, uint64_t* end) const {
        bool found = false;
        for (auto it = From(lo); it != spans.end() && it->first <= lo; ++it) {
            if (it->second >= hi && (!found || it->second - it->first < *end - *base)) {
                *base = it->first;
                *end = it->second;
                found = true;
            }
        }
        return found;
    }
    // The union [*ulo, *uhi) of [lo, hi) and every live span overlapping it (transitively); the spans
    // merged go to `over` (if not null). Returns their number. Touching spans are not merged.
    size_t Union(uint64_t lo, uint64_t hi, uint64_t* ulo, uint64_t* uhi,
                 std::vector<std::pair<uint64_t, uint64_t>>* over) const {
        uint64_t a = lo, b = hi;
        std::vector<std::pair<uint64_t, uint64_t>> got;
        for (bool grew = true; grew;) {
            grew = false;
            for (auto it = From(a); it != spans.end() && it->first < b; ++it) {
                if (it->second <= a) continue;
                bool seen = false;
                for (const auto& g : got)
                    if (g.first == it->first && g.second == it->second) {
                        seen = true;
                        break;
                    }
                if (seen) continue;
                got.emplace_back(it->first, it->second);
                if (it->first < a) a = it->first, grew = true;
                if (it->second > b) b = it->second, grew = true;
            }
        }
        *ulo = a;
        *uhi = b;
        const size_t n = got.size();
        if (over) *over = std::move(got);
        return n;
    }
    // Sum of the span lengths (what Metal counts) and the bytes they cover (the real size).
    void Measure(uint64_t* sum, uint64_t* distinct) const {
        uint64_t s = 0, d = 0, cur_lo = 0, cur_hi = 0;
        bool open = false;
        for (const auto& [b, e] : spans) { // by base
            s += e - b;
            if (open && b <= cur_hi) {
                if (e > cur_hi) cur_hi = e;
            } else {
                if (open) d += cur_hi - cur_lo;
                cur_lo = b;
                cur_hi = e;
                open = true;
            }
        }
        if (open) d += cur_hi - cur_lo;
        *sum = s;
        *distinct = d;
    }
};

// The decision for a bind of [addr, addr + size) whose wanted window is [base, end) (none live with
// that exact span), all 16 KiB aligned:
// - kCover: the live window [*nb, *ne) covers the range: use it;
// - the wanted span is first cut back off the live windows that lie wholly beside the range (it only
//   shrinks and still covers the range); then
// - kPlain: nothing live overlaps the cut span [*nb, *ne): create it;
// - kMerge: create [*nb, *ne) = the cut span with the live windows overlapping the range, and release
//   those (`over`);
// - kSteal: that union is longer than max_len: create the cut span [*nb, *ne) and release the windows it
//   crosses (`over`; their next use makes them again, cut back off this one);
// - kOverlap: `fits`(lo, hi) refuses the union (holes; the spans overlapping each other have none, so only
//   after a remap): create the cut span anyway (it overlaps only windows the range itself crosses; counted).
enum class NocopyPlan { kCover, kPlain, kMerge, kSteal, kOverlap };
template <class Fits>
NocopyPlan PlanNocopy(const NocopyIndex& ix, uint64_t addr, uint64_t size, uint64_t base, uint64_t end,
                      uint64_t max_len, Fits&& fits, uint64_t* nb, uint64_t* ne,
                      std::vector<std::pair<uint64_t, uint64_t>>* over) {
    over->clear();
    const uint64_t last = addr + size;
    if (ix.Cover(addr, last, nb, ne)) return NocopyPlan::kCover;
    uint64_t b = base, e = end;
    for (auto it = ix.From(base); it != ix.spans.end() && it->first < end; ++it) {
        if (it->second <= b || it->first >= e) continue;
        if (it->second <= addr) b = it->second;           // wholly left of the range
        else if (it->first >= last && it->first < e) e = it->first; // wholly right of it
    }
    *nb = b;
    *ne = e;
    uint64_t ulo, uhi;
    if (!ix.Union(b, e, &ulo, &uhi, over)) return NocopyPlan::kPlain;
    if (uhi - ulo > max_len) return NocopyPlan::kSteal;
    if (!fits(ulo, uhi)) {
        over->clear();
        return NocopyPlan::kOverlap;
    }
    *nb = ulo;
    *ne = uhi;
    return NocopyPlan::kMerge;
}

} // namespace ps4gnm
