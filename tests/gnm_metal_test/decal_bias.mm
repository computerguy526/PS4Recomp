// SPDX-License-Identifier: GPL-2.0-or-later
// PS4_GNM_DECAL_BIAS (ps4_gnm_decal_bias.h) on Metal: a surface (two large triangles of a plane seen in perspective,
// reversed Z, depth ~0.016 as at the ledge where the problem was found) writes depth; a decal mesh in the same plane
// but with its own vertices (a grid of small triangles, each vertex projected on its own) is drawn over it with
// GEQUAL and no depth write. Plain, the decal fails the test at many pixels (vertices snap to the sub-pixel grid and
// every triangle gets its own depth plane) and those pixels change when the camera moves (8 small camera offsets).
// With the default decal bias toward the camera every decal pixel passes in every frame; a constant bias of a few
// units alone does not do it (the error scales with the depth slope); the bias the wrong way makes more fail.
// Synthetic data.
// Run by TestMetalDecalBias (pkg/runtime).
#include <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "ps4_gnm_decal_bias.h"

static void Check(bool condition, const char* name) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", name);
        exit(1);
    }
}

constexpr uint32_t kSize = 256;

static const char* kSrc = R"(
#include <metal_stdlib>
using namespace metal;
struct V { float4 pos [[position, invariant]]; };
vertex V vs(const device float4* p [[buffer(0)]], uint i [[vertex_id]]) { V o; o.pos = p[i]; return o; }
fragment float4 fs() { return float4(1.0); }
)";

// a point (u, v in 0..1) of the plane in view space, projected (reversed infinite Z: z_clip = near, w = view depth)
static void Project(float u, float v, float cam, std::vector<float>* out) {
    const float x = -6.f + 12.f * u + cam, y = -1.5f, z = 50.f + 20.f * v; // a ledge top 50-70 m away, seen at a grazing angle
    const float p[4] = {x * 6.f, y * 6.33f + (z - 60.f) * 3.05f, 0.8f, z}; // tilted: the plane fills most of the view
    out->insert(out->end(), p, p + 4);
}

static std::vector<float> Surface(float cam) {
    std::vector<float> m;
    const float c[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i : {0, 1, 2, 0, 2, 3}) Project(c[i][0], c[i][1], cam, &m);
    return m;
}

// a 9x9 grid of cells over the middle of the surface, diagonals alternating
static std::vector<float> Decal(float cam) {
    std::vector<float> m;
    const int n = 9, a[6] = {0, 1, 2, 0, 2, 3}, b[6] = {0, 1, 3, 1, 2, 3};
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const float u0 = 0.2f + 0.6f * i / n, u1 = 0.2f + 0.6f * (i + 1) / n;
            const float v0 = 0.2f + 0.6f * j / n, v1 = 0.2f + 0.6f * (j + 1) / n;
            const float c[4][2] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
            for (int k = 0; k < 6; ++k) {
                const int idx = ((i + j) & 1) ? a[k] : b[k];
                Project(c[idx][0], c[idx][1], cam, &m);
            }
        }
    return m;
}

struct Gpu {
    id<MTLDevice> dev;
    id<MTLCommandQueue> q;
    id<MTLRenderPipelineState> surface, decal; // the surface writes no colour
    id<MTLDepthStencilState> write_ge, test_ge, always;
};

