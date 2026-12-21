// Window downscale of the presented frame (PS4_PRESENT_DOWNSCALE=area (default) | bilinear).
// When the window's backing size (pixels) is below the frame, CoreAnimation would minify the
// drawable with plain bilinear (2 x 2 taps): at 2x and more that skips most of the frame's
// pixels, so one-pixel detail (thin edges, shadow edges, TAA residue) shimmers. With "area" the
// presenter draws into a drawable of the window's backing size and averages every covered
// source texel by its exact coverage (a box filter). "bilinear" keeps the old path.
// Pure helpers + the shader text; host test tests/videoout/present_downscale_unit.m.
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum { PS4_DS_AREA = 0, PS4_DS_BILINEAR = 1 } Ps4DownscaleMode;

static inline Ps4DownscaleMode ps4_downscale_mode(const char *env) {
    return (env && !strcmp(env, "bilinear")) ? PS4_DS_BILINEAR : PS4_DS_AREA;
}

// The size to draw at for a frame of iw x ih shown in a window of bw x bh backing pixels (aspect
// kept). Returns 1 and sets *ow/*oh when the frame is larger than the window on either axis
// (and the result is at least 1 x 1); 0 = present at the frame's size (nothing to shrink).
static inline int ps4_downscale_fit(unsigned iw, unsigned ih, unsigned bw, unsigned bh, unsigned *ow, unsigned *oh) {
    if (!iw || !ih || !bw || !bh) return 0;
    if (bw >= iw && bh >= ih) return 0;
    double s = (double)bw / iw;
    if ((double)bh / ih < s) s = (double)bh / ih;
    unsigned w = (unsigned)llround(iw * s), h = (unsigned)llround(ih * s);
    if (w > bw) w = bw;
    if (h > bh) h = bh;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *ow = w;
    *oh = h;
    return 1;
}

// Coverage of source texel i by the output pixel's footprint [x0, x1) (source units).
static inline float ps4_downscale_cover(int i, float x0, float x1) {
    const float lo = (float)i > x0 ? (float)i : x0, hi = (float)(i + 1) < x1 ? (float)(i + 1) : x1;
    return hi > lo ? hi - lo : 0.0f;
}

// CPU reference of the shader for one channel of a w x h plane (values 0..1, no gamma/sRGB):
// output pixel (ox, oy) of an ow x oh result.
static inline float ps4_downscale_ref(const float *src, unsigned w, unsigned h, unsigned ow, unsigned oh, unsigned ox,
                                      unsigned oy) {
    const float sx = (float)w / ow, sy = (float)h / oh;
    const float x0 = ox * sx, x1 = x0 + sx, y0 = oy * sy, y1 = y0 + sy;
    float acc = 0.0f, wsum = 0.0f;
    for (int j = (int)floorf(y0); j < (int)ceilf(y1) && j < (int)h; j++) {
        const float wy = ps4_downscale_cover(j, y0, y1);
        for (int i = (int)floorf(x0); i < (int)ceilf(x1) && i < (int)w; i++) {
            const float wt = wy * ps4_downscale_cover(i, x0, x1);
            acc += wt * src[(size_t)j * w + i];
            wsum += wt;
        }
    }
    return wsum > 0 ? acc / wsum : 0.0f;
}

// Fragment shader. prm: xy = destination origin, z = encoding exponent (ps4_output_gamma_param), w = 1 if the
// source view decodes sRGB. dsp: xy = source texels per output pixel, z = 1 to apply the output gamma.
// At most 24 x 24 taps (a source up to 24 times the window; beyond that the footprint is clipped).
#define PS4_DOWNSCALE_MSL                                                                                         \
    "#include <metal_stdlib>\n"                                                                                   \
    "using namespace metal;\n"                                                                                    \
    "struct VOut { float4 pos [[position]]; };\n"                                                                 \
    "vertex VOut ds_vs(uint vid [[vertex_id]]) {\n"                                                               \
    "    float2 p = float2((vid << 1) & 2, vid & 2);\n"                                                           \
    "    VOut o; o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0); return o;\n"                                            \
    "}\n"                                                                                                         \
    "fragment float4 ds_fs(VOut in [[stage_in]], texture2d<float> src [[texture(0)]],\n"                          \
    "                      constant float4& prm [[buffer(0)]], constant float4& dsp [[buffer(1)]]) {\n"           \
    "    const float2 o = floor(in.pos.xy - prm.xy);\n"                                                           \
    "    const float2 a = o * dsp.xy, b = a + dsp.xy;\n"                                                          \
    "    const int w = int(src.get_width()), h = int(src.get_height());\n"                                        \
    "    const int i0 = int(floor(a.x)), i1 = min(min(int(ceil(b.x)), w), i0 + 24);\n"                            \
    "    const int j0 = int(floor(a.y)), j1 = min(min(int(ceil(b.y)), h), j0 + 24);\n"                            \
    "    float3 acc = 0.0; float ws = 0.0;\n"                                                                     \
    "    for (int j = j0; j < j1; j++) {\n"                                                                       \
    "        const float wy = max(0.0, min(float(j + 1), b.y) - max(float(j), a.y));\n"                           \
    "        for (int i = i0; i < i1; i++) {\n"                                                                   \
    "            const float wt = wy * max(0.0, min(float(i + 1), b.x) - max(float(i), a.x));\n"                  \
    "            acc += wt * src.read(uint2(i, j)).rgb; ws += wt;\n"                                              \
    "        }\n"                                                                                                 \
    "    }\n"                                                                                                     \
    "    float3 e = ws > 0.0 ? acc / ws : float3(0.0);\n"                                                         \
    "    if (prm.w > 0.5) e = select(1.055 * pow(e, 1.0 / 2.4) - 0.055, 12.92 * e, e <= 0.0031308);\n"            \
    "    if (dsp.z > 0.5) e = pow(e, prm.z);\n"                                                                   \
    "    return float4(saturate(e), 1.0);\n"                                                                      \
    "}\n"
