// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - PS4_GNM_FILL_CLEAR: GPU colour surfaces refreshed from guest memory that only fills of one
// dword wrote since the GPU last wrote them.
//
// Spider-Man clears its render targets by filling their memory with the Gnm toolkit fill kernel (kFillHash, a
// buffer store of a repeated pattern), 10-15 surfaces a frame at 1080p. The texture cache then marks each surface
// guest newer and the next use copied it back from guest memory: a detile of ~8 MiB per surface (1.6-2.1 ms of GPU
// a frame in "texture upload (detile)"). When every write that marked the surface stored the same dword, the
// surface's guest bytes are that dword repeated, whatever the tiling; for the dword 0 every texel is 0 bits in
// every colour format, so a clear gives exactly what the detile gives.
//
// FillTrack: what the buffer writes over a surface stored since its last GPU write. UniformFillValue: the dword a
// run of the fill kernel stores over ALL of its destination, from its control words, user data and source.
#pragma once

#include <stdint.h>

#include <algorithm>

namespace ps4gnm {

struct FillTrack {
    enum : uint8_t { kNone = 0, kOne = 1, kMixed = 2 };
    uint8_t state = kNone;
    uint32_t value = 0;
    // a buffer write over the surface: fill nullptr = contents not known
    void Note(const uint32_t* fill) {
        if (!fill) state = kMixed;
        else if (state == kNone) state = kOne, value = *fill;
        else if (state == kOne && value != *fill) state = kMixed;
    }
    void Reset() { state = kNone, value = 0; }
    void Unknown() { state = kMixed; }
    bool Known() const { return state == kOne; }
};

// The fill kernel (one row of 64-thread groups): thread i < n stores src[i % c1] (0 past the source), with
// n = min(c0, user data 6, threads, destination dwords). True, with the dword, only when the run stores the whole
// destination (n * 4 == dst_bytes) and its pattern (at most 64 dwords) is one dword.
inline bool UniformFillValue(uint32_t c0, uint32_t c1, uint32_t ud6, uint32_t groups, uint64_t dst_bytes, const uint32_t* src,
                             uint64_t src_dwords, uint32_t* value) {
    const uint64_t n = std::min<uint64_t>({c0, ud6, (uint64_t)groups * 64, dst_bytes / 4});
    if (!c1 || c1 > 64 || !n || n * 4 != dst_bytes) return false;
    const uint32_t v0 = src_dwords ? src[0] : 0u;
    for (uint64_t k = 1; k < c1; ++k)
        if ((k < src_dwords ? src[k] : 0u) != v0) return false;
    *value = v0;
    return true;
}

// The mask form of the fill kernel (the same buffers and bounds; thread i stores src[i & c1], 0 past the source):
// the indices reached are the sub-masks of c1 below n. Same contract as UniformFillValue; c1 = 0 stores src[0].
inline bool UniformFillValueMask(uint32_t c0, uint32_t c1, uint32_t ud6, uint32_t groups, uint64_t dst_bytes, const uint32_t* src,
                                 uint64_t src_dwords, uint32_t* value) {
    const uint64_t n = std::min<uint64_t>({c0, ud6, (uint64_t)groups * 64, dst_bytes / 4});
    if (c1 > 63 || !n || n * 4 != dst_bytes) return false;
    const uint32_t v0 = src_dwords ? src[0] : 0u;
    for (uint64_t k = 1; k <= c1 && k < n; ++k)
        if ((k & ~(uint64_t)c1) == 0 && (k < src_dwords ? src[k] : 0u) != v0) return false;
    *value = v0;
    return true;
}

} // namespace ps4gnm
