// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Guest writes to the depth and stencil planes of depth targets (PS4_GNM_DEPTH_GUEST_WRITES).
 *
 * The host keeps a depth target's planes in a Metal texture that is never loaded from guest memory.
 * ps4gnm::DepthGuestWrites decides what a guest write (compute fill, CP DMA, CPU write) of a plane
 * means for the plane's next use: a clear with the fill's value, an upload of the whole plane, an
 * upload of the written bytes only, or nothing. Synthetic DB registers (DecodeDepthTarget) and
 * synthetic guest memory (a tiled stencil plane made with TileSurface) only.
 */

#include "ps4_gnm_depth_guest_writes.h"
#include "ps4_gnm_resources.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <vector>

using namespace ps4gnm;
using DGW = DepthGuestWrites;

namespace {

constexpr uint64_t kZ = 0x108be70000ull, kHtile = 0x108c770000ull, kS = 0x108c7a0000ull;
constexpr uint32_t kW = 2048, kH = 1152;

// zfmt: 0 invalid, 1 Z16, 3 Z32F; stencil: Stencil8 or none
DepthTarget Target(uint32_t zfmt, bool stencil, uint32_t slices = 1, uint32_t w = kW, uint32_t h = kH,
                   uint32_t tile_mode = 0 /* Depth2DThin64 */) {
    std::vector<uint32_t> regs(0x10000, 0);
    regs[reg::DB_Z_INFO] = zfmt | 1u << 29 | tile_mode << 20; // HTILE on
    regs[reg::DB_STENCIL_INFO] = (stencil ? 1u : 0u) | 1u << 29;
    regs[reg::DB_Z_READ_BASE] = (uint32_t)(kZ >> 8);
    regs[reg::DB_STENCIL_READ_BASE] = (uint32_t)(kS >> 8);
    regs[reg::DB_HTILE_DATA_BASE] = (uint32_t)(kHtile >> 8);
    regs[reg::DB_DEPTH_SIZE] = ((w / 8 - 1) & 0x7FF) | (((h / 8 - 1) & 0x7FF) << 11);
    regs[reg::DB_DEPTH_SLICE] = w * h / 64 - 1;
    regs[reg::DB_DEPTH_VIEW] = (slices - 1) << 13;
    DepthTarget d;
    DecodeDepthTarget(regs.data(), &d);
    return d;
}

void Bind(DGW& g, const void* tex, const DepthTarget& d, bool host_stencil, uint64_t site = 0) {
    DGW::PlaneInfo dp, sp;
    DGW::PlanesOf(d, host_stencil, &dp, &sp);
    g.Register(tex, dp, sp, site);
}

void TestPlanes() {
    const DepthTarget d = Target(3, true);
    DGW::PlaneInfo dp, sp;
    DGW::PlanesOf(d, true, &dp, &sp);
    assert(dp.addr == kZ && dp.bytes == 4ull * kW * kH && dp.elem_bits == 32 && dp.slices == 1);
    assert(sp.addr == kS && sp.bytes == 1ull * kW * kH && sp.elem_bits == 8);
    // a host texture without stencil does not track the stencil plane
    DGW::PlanesOf(d, false, &dp, &sp);
    assert(dp.Valid() && !sp.Valid());
    // depth-only target
    DGW::PlanesOf(Target(3, false), true, &dp, &sp);
    assert(dp.Valid() && !sp.Valid());
    // stencil-only target (Z invalid)
    DGW::PlanesOf(Target(0, true), true, &dp, &sp);
    assert(!dp.Valid() && sp.Valid() && sp.addr == kS);
    // Z16
    DGW::PlanesOf(Target(1, true), true, &dp, &sp);
    assert(dp.elem_bits == 16 && dp.bytes == 2ull * kW * kH && sp.bytes == 1ull * kW * kH);
}

void TestConstant() {
    uint32_t v = 0;
    assert(DGW::ConstantElement(8, 0, &v) && v == 0);
    assert(DGW::ConstantElement(8, 0x04040404u, &v) && v == 4);
    assert(!DGW::ConstantElement(8, 0x00000004u, &v));
    assert(DGW::ConstantElement(16, 0xFFFFFFFFu, &v) && v == 0xFFFF);
    assert(!DGW::ConstantElement(16, 0x0000FFFFu, &v));
    assert(DGW::ConstantElement(32, 0x3F800000u, &v) && v == 0x3F800000u);
}

void TestFullZeroFill() {
    DGW g;
    int tex;
    const DepthTarget d = Target(3, true);
    Bind(g, &tex, d, true);
    // a CP DMA fill of zeroes over the whole stencil plane: the next draw clears the stencil to 0
    assert(g.NoteWrite(kS, d.StencilBytes(), true, 0) == 1);
    assert(g.AnyPending());
    DGW::Pending p = g.TakePending(&tex, DGW::kStencil, 0);
    assert(p.action == DGW::Action::Clear && p.value == 0);
    assert(!g.AnyPending());
    // the depth plane is untouched
    assert(g.TakePending(&tex, DGW::kDepth, 0).action == DGW::Action::None);
}

void TestFullConstantFill() {
    DGW g;
    int tex;
    const DepthTarget d = Target(3, true);
    Bind(g, &tex, d, true);
    // stencil 0x80 everywhere, depth 1.0f everywhere: clears with those values
    assert(g.NoteWrite(kS, d.StencilBytes(), true, 0x80808080u) == 1);
    assert(g.NoteWrite(kZ, 4ull * kW * kH, true, 0x3F800000u) == 1);
    DGW::Pending s = g.TakePending(&tex, DGW::kStencil, 0);
    assert(s.action == DGW::Action::Clear && s.value == 0x80);
    DGW::Pending z = g.TakePending(&tex, DGW::kDepth, 0);
    assert(z.action == DGW::Action::Clear && z.value == 0x3F800000u);
    // a pattern that is not one stencil byte everywhere: an upload of the whole plane
    assert(g.NoteWrite(kS, d.StencilBytes(), true, 0x01020304u) == 1);
    s = g.TakePending(&tex, DGW::kStencil, 0);
    assert(s.action == DGW::Action::Upload && s.full);
    // a compute fill (value unknown) over the HTILE and the stencil plane, the title's clear:
    // the whole stencil plane is copied from guest memory (the narrow rule's case is a subset)
    const uint64_t whole = kS + d.StencilBytes() - kHtile;
    assert(FillCoversStencilPlane(kHtile, whole, d));
    assert(g.NoteWrite(kHtile, whole, false, 0) == 1);
    s = g.TakePending(&tex, DGW::kStencil, 0);
    assert(s.action == DGW::Action::Upload && s.full && s.ranges.empty());
    assert(g.TakePending(&tex, DGW::kDepth, 0).action == DGW::Action::None);
}

void TestPartial() {
    DGW g;
    int tex;
    const DepthTarget d = Target(3, true);
    Bind(g, &tex, d, true);
    // two writes into the stencil plane: an upload of those bytes only (merged ranges)
    assert(g.NoteWrite(kS + 4096, 1024, false, 0) == 1);
    assert(g.NoteWrite(kS + 5120, 1024, true, 0) == 1); // adjacent: merged
    assert(g.NoteWrite(kS + 65536, 256, false, 0) == 1);
    DGW::Pending p = g.TakePending(&tex, DGW::kStencil, 0);
    assert(p.action == DGW::Action::Upload && !p.full);
    assert(p.ranges.size() == 2);
    assert(p.ranges[0].first == 4096 && p.ranges[0].second == 6144);
    assert(p.ranges[1].first == 65536 && p.ranges[1].second == 65792);
    // a write that starts before the plane is clipped to it
    assert(g.NoteWrite(kS - 100, 200, false, 0) == 1);
    p = g.TakePending(&tex, DGW::kStencil, 0);
    assert(p.ranges.size() == 1 && p.ranges[0].first == 0 && p.ranges[0].second == 100);
    // partial writes that together cover the plane: a whole-plane upload
    assert(g.NoteWrite(kS, d.StencilBytes() / 2, false, 0) == 1);
    assert(g.NoteWrite(kS + d.StencilBytes() / 2, d.StencilBytes() / 2, false, 0) == 1);
    p = g.TakePending(&tex, DGW::kStencil, 0);
    assert(p.action == DGW::Action::Upload && p.full);
    // a clear pending, then a partial write: guest memory holds the fill and the write: whole plane
    assert(g.NoteWrite(kZ, 4ull * kW * kH, true, 0) == 1);
    assert(g.NoteWrite(kZ + 64, 64, false, 0) == 1);
    p = g.TakePending(&tex, DGW::kDepth, 0);
    assert(p.action == DGW::Action::Upload && p.full);
}

void TestUnrelated() {
    DGW g;
    int tex;
    const DepthTarget d = Target(3, true);
    Bind(g, &tex, d, true);
    // the HTILE alone (the usual fast clear), a range below the depth plane, past the stencil plane
    assert(g.NoteWrite(kHtile, kS - kHtile, true, 0) == 0);
    assert(g.NoteWrite(kZ - 4096, 4096, true, 0) == 0);
    assert(g.NoteWrite(kS + d.StencilBytes(), 1 << 20, false, 0) == 0);
    assert(g.NoteWrite(0x2000000000ull, 64, false, 0) == 0);
    assert(!g.AnyPending());
    // a texture that was never bound has nothing pending
    int other;
    assert(g.TakePending(&other, DGW::kStencil, 0).action == DGW::Action::None);
}

void TestDepthOnlyStencilOnly() {
    // depth-only target: a fill over where a stencil plane would be does nothing
    {
        DGW g;
        int tex;
        const DepthTarget d = Target(3, false);
        Bind(g, &tex, d, false);
        assert(g.NoteWrite(kS, 1ull * kW * kH, true, 0) == 0);
        assert(g.NoteWrite(kZ, 4ull * kW * kH, true, 0) == 1);
        DGW::Pending p = g.TakePending(&tex, DGW::kDepth, 0);
        assert(p.action == DGW::Action::Clear && p.value == 0);
        assert(g.TakePending(&tex, DGW::kStencil, 0).action == DGW::Action::None);
    }
    // stencil-only target: the stencil plane is tracked, nothing at the (unused) Z base
    {
        DGW g;
        int tex;
        const DepthTarget d = Target(0, true);
        Bind(g, &tex, d, true);
        assert(g.NoteWrite(kZ, 4ull * kW * kH, true, 0) == 0);
        assert(g.NoteWrite(kS, d.StencilBytes(), true, 0xFFFFFFFFu) == 1);
        DGW::Pending p = g.TakePending(&tex, DGW::kStencil, 0);
        assert(p.action == DGW::Action::Clear && p.value == 0xFF);
    }
    // Z16 depth-only: a 16-bit constant clears, a mixed pattern uploads
    {
        DGW g;
        int tex;
        const DepthTarget d = Target(1, false);
        Bind(g, &tex, d, false);
        assert(g.NoteWrite(kZ, 2ull * kW * kH, true, 0xFFFFFFFFu) == 1);
        DGW::Pending p = g.TakePending(&tex, DGW::kDepth, 0);
        assert(p.action == DGW::Action::Clear && p.value == 0xFFFF);
        assert(g.NoteWrite(kZ, 2ull * kW * kH, true, 0x0000FFFFu) == 1);
        p = g.TakePending(&tex, DGW::kDepth, 0);
        assert(p.action == DGW::Action::Upload && p.full);
    }
}

void TestDropSlicesStale() {
    // the draw clears the plane itself: the pending clear / upload is superseded
    {
        DGW g;
        int tex;
        const DepthTarget d = Target(3, true);
        Bind(g, &tex, d, true);
        assert(g.NoteWrite(kS, d.StencilBytes(), true, 0) == 1);
        assert(g.Drop(&tex, DGW::kStencil, 0));
        assert(!g.AnyPending());
        assert(g.NoteWrite(kZ + 64, 64, false, 0) == 1);
        assert(g.Drop(&tex, DGW::kDepth, 0));
        assert(!g.AnyPending());
    }
    // an array of 3 slices: a whole-plane fill clears each slice at its first use
    {
        DGW g;
        int tex;
        const DepthTarget d = Target(3, false, 3, 256, 256);
        Bind(g, &tex, d, false);
        assert(g.NoteWrite(kZ, 3ull * 4 * 256 * 256, true, 0) == 1);
        assert(g.TakePending(&tex, DGW::kDepth, 1).action == DGW::Action::Clear);
        assert(g.TakePending(&tex, DGW::kDepth, 1).action == DGW::Action::None);
        assert(g.AnyPending());
        assert(g.TakePending(&tex, DGW::kDepth, 0).action == DGW::Action::Clear);
        assert(g.TakePending(&tex, DGW::kDepth, 2).action == DGW::Action::Clear);
        assert(!g.AnyPending());
        // a sampled read takes all of it as a whole-plane upload
        assert(g.NoteWrite(kZ, 3ull * 4 * 256 * 256, true, 0) == 1);
        DGW::Pending p = g.TakeAll(&tex, DGW::kDepth);
        assert(p.action == DGW::Action::Upload && p.full && !g.AnyPending());
    }
    // a store encoded before the plane's last use and known only later is stale
    {
        DGW g;
        int tex;
        const DepthTarget d = Target(3, true);
        Bind(g, &tex, d, true, 10);
        assert(g.NoteWrite(kS, d.StencilBytes(), false, 0, 9) == 0);
        assert(g.GetStats().stale == 1);
        assert(g.NoteWrite(kS, d.StencilBytes(), false, 0, 11) == 1);
    }
    // a re-bind with another layout forgets what was pending
    {
        DGW g;
        int tex;
        Bind(g, &tex, Target(3, true), true);
        assert(g.NoteWrite(kS, 64, false, 0) == 1);
        Bind(g, &tex, Target(3, true, 1, 1024, 512), true);
        assert(!g.AnyPending());
    }
}

// Synthetic guest memory: a tiled stencil plane. A partial upload restricted to the written bytes
// (RestrictMap over BuildDetileMap) changes exactly the texels whose bytes were written; the host's
// other texels keep their values.
void TestPartialUploadMemory() {
    const uint32_t w = 256, h = 128;
    const DepthTarget d = Target(3, true, 1, w, h);
    SurfaceDesc sd = d.ToSurfaceDesc();
    sd.bpp = 8;
    SurfaceLayout layout;
    MakeSingleLevelLayout(sd, d.pitch, d.height, d.slice_bytes / 4, &layout);
    assert(layout.total_size == w * h);
    // guest stencil plane: texel (x, y) = (x ^ y) & 0xFF, tiled
    std::vector<uint8_t> linear(w * h), guest(w * h, 0);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) linear[y * w + x] = (uint8_t)((x ^ y) | 1);
    assert(TileSurface(sd, layout, linear.data(), linear.size(), guest.data(), guest.size()));
    std::vector<uint32_t> map;
    assert(BuildDetileMap(sd, layout, guest.size(), 0, 1, &map) && map.size() == w * h);
    // a full gather reproduces the image
    std::vector<uint8_t> host(w * h, 0);
    for (size_t i = 0; i < map.size(); ++i)
        if (map[i] != ~0u) host[i] = guest[map[i]];
    assert(host == linear);
    // the guest writes 2 KiB at byte 8192 of the plane (tiled order); the host had all 0x00
    DGW g;
    int tex;
    Bind(g, &tex, d, true);
    assert(g.NoteWrite(kS + 8192, 2048, false, 0) == 1);
    DGW::Pending p = g.TakePending(&tex, DGW::kStencil, 0);
    assert(p.action == DGW::Action::Upload && !p.full);
    std::vector<uint32_t> part = map;
    DGW::RestrictMap(&part, p.ranges, 1);
    std::fill(host.begin(), host.end(), 0);
    size_t changed = 0;
    for (size_t i = 0; i < part.size(); ++i)
        if (part[i] != ~0u) host[i] = guest[part[i]], ++changed;
    assert(changed == 2048);
    for (size_t i = 0; i < map.size(); ++i) {
        const bool written = map[i] >= 8192 && map[i] < 8192 + 2048;
        assert(host[i] == (written ? linear[i] : 0));
    }
    // a 4-byte element that straddles a range end is not copied (only wholly written elements are)
    std::vector<uint32_t> m4 = {0, 4, 8, 12};
    DGW::RestrictMap(&m4, {{0, 10}}, 4);
    assert(m4[0] == 0 && m4[1] == 4 && m4[2] == ~0u && m4[3] == ~0u);
}

