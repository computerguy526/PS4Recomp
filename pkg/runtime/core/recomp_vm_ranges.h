// SPDX-License-Identifier: GPL-2.0-or-later
// Range helpers of recomp_vm_free. The extents it unmaps come from the address-ordered extent list, often
// thousands of touching pieces; handling each piece against the whole extent list and the direct-memory
// list was quadratic (a game unmapping a region made of many pieces stalled a thread for tens of ms).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t addr, size;
} RecompVmRange;

// Merges ranges that touch (a.addr + a.size == b.addr) in place, for ranges ascending by address.
// Returns the new count, or 0 with *sorted = false (r untouched) when they are not ascending and
// non-overlapping: callers then keep the unmerged list.
static inline size_t recomp_vm_merge_ranges(RecompVmRange *r, size_t n, bool *sorted) {
    *sorted = true;
    for (size_t i = 1; i < n; i++) {
        if (r[i].addr < r[i - 1].addr + r[i - 1].size) {
            *sorted = false;
            return 0;
        }
    }
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (k > 0 && r[k - 1].addr + r[k - 1].size == r[i].addr) {
            r[k - 1].size += r[i].size;
        } else {
            r[k++] = r[i];
        }
    }
    return k;
}

// Whether [addr, addr+size) lies in one range of the ascending list; *j is a cursor that only moves forward
// (start at 0, query ascending addresses): one pass over an ascending extent list is linear.
static inline bool recomp_vm_range_contains(const RecompVmRange *r, size_t n, size_t *j, uint64_t addr, uint64_t size) {
    while (*j < n && r[*j].addr + r[*j].size <= addr) (*j)++;
    return *j < n && addr >= r[*j].addr && addr + size <= r[*j].addr + r[*j].size;
}
