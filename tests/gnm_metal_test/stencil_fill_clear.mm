// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * A compute fill that clears a depth target's HTILE and runs on over its stencil plane.
 *
 * A title clears its depth target with one buffer fill of zeroes that starts at the HTILE and
 * covers the stencil plane right after it (HTILE 0x...70000 + 0x30000 bytes, then the 2048x1152
 * 8-bit stencil plane). On the PS4 the stencil plane is that memory; here it is the stencil of
 * the Metal depth texture, so the fast clear must clear it too, or the stencil keeps the bits of
 * every earlier frame. FillCoversStencilPlane decides which fills do. Synthetic registers only.
 */

#include "ps4_gnm_resources.h"

#include <assert.h>
#include <stdio.h>
#include <vector>

using namespace ps4gnm;

static DepthTarget Target(uint64_t htile, uint64_t stencil, bool stencil_valid) {
    std::vector<uint32_t> regs(0x10000, 0);
    regs[reg::DB_Z_INFO] = 3u | 1u << 29;                    // Z32Float, HTILE on
    regs[reg::DB_STENCIL_INFO] = (stencil_valid ? 1u : 0u) | 1u << 29; // stencil 8, TILE_STENCIL_DISABLE
    regs[reg::DB_Z_READ_BASE] = 0x10be7000u;
    regs[reg::DB_STENCIL_READ_BASE] = (uint32_t)(stencil >> 8);
    regs[reg::DB_HTILE_DATA_BASE] = (uint32_t)(htile >> 8);
    regs[reg::DB_DEPTH_SIZE] = ((2048 / 8 - 1) & 0x7FF) | (((1152 / 8 - 1) & 0x7FF) << 11);
    regs[reg::DB_DEPTH_SLICE] = 2048 * 1152 / 64 - 1;         // tiles of 8x8 per slice, minus 1
    regs[reg::DB_DEPTH_VIEW] = 0;                             // slice 0, one slice
    DepthTarget d;
    DecodeDepthTarget(regs.data(), &d);
    return d;
}

int main(void) {
    const uint64_t htile = 0x108c770000ull, stencil = 0x108c7a0000ull;
    const DepthTarget d = Target(htile, stencil, true);
    assert(d.htile_enable && d.StencilValid());
    assert(d.StencilBytes() == 2048ull * 1152);

    // the title's fill: from the HTILE through the end of the stencil plane
    const uint64_t whole = stencil + 2048ull * 1152 - htile; // 2555904 bytes
    assert(whole == 2555904);
    assert(FillCoversStencilPlane(htile, whole, d));
    // longer is fine too
    assert(FillCoversStencilPlane(htile, whole + 4096, d));
    // the HTILE only (the usual fast clear): the stencil plane keeps its contents
    assert(!FillCoversStencilPlane(htile, stencil - htile, d));
    // one byte short of the plane's end
    assert(!FillCoversStencilPlane(htile, whole - 1, d));
    // a fill that starts after the plane's start
    assert(!FillCoversStencilPlane(stencil + 16, whole, d));
    // size not known (kAllMeta)
    assert(!FillCoversStencilPlane(htile, ~0ull, d));
    // no stencil plane
    const DepthTarget nos = Target(htile, stencil, false);
    assert(!FillCoversStencilPlane(htile, whole, nos));
    // a stencil plane below the fill's start (no wrap-around)
    const DepthTarget below = Target(htile, 0x1000000000ull, true);
    assert(!FillCoversStencilPlane(htile, whole, below));

    printf("[stencil-fill-test] stencil fill coverage OK\n");
    return 0;
}