// the decal's pixels: drawn over the surface with its depth test (or ALWAYS: its coverage) and a constant bias
static std::vector<uint8_t> Draw(const Gpu& g, float cam, bool test, float bias, float slope) {
    MTLTextureDescriptor* cd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
                                                                                  width:kSize height:kSize mipmapped:NO];
    cd.usage = MTLTextureUsageRenderTarget;
    cd.storageMode = MTLStorageModeShared;
    MTLTextureDescriptor* dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                  width:kSize height:kSize mipmapped:NO];
    dd.usage = MTLTextureUsageRenderTarget;
    dd.storageMode = MTLStorageModePrivate;
    id<MTLTexture> rt = [g.dev newTextureWithDescriptor:cd], depth = [g.dev newTextureWithDescriptor:dd];
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.depthAttachment.texture = depth;
    rp.depthAttachment.loadAction = MTLLoadActionClear;
    rp.depthAttachment.clearDepth = 0.0; // reversed Z: far
    rp.depthAttachment.storeAction = MTLStoreActionDontCare;
    const std::vector<float> s = Surface(cam), d = Decal(cam);
    id<MTLCommandBuffer> cb = [g.q commandBuffer];
    id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
    [re setViewport:(MTLViewport){0, 0, (double)kSize, (double)kSize, 0, 1}];
    [re setRenderPipelineState:g.surface];
    [re setDepthStencilState:g.write_ge];
    [re setVertexBytes:s.data() length:s.size() * 4 atIndex:0];
    [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:s.size() / 4];
    [re setRenderPipelineState:g.decal];
    [re setDepthStencilState:test ? g.test_ge : g.always];
    [re setDepthBias:bias slopeScale:slope clamp:0];
    id<MTLBuffer> db = [g.dev newBufferWithBytes:d.data() length:d.size() * 4 options:MTLResourceStorageModeShared];
    [re setVertexBuffer:db offset:0 atIndex:0];
    [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:d.size() / 4];
    [re endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    Check(cb.status == MTLCommandBufferStatusCompleted, "render completed");
    std::vector<uint8_t> px(kSize * kSize);
    [rt getBytes:px.data() bytesPerRow:kSize fromRegion:MTLRegionMake2D(0, 0, kSize, kSize) mipmapLevel:0];
    return px;
}

// decal pixels (of its coverage) that fail the test, over 8 camera positions; *cov: covered pixels
static uint32_t Failed(const Gpu& g, float bias, float slope, uint32_t* cov, uint32_t* frames_with_failures) {
    uint32_t failed = 0;
    *cov = 0;
    *frames_with_failures = 0;
    for (int f = 0; f < 8; ++f) {
        const float cam = 0.0137f * f; // the camera moving sideways a few cm a frame
        const std::vector<uint8_t> all = Draw(g, cam, false, 0, 0), passed = Draw(g, cam, true, bias, slope);
        uint32_t here = 0;
        for (uint32_t i = 0; i < all.size(); ++i) {
            *cov += all[i] != 0;
            here += all[i] != 0 && passed[i] == 0;
        }
        failed += here;
        *frames_with_failures += here != 0;
    }
    return failed;
}

