// SPDX-License-Identifier: GPL-2.0-or-later
//
// PS4Recomp - pool rows for the compute hazard rule (PS4_GNM_HAZARD_POOL, ps4_gnm_compute_hazard.h).
//
// PS4_GNM_COMPUTE_HAZARDS=all puts a barrier between two dispatches of a concurrent compute encoder that both only
// write the same buffer. A title's culling kernels write disjoint parts of one output pool, one-group dispatch after
// one-group dispatch: under `all` every one of them waits for the one before (SotC: 86 % of its ~1,800 compute
// barriers a frame). A row names such a pool: the kernel by the MSL hash its pipeline key names (stable with
// PS4_GNM_DYNAMIC_STRIDES, unlike the code address) and the buffer by its index in the kernel's buffer list. Two
// accesses of rows that are both write-only are no hazard for each other; everything else (a reader of the pool, an
// unlisted writer, images, read-and-write buffers) stays under the rule.
//
// PS4_GNM_HAZARD_POOL: "<msl hash>:<buffer index>[,...]" (hash: 1..16 hex digits, index: 0..63). A bad form is
// fatal at the first dispatch (like the other words). Empty or unset: no rows.
//
// PS4_GNM_HAZARD_POOL_CHECK=1 (diagnostics, never in a profile): the proof a row is right. For sampled windows of
// pooled dispatches (dispatches let through by a row without a barrier between them), each dispatch of the window
// runs twice from the same start, the pool range filled with sentinel 1 for the first run and sentinel 2 for the
// second: a byte is written by it where the two results are not (sentinel 1, sentinel 2). Over the window the bytes
// written are gathered; a byte two dispatches write with different values is one whose final value depends on the
// order (forward and reversed would differ): "different" refuses the row for the rest of the run. Bytes written with
// equal values by two dispatches are counted ("overlapping, equal"): no order dependence. The game keeps its own
// result (bytes no dispatch writes get their earlier value back). The kernels: kCheckSource below.
#pragma once

#include <stdint.h>
#include <stdlib.h>

#include <string>
#include <vector>

namespace ps4gnm_hazard_pool {

struct Row {
    uint64_t msl = 0;
    uint32_t slot = 0;
};

// False (and *out empty) if the text is not a list of rows as above. Repeated rows are kept once.
inline bool ParseRows(const char* text, std::vector<Row>* out) {
    out->clear();
    if (!text || !*text) return true;
    std::vector<Row> rows;
    const char* p = text;
    while (true) {
        const char* start = p;
        while (*p && *p != ',' && *p != ':') ++p;
        const std::string hash(start, p);
        if (hash.empty() || hash.size() > 16 || *p != ':') return false;
        char* end = nullptr;
        const uint64_t h = strtoull(hash.c_str(), &end, 16);
        if (*end || hash.find_first_of("+- xX") != std::string::npos) return false;
        const char* ns = ++p;
        while (*p && *p != ',') ++p;
        const std::string num(ns, p);
        if (num.empty() || num.size() > 2 || num.find_first_not_of("0123456789") != std::string::npos) return false;
        const unsigned long n = strtoul(num.c_str(), &end, 10);
        if (n > 63) return false;
        bool seen = false;
        for (const Row& r : rows) seen |= r.msl == h && r.slot == n;
        if (!seen) rows.push_back({h, (uint32_t)n});
        if (!*p) break;
        ++p; // ','
        if (!*p) return false;
    }
    *out = std::move(rows);
    return true;
}

// The row id (1-based) of kernel msl's buffer slot, 0: none.
inline uint32_t Find(const std::vector<Row>& rows, uint64_t msl, uint32_t slot) {
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].msl == msl && rows[i].slot == slot) return (uint32_t)(i + 1);
    return 0;
}

// Sentinel bytes of the two runs of the check.
constexpr uint8_t kSent1 = 0x5a, kSent2 = 0xa5;

// Result block of one checked window (uints): written bytes, overlapping bytes with equal values, overlapping bytes
// with different values, written bytes whose two runs differ (a kernel whose output is not the same each run),
// first different byte (offset into the window), set when that was seen.
enum : uint32_t { kResWritten, kResEqual, kResDifferent, kResUnstable, kResFirst, kResFirstSet, kResUints = 8 };

// Kernels of the check, one thread per byte.
// hp_copy:  dst[i] = src[i]                                  buffers 0 src, 1 dst, 2 {n}
// hp_fill:  dst[i] = value                                   buffers 0 dst, 1 {n, value}
// hp_merge: run 2's pool against run 1's copy and the start:  buffers 0 pool (run 2), 1 run 1, 2 start,
//           3 window values, 4 window marks, 5 result, 6 {n, window offset, gather into the window, run 1 alone}
//           Bytes neither run wrote get the start back; written bytes keep run 2's value (run 1's when alone).
static const char* kCheckSource = R"(#include <metal_stdlib>
using namespace metal;
constant uchar kS1 = 0x5a, kS2 = 0xa5;
kernel void hp_copy(device const uchar* src [[buffer(0)]], device uchar* dst [[buffer(1)]], constant uint& n [[buffer(2)]],
                    uint i [[thread_position_in_grid]]) {
    if (i < n) dst[i] = src[i];
}
kernel void hp_fill(device uchar* dst [[buffer(0)]], constant uint2& p [[buffer(1)]], uint i [[thread_position_in_grid]]) {
    if (i < p.x) dst[i] = (uchar)p.y;
}
kernel void hp_merge(device uchar* pool [[buffer(0)]], device const uchar* run1 [[buffer(1)]], device const uchar* start [[buffer(2)]],
                     device uchar* wval [[buffer(3)]], device uchar* wmark [[buffer(4)]], device atomic_uint* res [[buffer(5)]],
                     constant uint4& p [[buffer(6)]], uint i [[thread_position_in_grid]]) {
    if (i >= p.x) return;
    const bool single = p.w != 0u;
    const uchar a = run1[i], b = single ? a : pool[i];
    if (single ? a == kS1 : (a == kS1 && b == kS2)) { // not written
        pool[i] = start[i];
        return;
    }
    pool[i] = b;
    if (p.z == 0u) return;
    atomic_fetch_add_explicit(&res[0], 1u, memory_order_relaxed);
    if (a != b) atomic_fetch_add_explicit(&res[3], 1u, memory_order_relaxed);
    const uint j = p.y + i;
    if (wmark[j] != 0) {
        if (wval[j] == b) atomic_fetch_add_explicit(&res[1], 1u, memory_order_relaxed);
        else {
            atomic_fetch_add_explicit(&res[2], 1u, memory_order_relaxed);
            if (atomic_exchange_explicit(&res[5], 1u, memory_order_relaxed) == 0u)
                atomic_store_explicit(&res[4], j, memory_order_relaxed);
        }
    }
    wmark[j] = 1;
    wval[j] = b;
}
)";

} // namespace ps4gnm_hazard_pool
