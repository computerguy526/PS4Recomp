// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

namespace ps4gnm {

// Guest writes to the depth and stencil planes of depth targets (PS4_GNM_DEPTH_GUEST_WRITES).
//
// On the PS4 a depth target's depth plane and stencil plane are guest memory: a compute fill, a CP
// DMA or a CPU write of those bytes changes what the next draw tests against. Here both planes live
// only in a Private Metal depth texture that is never loaded from guest memory, and the texture
// cache's guest-newer marks (TextureCache::NoteBufferWrite) cover color surfaces only. So such a
// write never reached the host: a title that clears its stencil with a compute fill kept every
// earlier frame's stencil bits (CUSA02299).
//
// This tracker knows the planes of the depth targets bound so far (Register, keyed by the host
// texture) and what guest writes did to them since (NoteWrite), and hands the result to the next
// GPU use of the plane (TakePending):
//   - a write of a known constant over the whole plane: a clear of the plane with that value
//     (Clear; per slice, so each slice is cleared by the first draw into it);
//   - any other write: the plane is refreshed from guest memory (Upload): the whole plane, or only
//     the written byte ranges, the rest keeps the host's contents.
// A GPU clear of the plane by the draw itself supersedes what is pending (Drop). Pure bookkeeping,
// no Metal: the renderer encodes the clears and uploads.
class DepthGuestWrites {
public:
    enum Plane : uint8_t { kDepth = 0, kStencil = 1 };
    enum class Action : uint8_t { None, Clear, Upload };
    using Range = std::pair<uint64_t, uint64_t>; // [first, second) bytes from the plane's base

    // One plane of a target as bound: guest base and bytes over all its slices, slices, and the bits
    // of one guest element (depth 16/32, stencil 8). addr 0 or bytes 0: the target has no such plane.
    struct PlaneInfo {
        uint64_t addr = 0, bytes = 0;
        uint32_t slices = 1, elem_bits = 0;
        bool Valid() const { return addr && bytes && elem_bits; }
        bool operator==(const PlaneInfo& o) const {
            return addr == o.addr && bytes == o.bytes && slices == o.slices && elem_bits == o.elem_bits;
        }
    };

    struct Pending {
        Action action = Action::None;
        uint32_t value = 0;        // Clear: the element value (depth: float bits / unorm16; stencil: the byte)
        bool full = false;         // Upload: the whole plane
        std::vector<Range> ranges; // Upload, !full: the written ranges (sorted, merged, within the plane)
    };

    struct Stats {
        uint64_t evicted = 0;  // targets dropped for kMaxTargets (their pending writes are lost)
        uint64_t writes = 0;   // NoteWrite calls that hit a plane
        uint64_t clears = 0;   // planes marked Clear
        uint64_t uploads = 0;  // planes marked Upload (whole plane)
        uint64_t partial = 0;  // partial writes recorded as ranges
        uint64_t stale = 0;    // writes encoded before the plane's last GPU use (ignored)
    };

    static constexpr size_t kMaxTargets = 256;

    // The word PS4_GNM_DEPTH_GUEST_WRITES: on unless set to 0 (a title profile's opt-out).
    static bool WordOn(const char* value) { return !value || !*value || value[0] != '0' || value[1] != 0; }

    // The planes of a DepthTarget (ps4_gnm_resources.h) as bound: the depth plane at DB_Z_READ_BASE
    // (DB_DEPTH_SLICE bytes per slice), the stencil plane at DB_STENCIL_READ_BASE (one byte per
    // sample, DepthTarget::StencilBytes), over the view's slices. host_stencil: the host texture has a
    // stencil (a stencil plane the texture does not hold is not tracked).
    template <class DB>
    static void PlanesOf(const DB& db, bool host_stencil, PlaneInfo* depth, PlaneInfo* stencil) {
        *depth = PlaneInfo{};
        *stencil = PlaneInfo{};
        const uint32_t slices = db.num_slices ? db.num_slices : 1;
        if (db.DepthValid() && db.slice_bytes) {
            depth->addr = db.z_read_address;
            depth->bytes = (uint64_t)db.slice_bytes * slices;
            depth->slices = slices;
            depth->elem_bits = db.bpp;
        }
        if (host_stencil && db.StencilValid() && db.StencilBytes()) {
            stencil->addr = db.stencil_read_address;
            stencil->bytes = db.StencilBytes();
            stencil->slices = slices;
            stencil->elem_bits = 8;
        }
    }

    // Whether a fill of the 32-bit pattern `fill` writes the same element everywhere in a plane of
    // elem_bits elements; *out: that element.
    static bool ConstantElement(uint32_t elem_bits, uint32_t fill, uint32_t* out) {
        switch (elem_bits) {
        case 8:
            if (fill != (fill & 0xFFu) * 0x01010101u) return false;
            *out = fill & 0xFFu;
            return true;
        case 16:
            if ((fill & 0xFFFFu) != (fill >> 16)) return false;
            *out = fill & 0xFFFFu;
            return true;
        case 32: *out = fill; return true;
        default: return false;
        }
    }

