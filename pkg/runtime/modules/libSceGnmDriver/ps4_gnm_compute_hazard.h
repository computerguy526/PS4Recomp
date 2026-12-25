// SPDX-License-Identifier: GPL-2.0-or-later
// Dispatches of one concurrent compute encoder that touch the same guest memory (SettleComputeHazards in
// ps4_gnm_draw.mm), the pure part; host test tests/gnmdriver/compute_hazard_unit.cpp.
//
// Metal runs the dispatches of such an encoder at once unless a barrier is between them. A dispatch needs one before it
// when it uses memory that an earlier dispatch since the last barrier used too, and either of them writes it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ps4gnm {

struct ComputeAccess {
    uint64_t lo, hi; // guest addresses [lo, hi)
    uint64_t shader; // of the dispatch (for the log)
    bool read, written, image;
    // A write-only buffer access named by a PS4_GNM_HAZARD_POOL row (ps4_gnm_hazard_pool.h): the row's id, 0: none.
    // Two pool accesses that only write are no hazard for each other: the title writes disjoint parts of one pool.
    uint32_t pool = 0;
    // for the log (count mode): the kernel's MSL hash, the buffer index (-1: image, GDS, indirect arguments), stride
    uint64_t msl = 0;
    int32_t slot = -1;
    uint32_t stride = 0;
};

enum class ComputeHazard { None, WriteAfterWrite, WriteAfterRead, ReadAfterWrite };

class ComputeHazards {
public:
    static constexpr size_t kMax = 512; // accesses kept: a longer list costs more than the barrier

    // What counts as a dependency.
    enum class Rule {
        Data, // what one dispatch writes and another reads (either way round), and images both write
        All,  // also buffers both only write: usually parts of one pool that each writes elsewhere
    };
    struct Verdict {
        ComputeHazard hazard = ComputeHazard::None; // the strongest found: read after write first
        bool full = false;                          // none, but the list is too long to go on
        uint32_t pooled = 0;                        // overlaps let through because both are pool writes
        ComputeAccess was{}, is{};
        bool NeedsBarrier() const { return hazard != ComputeHazard::None || full; }
        const char* Kind() const {
            return hazard == ComputeHazard::ReadAfterWrite   ? "read after write"
                   : hazard == ComputeHazard::WriteAfterRead ? "write after read"
                                                             : "write after write";
        }
    };

    // The dispatch about to be encoded uses `now`. Does not change the list: the caller puts the barrier in (or not),
    // calls Barrier() if it did, then Add(now).
    Verdict Judge(const std::vector<ComputeAccess>& now, Rule rule = Rule::Data) const {
        Verdict v;
        for (const ComputeAccess& b : now)
            for (const ComputeAccess& a : since_) {
                if (a.lo >= b.hi || b.lo >= a.hi) continue;
                if (PoolPair(a, b)) {
                    v.pooled++;
                    continue;
                }
                const ComputeHazard h = a.written && b.read   ? ComputeHazard::ReadAfterWrite
                                        : a.read && b.written ? ComputeHazard::WriteAfterRead
                                        : a.written && b.written && (rule == Rule::All || a.image || b.image)
                                            ? ComputeHazard::WriteAfterWrite
                                            : ComputeHazard::None;
                if (h <= v.hazard) continue;
                v.hazard = h;
                v.was = a;
                v.is = b;
                if (h == ComputeHazard::ReadAfterWrite) return v;
            }
        v.full = v.hazard == ComputeHazard::None && since_.size() > kMax;
        return v;
    }
    // Merge on: an access equal to one already kept (range, read, written, image, pool) is not kept again. Judge's
    // verdicts stay the same (only the log's names of the earlier access may differ); with pool rows no barrier
    // shortens the list, and the dispatches of a pool bind the same ranges again and again.
    void Add(const std::vector<ComputeAccess>& now) {
        if (!merge_) {
            since_.insert(since_.end(), now.begin(), now.end());
            return;
        }
        for (const ComputeAccess& b : now) {
            bool seen = false;
            for (const ComputeAccess& a : since_)
                if (Same(a, b)) {
                    seen = true;
                    break;
                }
            if (!seen) since_.push_back(b);
        }
    }
    // A barrier was encoded, or another encoder is open: nothing before this counts.
    void Barrier() { since_.clear(); }
    size_t Size() const { return since_.size(); }
    void SetMerge(bool on) { merge_ = on; }

    // Two accesses of pool rows that both only write (images never).
    static bool PoolPair(const ComputeAccess& a, const ComputeAccess& b) {
        return a.pool && b.pool && !a.image && !b.image && !a.read && !b.read && a.written && b.written;
    }
    static bool Same(const ComputeAccess& a, const ComputeAccess& b) {
        return a.lo == b.lo && a.hi == b.hi && a.read == b.read && a.written == b.written && a.image == b.image &&
               a.pool == b.pool;
    }

private:
    std::vector<ComputeAccess> since_; // of the dispatches since the last barrier
    bool merge_ = false;
};

} // namespace ps4gnm
