// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - unjitter: listed draws rasterise without the game's TAA projection jitter.
//
// A temporal-AA game moves its projection by a sub-pixel offset every frame (a short sequence, e.g. 8 phases of
// +-0.4 px) and resolves the jittered frames in its TAA pass. Geometry whose detail is about one pixel apart on
// screen (a radiator grille's slats far away, a railing) aliases: each pixel centre samples either a slat or the gap
// behind it, the jitter moves that moire by about a period per frame, whole regions flip bright/dark in the G-buffer,
// and the TAA clamps its history to the flipping neighbourhood, so the flicker reaches the screen.
//
// The jitter is a constant offset in normalized device coordinates: clip.xy += j * clip.w, so after the divide every
// vertex of the draw moves by the same j. A constant NDC offset is a viewport translation, so a listed draw is drawn
// with its viewport origin moved back by the jitter in pixels: the draw rasterises at the same sub-pixel position every
// frame (its moire is steady), with no change to the shader, its outputs (motion vectors are interpolants), the
// pipeline or the shader lists. Every other draw keeps the jitter and the TAA's anti-aliasing.
//
// Words (a title profile; off by default):
//   PS4_GNM_UNJITTER=<VS program hash hex>[:<index count>][,...]  the draws to unjitter (no count: every draw of that VS)
//   PS4_GNM_UNJITTER_SRC=<buffer>:<word x>:<word y>:<scale x>:<scale y>:<centre>
//       where the frame's jitter is: read-only guest buffer <buffer> of the draw's VS (a number: that buffer of the
//       shader; s<bytes>: the first of its buffers of exactly that size, for VS families that bind the same view
//       constants at different places), 32-bit float words <word x>, <word y>; jitter in NDC = scale * (word - centre).
//       Read when the CP records the draw.
// A jitter beyond kUnjitterMaxNdc, or more than a pixel at the draw's viewport (not a sub-pixel jitter), leaves the
// draw as it is.
#pragma once

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

namespace ps4gnm {

constexpr float kUnjitterMaxNdc = 0.02f; // 1 px at a 100-px-wide viewport

struct UnjitterKey {
    uint64_t vs = 0;
    uint32_t count = 0; // 0: any
};

struct UnjitterWords {
    std::vector<UnjitterKey> keys;
    bool src_ok = false;
    uint32_t buf = 0, buf_size = 0, wx = 0, wy = 0; // buf_size != 0: the source is the first buffer of that size
    float kx = 0.f, ky = 0.f, centre = 0.f;
    bool On() const { return src_ok && !keys.empty(); }
    bool Wants(uint64_t vs, uint32_t count) const {
        for (const UnjitterKey& k : keys)
            if (k.vs == vs && (!k.count || k.count == count)) return true;
        return false;
    }
};

inline UnjitterWords ParseUnjitter(const char* list, const char* src) {
    UnjitterWords w;
    for (const char* p = list; p && *p;) {
        char* e = nullptr;
        UnjitterKey k;
        k.vs = strtoull(p, &e, 16);
        bool ok = e != p;
        if (ok && *e == ':') k.count = (uint32_t)strtoul(e + 1, &e, 10);
        ok = ok && (*e == ',' || *e == '\0');
        if (ok && k.vs) w.keys.push_back(k);
        while (*e && *e != ',') ++e; // a malformed entry is skipped up to the next one
        p = *e == ',' ? e + 1 : e;
    }
    if (src && *src) {
        const char* p = src;
        uint32_t by_size = 0;
        if (*p == 's') ++p, by_size = 1;
        double v[6] = {};
        bool ok = true;
        for (int n = 0; n < 6 && ok; ++n) {
            char* e = nullptr;
            v[n] = strtod(p, &e);
            ok = e != p && (n < 5 ? *e == ':' : *e == '\0');
            p = e + 1;
        }
        if (ok && v[0] >= 0 && (!by_size || v[0] >= 4) && v[1] >= 0 && v[2] >= 0 && (v[3] != 0 || v[4] != 0)) {
            w.buf = by_size ? 0 : (uint32_t)v[0], w.buf_size = by_size ? (uint32_t)v[0] : 0, w.wx = (uint32_t)v[1], w.wy = (uint32_t)v[2];
            w.kx = (float)v[3], w.ky = (float)v[4], w.centre = (float)v[5];
            w.src_ok = true;
        }
    }
    return w;
}

// The frame's jitter in NDC from the source buffer's words (n: words in the buffer). False: words out of the buffer,
// not finite, or too large for a sub-pixel jitter.
inline bool JitterFromWords(const UnjitterWords& w, const float* words, size_t n, float* jx, float* jy) {
    if (!w.src_ok || !words || w.wx >= n || w.wy >= n) return false;
    const float x = w.kx * (words[w.wx] - w.centre), y = w.ky * (words[w.wy] - w.centre);
    if (!isfinite(x) || !isfinite(y) || fabsf(x) > kUnjitterMaxNdc || fabsf(y) > kUnjitterMaxNdc) return false;
    *jx = x, *jy = y;
    return true;
}

// Metal's viewport transform: x_w = (x_ndc + 1) * width / 2 + origin_x, y_w = (1 - y_ndc) * height / 2 + origin_y
// (width/height may be negative). Removing an NDC offset (jx, jy) from every vertex moves the origin.
// False (nothing moved) if that would be more than a pixel: no sub-pixel jitter at this viewport.
inline bool UnjitterViewport(double* origin_x, double* origin_y, double width, double height, float jx, float jy) {
    const double dx = (double)jx * width * 0.5, dy = (double)jy * height * 0.5;
    if (fabs(dx) > 1.0 || fabs(dy) > 1.0) return false;
    *origin_x -= dx;
    *origin_y += dy;
    return true;
}

} // namespace ps4gnm