    // The planes of a target bound with host texture `tex`. site: the renderer's write-site sequence
    // of this use (writes encoded before it and only known later are stale, NoteWrite's encoded_at).
    // A plane whose layout changed loses what was pending for it (the old bytes belong to another
    // surface).
    void Register(const void* tex, const PlaneInfo& depth, const PlaneInfo& stencil, uint64_t site = 0) {
        Target* t = Find(tex);
        if (!t) {
            if (targets_.size() >= kMaxTargets) {
                auto lru = std::min_element(targets_.begin(), targets_.end(),
                                            [](const Target& a, const Target& b) { return a.used < b.used; });
                targets_.erase(lru);
                ++stats_.evicted;
            }
            targets_.push_back(Target{});
            t = &targets_.back();
            t->tex = tex;
            dirty_ = true;
        }
        const PlaneInfo in[2] = {depth, stencil};
        for (int p = 0; p < 2; ++p) {
            if (!(t->plane[p].info == in[p])) {
                t->plane[p] = State{};
                t->plane[p].info = in[p];
                dirty_ = true;
            }
        }
        t->site = std::max(t->site, site);
        t->used = ++clock_;
    }

    // Forgets a texture (released by the cache).
    void Forget(const void* tex) {
        targets_.erase(std::remove_if(targets_.begin(), targets_.end(), [&](const Target& t) { return t.tex == tex; }),
                       targets_.end());
        dirty_ = true;
    }

    // Guest bytes [addr, addr + size) written; known: with the 32-bit pattern `value` (a fill).
    // encoded_at: the write-site sequence the writing work was encoded at (~0: in order now).
    // Returns how many planes it marked.
    int NoteWrite(uint64_t addr, uint64_t size, bool known, uint32_t value, uint64_t encoded_at = ~0ull) {
        if (!size || addr + size < addr) return 0;
        if (dirty_) Rebuild();
        if (index_.empty()) return 0;
        const uint64_t end = addr + size;
        int marked = 0;
        // the planes starting below `end`, walked back while some of them still reach past addr
        size_t j = (size_t)(std::lower_bound(index_.begin(), index_.end(), end,
                                             [](const Entry& e, uint64_t v) { return e.addr < v; }) -
                            index_.begin());
        while (j-- > 0 && max_end_[j] > addr) {
            const Entry& ix = index_[j];
            if (ix.end <= addr) continue;
            {
                Target& t = targets_[ix.target];
                const int p = ix.plane;
                State& s = t.plane[p];
                const PlaneInfo& pi = s.info;
                if (!pi.Valid() || end <= pi.addr || addr >= pi.addr + pi.bytes) continue;
                if (encoded_at != ~0ull && encoded_at < t.site) {
                    ++stats_.stale;
                    continue;
                }
                ++stats_.writes;
                ++marked;
                uint32_t elem = 0;
                if (addr <= pi.addr && end >= pi.addr + pi.bytes) { // the whole plane
                    s.cover.clear();
                    if (known && ConstantElement(pi.elem_bits, value, &elem)) {
                        s.action = Action::Clear;
                        s.value = elem;
                        s.clear_slices = pi.slices >= 64 ? ~0ull : (1ull << pi.slices) - 1;
                        ++stats_.clears;
                    } else {
                        s.action = Action::Upload;
                        s.full = true;
                        ++stats_.uploads;
                    }
                    continue;
                }
                // part of it: the guest bytes are current where written, the rest is as before. A clear
                // still pending was a whole-plane write that guest memory holds as well: all of it is
                // current there now.
                if (s.action == Action::Clear) {
                    s.action = Action::Upload;
                    s.full = true;
                    s.cover.clear();
                    ++stats_.uploads;
                    continue;
                }
                if (s.action == Action::Upload && s.full) continue;
                s.action = Action::Upload;
                s.full = false;
                AddRange(s.cover, std::max(addr, pi.addr) - pi.addr, std::min(end, pi.addr + pi.bytes) - pi.addr);
                if (s.cover.size() == 1 && s.cover[0].first == 0 && s.cover[0].second >= pi.bytes) {
                    s.full = true;
                    s.cover.clear();
                    ++stats_.uploads;
                } else {
                    ++stats_.partial;
                }
            }
        }
        return marked;
    }

    // What the next GPU use of slice `slice` of the plane must do first; consumes it (a Clear only for
    // that slice: the others stay pending for their first use).
    Pending TakePending(const void* tex, Plane p, uint32_t slice) {
        Pending out;
        Target* t = Find(tex);
        if (!t) return out;
        State& s = t->plane[p];
        if (s.action == Action::Clear) {
            const uint64_t bit = slice < 64 ? 1ull << slice : 0;
            if (!(s.clear_slices & bit)) return out;
            out.action = Action::Clear;
            out.value = s.value;
            s.clear_slices &= ~bit;
            if (!s.clear_slices) s = Reset(s);
        } else if (s.action == Action::Upload) {
            out.action = Action::Upload;
            out.full = s.full;
            out.ranges = std::move(s.cover);
            s = Reset(s);
        }
        return out;
    }

