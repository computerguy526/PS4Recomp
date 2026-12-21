// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - decal bias: listed decal draws get a small depth bias toward the camera.
//
// A mesh decal is drawn over a surface with an equal-or-nearer depth test, no depth write and no polygon offset. Its
// triangles lie in the surface's plane but are not the surface's triangles: the rasteriser snaps each vertex to its
// sub-pixel grid and sets up each triangle's depth plane on its own, so at a pixel the decal's depth differs from the
// surface's by up to a fraction of the depth change across a pixel, either way. Where it comes out farther the decal
// fails the test; with the camera moving those pixels move every frame and the decal blinks over the surface. A
// small slope-scaled bias (the depth change across one pixel of the decal's own plane) plus a constant of a few units
// of the depth format's precision keeps every decal pixel in front of its surface; it moves the decal by at most a
// pixel's worth of depth, toward the camera, and changes nothing else (no shader, pipeline or shader list).
//
// Word (a title profile; off by default):
//   PS4_GNM_DECAL_BIAS=<VS program hash hex>:<index count>[:<units>[:<slope>]][,...]
//       the draws (VS and index count, as the other per-draw words); the constant bias in units (default 2, 0..1024)
//       and the slope-scaled bias (default 1, 0..16).
// Toward the camera follows the draw's depth test: GREATER/GEQUAL (reversed Z) adds, LESS/LEQUAL subtracts; a draw with
// another test, or none, is left as it is. A bias the game set (PA_SU_SC_MODE_CNTL offsets) is kept and added to.
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

namespace ps4gnm {

constexpr float kDecalBiasDefaultUnits = 2.f, kDecalBiasMaxUnits = 1024.f;
constexpr float kDecalBiasDefaultSlope = 1.f, kDecalBiasMaxSlope = 16.f;

struct DecalBiasKey {
    uint64_t vs = 0;
    uint32_t count = 0;
    float units = kDecalBiasDefaultUnits, slope = kDecalBiasDefaultSlope;
};

struct DecalBiasWords {
    std::vector<DecalBiasKey> keys;
    bool On() const { return !keys.empty(); }
    // the key of a draw, nullptr if it is not listed
    const DecalBiasKey* Find(uint64_t vs, uint32_t count) const {
        for (const DecalBiasKey& k : keys)
            if (k.vs == vs && k.count == count) return &k;
        return nullptr;
    }
};

// "<hex>:<count>[:<units>[:<slope>]],...": an entry without an index count, or with a value out of range, is skipped
// (a decal key names one draw of a VS family, never every draw of it).
inline DecalBiasWords ParseDecalBias(const char* list) {
    DecalBiasWords w;
    for (const char* p = list; p && *p;) {
        const char* end = strchr(p, ',');
        const char* stop = end ? end : p + strlen(p);
        char* e = nullptr;
        DecalBiasKey k;
        k.vs = strtoull(p, &e, 16);
        bool ok = e != p && e < stop && *e == ':';
        if (ok) {
            const char* c = e + 1;
            k.count = (uint32_t)strtoul(c, &e, 10);
            ok = e != c && k.count != 0 && (e == stop || *e == ':');
        }
        if (ok && e < stop) {
            const char* u = e + 1;
            k.units = strtof(u, &e);
            ok = e != u && (e == stop || *e == ':') && k.units >= 0.f && k.units <= kDecalBiasMaxUnits;
        }
        if (ok && e < stop) {
            const char* u = e + 1;
            k.slope = strtof(u, &e);
            ok = e != u && e == stop && k.slope >= 0.f && k.slope <= kDecalBiasMaxSlope;
        }
        ok = ok && (k.units > 0.f || k.slope > 0.f);
        if (ok) w.keys.push_back(k);
        p = end ? end + 1 : stop;
    }
    return w;
}

// The sign of "toward the camera" for a draw with this depth test (MTLCompareFunction value): +1 for GREATER/GEQUAL,
// -1 for LESS/LEQUAL, 0 for a test that has no "toward" (never, equal, not-equal, always) or no depth test.
inline float DecalBiasToward(uint32_t mtl_compare, bool depth_test) {
    if (!depth_test) return 0.f;
    switch (mtl_compare) {
    case 4: // MTLCompareFunctionGreater
    case 6: // MTLCompareFunctionGreaterEqual
        return 1.f;
    case 1: // MTLCompareFunctionLess
    case 3: // MTLCompareFunctionLessEqual
        return -1.f;
    default:
        return 0.f;
    }
}

// A listed draw's bias added to the one it has (constant, slope; the clamp is kept). False: not changed.
inline bool ApplyDecalBias(const DecalBiasKey& k, uint32_t mtl_compare, bool depth_test, bool* bias_on, float* constant,
                           float* slope) {
    const float s = DecalBiasToward(mtl_compare, depth_test);
    if (s == 0.f) return false;
    if (!*bias_on) *constant = *slope = 0.f;
    *bias_on = true;
    *constant += s * k.units;
    *slope += s * k.slope;
    return true;
}

} // namespace ps4gnm