// Many targets: the plane index finds overlapping, nested and adjacent planes; the least recently bound
// target goes once kMaxTargets are known, and a Forget drops one.
void TestManyTargets() {
    DGW g;
    static int tex[DGW::kMaxTargets + 8];
    DGW::PlaneInfo none;
    for (size_t i = 0; i < DGW::kMaxTargets; ++i) {
        DGW::PlaneInfo d;
        d.addr = 0x100000000ull + i * 0x10000;
        d.bytes = 0x10000;
        d.elem_bits = 32;
        g.Register(&tex[i], d, none);
    }
    assert(g.Targets() == DGW::kMaxTargets);
    // a write over targets 3..5 (and one byte of 6)
    assert(g.NoteWrite(0x100000000ull + 3 * 0x10000, 3 * 0x10000 + 1, true, 0) == 4);
    assert(g.TakePending(&tex[3], DGW::kDepth, 0).action == DGW::Action::Clear);
    assert(g.TakePending(&tex[4], DGW::kDepth, 0).action == DGW::Action::Clear);
    assert(g.TakePending(&tex[5], DGW::kDepth, 0).action == DGW::Action::Clear);
    DGW::Pending p6 = g.TakePending(&tex[6], DGW::kDepth, 0);
    assert(p6.action == DGW::Action::Upload && p6.ranges.size() == 1 && p6.ranges[0].second == 1);
    assert(g.TakePending(&tex[2], DGW::kDepth, 0).action == DGW::Action::None);
    // a big plane that contains small ones (a nested surface): one write hits both
    DGW::PlaneInfo big;
    big.addr = 0x100000000ull;
    big.bytes = 0x100000;
    big.elem_bits = 32;
    g.Register(&tex[DGW::kMaxTargets], big, none); // evicts tex[0], the least recently bound
    assert(g.GetStats().evicted == 1 && !g.Info(&tex[0], DGW::kDepth));
    assert(g.NoteWrite(0x100000000ull + 9 * 0x10000 + 16, 16, false, 0) == 2);
    assert(g.TakePending(&tex[9], DGW::kDepth, 0).action == DGW::Action::Upload);
    assert(g.TakePending(&tex[DGW::kMaxTargets], DGW::kDepth, 0).action == DGW::Action::Upload);
    // writes into the evicted target's range now only reach the big plane
    assert(g.NoteWrite(0x100000000ull, 16, false, 0) == 1);
    g.Forget(&tex[DGW::kMaxTargets]);
    assert(!g.AnyPending());
    assert(g.NoteWrite(0x100000000ull, 16, false, 0) == 0);
    // a re-bound target is the most recent: the next eviction takes tex[1], not it
    g.Register(&tex[1], DGW::PlaneInfo{0x100000000ull + 0x10000, 0x10000, 1, 32}, none);
    g.Register(&tex[DGW::kMaxTargets + 1], DGW::PlaneInfo{0x200000000ull, 0x1000, 1, 32}, none);
    g.Register(&tex[DGW::kMaxTargets + 2], DGW::PlaneInfo{0x200001000ull, 0x1000, 1, 32}, none);
    assert(g.Info(&tex[1], DGW::kDepth) && !g.Info(&tex[2], DGW::kDepth));
}

} // namespace

// The word is on by default; only 0 turns it off.
void TestWordDefault() {
    assert(DGW::WordOn(nullptr));
    assert(DGW::WordOn(""));
    assert(DGW::WordOn("1"));
    assert(!DGW::WordOn("0"));
}

int main(void) {
    TestWordDefault();
    TestPlanes();
    TestConstant();
    TestFullZeroFill();
    TestFullConstantFill();
    TestPartial();
    TestUnrelated();
    TestDepthOnlyStencilOnly();
    TestDropSlicesStale();
    TestPartialUploadMemory();
    TestManyTargets();
    printf("[depth-guest-writes-test] depth/stencil guest writes OK\n");
    return 0;
}