    // Everything pending for the plane, for a use that is not a draw into one slice (a sampled read):
    // a pending clear becomes an upload of the whole plane (guest memory holds the fill).
    Pending TakeAll(const void* tex, Plane p) {
        Pending out;
        Target* t = Find(tex);
        if (!t) return out;
        State& s = t->plane[p];
        if (s.action == Action::None) return out;
        out.action = Action::Upload;
        out.full = s.action == Action::Clear || s.full;
        if (!out.full) out.ranges = std::move(s.cover);
        s = Reset(s);
        return out;
    }

    // The use clears slice `slice` of the plane itself: what guest writes left pending for that slice
    // is superseded. An upload pending for an array of several slices stays (the other slices).
    // Returns whether something pending was dropped.
    bool Drop(const void* tex, Plane p, uint32_t slice) {
        Target* t = Find(tex);
        if (!t) return false;
        State& s = t->plane[p];
        if (s.action == Action::Clear) {
            const uint64_t bit = slice < 64 ? 1ull << slice : 0;
            if (!(s.clear_slices & bit)) return false;
            s.clear_slices &= ~bit;
            if (!s.clear_slices) s = Reset(s);
            return true;
        }
        if (s.action == Action::Upload && s.info.slices <= 1) {
            s = Reset(s);
            return true;
        }
        return false;
    }

    // A detile map (BuildDetileMap: map[i] = guest byte offset of linear element i, ~0u none) restricted
    // to the elements of elem_bytes that lie wholly inside `ranges` (sorted, merged); the others become
    // ~0u, so the gather leaves the host's contents there.
    static void RestrictMap(std::vector<uint32_t>* map, const std::vector<Range>& ranges, uint32_t elem_bytes) {
        for (uint32_t& o : *map) {
            if (o == ~0u) continue;
            auto it = std::upper_bound(ranges.begin(), ranges.end(), Range{(uint64_t)o, ~0ull});
            const bool in = it != ranges.begin() && (uint64_t)o >= std::prev(it)->first &&
                            (uint64_t)o + elem_bytes <= std::prev(it)->second;
            if (!in) o = ~0u;
        }
    }

    bool AnyPending() const {
        for (const Target& t : targets_)
            for (const State& s : t.plane)
                if (s.action != Action::None) return true;
        return false;
    }

    // The registered target and plane whose guest base is `addr` with something pending; false if none.
    bool FindPending(uint64_t addr, const void** tex, Plane* p) const {
        for (const Target& t : targets_)
            for (int k = 0; k < 2; ++k)
                if (t.plane[k].action != Action::None && t.plane[k].info.addr == addr) {
                    *tex = t.tex;
                    *p = (Plane)k;
                    return true;
                }
        return false;
    }

    const PlaneInfo* Info(const void* tex, Plane p) const {
        for (const Target& t : targets_)
            if (t.tex == tex) return &t.plane[p].info;
        return nullptr;
    }

    size_t Targets() const { return targets_.size(); }
    const Stats& GetStats() const { return stats_; }

private:
    struct State {
        PlaneInfo info;
        Action action = Action::None;
        uint32_t value = 0;
        uint64_t clear_slices = 0;
        bool full = false;
        std::vector<Range> cover;
    };
    struct Target {
        const void* tex = nullptr;
        State plane[2];
        uint64_t site = 0, used = 0;
    };

    static State Reset(const State& s) {
        State r;
        r.info = s.info;
        return r;
    }

    static void AddRange(std::vector<Range>& cover, uint64_t a, uint64_t b) {
        if (a >= b) return;
        cover.push_back({a, b});
        std::sort(cover.begin(), cover.end());
        size_t k = 0;
        for (size_t i = 1; i < cover.size(); ++i) {
            if (cover[i].first <= cover[k].second) cover[k].second = std::max(cover[k].second, cover[i].second);
            else cover[++k] = cover[i];
        }
        cover.resize(k + 1);
    }

    Target* Find(const void* tex) {
        for (Target& t : targets_)
            if (t.tex == tex) return &t;
        return nullptr;
    }

    // The planes sorted by base, with the running maximum of their ends (NoteWrite's lookup).
    struct Entry {
        uint64_t addr, end;
        uint32_t target;
        uint8_t plane;
    };
    void Rebuild() {
        dirty_ = false;
        index_.clear();
        for (uint32_t i = 0; i < targets_.size(); ++i)
            for (uint8_t p = 0; p < 2; ++p) {
                const PlaneInfo& pi = targets_[i].plane[p].info;
                if (pi.Valid()) index_.push_back({pi.addr, pi.addr + pi.bytes, i, p});
            }
        std::sort(index_.begin(), index_.end(), [](const Entry& a, const Entry& b) { return a.addr < b.addr; });
        max_end_.resize(index_.size());
        uint64_t m = 0;
        for (size_t k = 0; k < index_.size(); ++k) max_end_[k] = m = std::max(m, index_[k].end);
    }

    std::vector<Target> targets_;
    std::vector<Entry> index_;
    std::vector<uint64_t> max_end_;
    bool dirty_ = true;
    uint64_t clock_ = 0;
    Stats stats_;
};

} // namespace ps4gnm
