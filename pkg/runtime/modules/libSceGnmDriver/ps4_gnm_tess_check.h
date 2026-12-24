// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - PS4_GNM_TESS_CHECK=1 (diagnostics, default off): one compute tessellation's outputs checked on the CPU
 * after its command buffer completed, before its upload memory is reused (TessCheckDone, ps4_gnm_draw.mm).
 *
 * The compute tessellator (ps4_tess_count / offsets / emit, or their PS4_GNM_TESS_MULTI batch forms) writes, per draw
 * instance, the indexed indirect draw's arguments (Result), the domain points (float4: u, v, w, patch as uint) and the
 * indices into them. The DS + PS draw then reads index[0, draw[0]) and every point an index names, and the HS outputs of
 * that point's patch. An out-of-bounds value in any of them is a GPU read past its buffer (a page fault on Metal 4 when
 * it leaves mapped memory). The check: draw[0] within the index capacity, one instance, every index below the points
 * the kept patches wrote (and the capacity), every named point's patch below the patch count.
 *
 * Pure C++ (no Metal): tests/gnmdriver/tess_check_unit.cpp.
 */
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ps4gnm_tess_check {

// ps4gnm_tess::Result (ps4_gnm_tessellator.h)
struct Result {
    uint32_t draw[5];
    uint32_t dropped, needed_points, needed_indices;
};
static_assert(sizeof(Result) == 32, "the kernels' Result");

// True: the outputs are in bounds. False: why (the first problem) in why[0, n).
inline bool Check(const Result& r, const uint32_t* indices, const float* points, uint32_t point_cap, uint32_t index_cap,
                  uint32_t patch_count, char* why, size_t n) {
    const uint32_t count = r.draw[0];
    if (count > index_cap) {
        snprintf(why, n, "index count %u > capacity %u", count, index_cap);
        return false;
    }
    if (r.draw[1] != 1) {
        snprintf(why, n, "instance count %u", r.draw[1]);
        return false;
    }
    const uint32_t kept_points = r.needed_points < point_cap ? r.needed_points : point_cap;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t v = indices[i];
        if (v >= kept_points) {
            snprintf(why, n, "index[%u] = %u (points kept %u, capacity %u)", i, v, kept_points, point_cap);
            return false;
        }
        uint32_t patch;
        memcpy(&patch, &points[(size_t)v * 4 + 3], 4);
        if (patch >= patch_count) {
            snprintf(why, n, "point %u (index[%u]) of patch %u >= %u patches", v, i, patch, patch_count);
            return false;
        }
    }
    return true;
}

} // namespace ps4gnm_tess_check
