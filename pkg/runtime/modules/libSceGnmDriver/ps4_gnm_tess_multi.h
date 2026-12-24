// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - PS4_GNM_TESS_MULTI=1: the compute tessellator's count / offsets / emit kernels of many draws in one
 * dispatch each (ps4_tess_*_multi, ps4_gnm_tessellator.mm).
 *
 * With PS4_GNM_TESS_BATCH=1 + PS4_GNM_TESS_BATCH_KERNELS=1 every tessellated draw instance still records its own
 * three tiny kernel dispatches (count, offsets, emit) into the deferred groups (ps4_gnm_dispatch_batch.h): ~220 draw
 * instances a frame in Spider-Man = ~660 dispatches, each with its own binds. Here a draw instance hands the backend
 * a Job instead (its Params and the addresses of its buffers). At the flush the jobs of the batch become one job
 * table (bytes) and three dispatches: count and emit over every job's patches (a thread finds its job by binary
 * search over the jobs' first patch), offsets one threadgroup per job. Each thread does what the per-draw kernel's
 * thread did for that draw, into that draw's buffers: the outputs are the same bytes (tests/gnm_metal_test/
 * tess_multi.mm, also on captured frames: PS4_GNM_TESS_DUMP).
 *
 * No Metal here: the job list, chunking and the CPU model of the kernels' job lookup (tests).
 */
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ps4gnm_tess {

// ps4gnm_tess::Params as the kernels read it (ps4_gnm_tessellator.h; 32 bytes)
struct MultiParams {
    uint32_t domain, partitioning, output, patch_count, point_capacity, index_capacity, base_instance, pad;
};
static_assert(sizeof(MultiParams) == 32, "MultiParams is the kernels' Params");

// One draw instance's tessellator work: the MSL struct TessJob (ps4_gnm_tessellator.mm), GPU addresses.
struct MultiJob {
    MultiParams p;
    uint64_t factors, counts, offsets, result, points, indices, feedback;
    uint32_t patch_first; // the job's first thread of the count / emit grid (set by MultiList)
    uint32_t pad;
};
static_assert(sizeof(MultiJob) == 96, "MultiJob is the kernels' TessJob");
static_assert(offsetof(MultiJob, factors) == 32 && offsetof(MultiJob, patch_first) == 88, "TessJob layout");

// The table's header (buffer(1) of the multi kernels): jobs, threads of the count / emit grid.
struct MultiHeader {
    uint32_t n, total, pad[2];
};
static_assert(sizeof(MultiHeader) == 16, "MultiHeader is the kernels' TessHeader");

// The jobs a batch collected, cut into tables of at most `cap` jobs (one BindBytes chunk each).
class MultiList {
public:
    // offsets_tg: the ps4_tess_offsets threadgroup width the job would have had alone (OffsetsThreads)
    void Add(const MultiJob& j, uint32_t offsets_tg) {
        jobs_.push_back(j);
        tgs_.push_back(offsets_tg);
    }
    bool Empty() const { return jobs_.empty(); }
    size_t Size() const { return jobs_.size(); }
    void Clear() {
        jobs_.clear();
        tgs_.clear();
    }

    struct Table {
        std::vector<uint8_t> bytes; // MultiHeader, then the jobs (patch_first counted from the table's first job)
        uint32_t jobs = 0, threads = 0, offsets_tg = 0;
    };
    // The tables, in job order. A threadgroup of ps4_tess_offsets_multi is as wide as the widest job's own
    // (the scan's result does not depend on the width).
    std::vector<Table> Tables(size_t cap) const {
        std::vector<Table> out;
        if (cap == 0) cap = 1;
        for (size_t first = 0; first < jobs_.size(); first += cap) {
            const size_t n = std::min(cap, jobs_.size() - first);
            Table t;
            t.jobs = (uint32_t)n;
            t.bytes.resize(sizeof(MultiHeader) + n * sizeof(MultiJob));
            uint32_t total = 0, tg = 1;
            for (size_t i = 0; i < n; ++i) {
                MultiJob j = jobs_[first + i];
                j.patch_first = total;
                total += j.p.patch_count;
                tg = std::max(tg, tgs_[first + i]);
                memcpy(t.bytes.data() + sizeof(MultiHeader) + i * sizeof(MultiJob), &j, sizeof(j));
            }
            const MultiHeader h{(uint32_t)n, total, {0, 0}};
            memcpy(t.bytes.data(), &h, sizeof(h));
            t.threads = total;
            t.offsets_tg = tg;
            out.push_back(std::move(t));
        }
        return out;
    }

private:
    std::vector<MultiJob> jobs_;
    std::vector<uint32_t> tgs_;
};

// The kernels' job lookup (MSL JobOf): the last job whose first thread is at or before `id` (jobs without
// patches share their successor's patch_first and are passed over). n > 0.
inline uint32_t MultiJobOf(const MultiJob* jobs, uint32_t n, uint32_t id) {
    uint32_t lo = 0, hi = n;
    while (hi - lo > 1) {
        const uint32_t mid = (lo + hi) / 2;
        if (jobs[mid].patch_first <= id) lo = mid;
        else hi = mid;
    }
    return lo;
}

// Jobs per table: the table goes into one BindBytes chunk of the Metal 4 backend (256 KiB).
constexpr size_t kMultiTableJobs = 2048;

} // namespace ps4gnm_tess