int main() {
    @autoreleasepool {
        // the words
        const ps4gnm::DecalBiasWords w =
            ps4gnm::ParseDecalBias("42dc0716:276,ABC:9:4,77:0,88,99:5:-1,99:5:1025,aa:5:x,bb:6:3.5:0.5,cc:7:0:0,dd:8:1:17,ee:9:0:2");
        Check(w.keys.size() == 4, "four valid keys");
        const ps4gnm::DecalBiasKey* k = w.Find(0x42dc0716, 276);
        Check(k && k->units == ps4gnm::kDecalBiasDefaultUnits && k->slope == ps4gnm::kDecalBiasDefaultSlope, "defaults");
        Check(!w.Find(0x42dc0716, 275), "the count must match");
        Check(w.Find(0xabc, 9)->units == 4.f && w.Find(0xabc, 9)->slope == ps4gnm::kDecalBiasDefaultSlope, "units given");
        Check(w.Find(0xbb, 6)->units == 3.5f && w.Find(0xbb, 6)->slope == 0.5f, "units and slope given");
        Check(w.Find(0xee, 9) && w.Find(0xee, 9)->units == 0.f && w.Find(0xee, 9)->slope == 2.f, "slope only");
        Check(!w.Find(0x77, 0) && !w.Find(0x88, 1) && !w.Find(0x99, 5) && !w.Find(0xaa, 5) && !w.Find(0xcc, 7) && !w.Find(0xdd, 8),
              "no count, zero count, values out of range, not a number, or no bias at all: skipped");
        Check(!ps4gnm::ParseDecalBias(nullptr).On() && !ps4gnm::ParseDecalBias("").On(), "off by default");
        Check(ps4gnm::DecalBiasToward(6, true) == 1.f && ps4gnm::DecalBiasToward(4, true) == 1.f, "GEQUAL/GREATER: +");
        Check(ps4gnm::DecalBiasToward(3, true) == -1.f && ps4gnm::DecalBiasToward(1, true) == -1.f, "LEQUAL/LESS: -");
        Check(ps4gnm::DecalBiasToward(2, true) == 0.f && ps4gnm::DecalBiasToward(7, true) == 0.f &&
                  ps4gnm::DecalBiasToward(5, true) == 0.f && ps4gnm::DecalBiasToward(0, true) == 0.f,
              "EQUAL/ALWAYS/NOTEQUAL/NEVER: none");
        Check(ps4gnm::DecalBiasToward(6, false) == 0.f, "no depth test: none");
        { // the game's own bias is kept and added to; a draw with no bias starts from zero
            bool on = false;
            float c = 7.f, s = 9.f; // stale values of a draw without bias
            Check(ps4gnm::ApplyDecalBias(*k, 6, true, &on, &c, &s) && on && c == 2.f && s == 1.f, "no bias before: the decal's");
            on = true, c = 1.f, s = 0.25f;
            Check(ps4gnm::ApplyDecalBias(*k, 3, true, &on, &c, &s) && c == -1.f && s == -0.75f, "LEQUAL: subtracted from the game's");
            on = false, c = 0.f, s = 0.f;
            Check(!ps4gnm::ApplyDecalBias(*k, 7, true, &on, &c, &s) && !on, "ALWAYS: unchanged");
        }

        Gpu g;
        g.dev = MTLCreateSystemDefaultDevice();
        if (!g.dev) {
            printf("SKIP: no Metal device\n");
            return 0;
        }
        g.q = [g.dev newCommandQueue];
        NSError* err = nil;
        id<MTLLibrary> lib = [g.dev newLibraryWithSource:[NSString stringWithUTF8String:kSrc] options:nil error:&err];
        Check(lib != nil, "library");
        MTLRenderPipelineDescriptor* pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [lib newFunctionWithName:@"vs"];
        pd.fragmentFunction = [lib newFunctionWithName:@"fs"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatR8Unorm;
        pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        g.decal = [g.dev newRenderPipelineStateWithDescriptor:pd error:&err];
        pd.colorAttachments[0].writeMask = MTLColorWriteMaskNone;
        g.surface = [g.dev newRenderPipelineStateWithDescriptor:pd error:&err];
        Check(g.decal && g.surface, "pipelines");
        MTLDepthStencilDescriptor* dsd = [MTLDepthStencilDescriptor new];
        dsd.depthCompareFunction = MTLCompareFunctionGreaterEqual;
        dsd.depthWriteEnabled = YES;
        g.write_ge = [g.dev newDepthStencilStateWithDescriptor:dsd];
        dsd.depthWriteEnabled = NO;
        g.test_ge = [g.dev newDepthStencilStateWithDescriptor:dsd];
        dsd.depthCompareFunction = MTLCompareFunctionAlways;
        g.always = [g.dev newDepthStencilStateWithDescriptor:dsd];

        uint32_t cov = 0, frames = 0;
        const uint32_t plain = Failed(g, 0, 0, &cov, &frames);
        printf("plain: %u of %u decal pixels fail GEQUAL over 8 frames (%u frames with failures)\n", plain, cov, frames);
        Check(cov > 8 * 4000, "the decal covers a large area");
        Check(plain > cov / 20 && frames == 8, "plain: the decal z-fights its surface in every frame (the bug's shape)");
        const float sign = ps4gnm::DecalBiasToward(MTLCompareFunctionGreaterEqual, true);
        const uint32_t constant_only = Failed(g, sign * ps4gnm::kDecalBiasDefaultUnits, 0, &cov, &frames);
        printf("constant %.0f units only: %u fail\n", ps4gnm::kDecalBiasDefaultUnits, constant_only);
        Check(constant_only > 0, "a constant of a few units alone does not keep the decal in front");
        const uint32_t biased = Failed(g, sign * ps4gnm::kDecalBiasDefaultUnits, sign * ps4gnm::kDecalBiasDefaultSlope, &cov, &frames);
        printf("default bias (%.0f units, slope %.0f) toward the camera: %u fail (%u frames)\n", ps4gnm::kDecalBiasDefaultUnits,
               ps4gnm::kDecalBiasDefaultSlope, biased, frames);
        Check(biased == 0, "with the default bias every decal pixel passes in every frame");
        const uint32_t wrong = Failed(g, -sign * ps4gnm::kDecalBiasDefaultUnits, -sign * ps4gnm::kDecalBiasDefaultSlope, &cov, &frames);
        printf("the same bias away from the camera: %u fail\n", wrong);
        Check(wrong > plain, "the wrong sign makes more fail");
    }
    printf("PASS: decal_bias\n");
    return 0;
}
