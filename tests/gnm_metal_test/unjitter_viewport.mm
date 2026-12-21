// SPDX-License-Identifier: GPL-2.0-or-later
// PS4_GNM_UNJITTER (ps4_gnm_unjitter.h) on Metal: slats about one pixel apart (pitch 1.13 px, half covered), drawn by a
// vertex shader that adds a TAA-style projection jitter (clip.xy += j * clip.w, w = 40) for 8 phases of +-0.41 px.
// Plain, the coverage changes from phase to phase (the moire flicker). With the viewport moved back by the jitter
// (UnjitterViewport), every phase rasterises like the unjittered draw.
#include <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "ps4_gnm_unjitter.h"

static void Check(bool condition, const char* name) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", name);
        exit(1);
    }
}

constexpr uint32_t kSize = 96;

static std::vector<uint8_t> Draw(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLRenderPipelineState> pso, float jx, float jy,
                                 float unjitter) { // 0: plain, 1: viewport moved back by the jitter, -1: the wrong way
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
                                                                                  width:kSize height:kSize mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModeShared;
    id<MTLTexture> rt = [dev newTextureWithDescriptor:td];
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
    // the guest's viewport as the renderer builds it (GCN yscale < 0: positive Metal height)
    MTLViewport vp{0, 0, (double)kSize, (double)kSize, 0, 1};
    if (unjitter != 0) ps4gnm::UnjitterViewport(&vp.originX, &vp.originY, vp.width, vp.height, unjitter * jx, unjitter * jy);
    [re setViewport:vp];
    [re setRenderPipelineState:pso];
    const float j[2] = {jx, jy};
    [re setVertexBytes:j length:sizeof(j) atIndex:0];
    const uint32_t slats = 80;
    [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:slats * 2 * 6]; // horizontal and vertical slats
    [re endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    Check(cb.status == MTLCommandBufferStatusCompleted, "render completed");
    std::vector<uint8_t> px(kSize * kSize);
    [rt getBytes:px.data() bytesPerRow:kSize fromRegion:MTLRegionMake2D(0, 0, kSize, kSize) mipmapLevel:0];
    return px;
}

static uint32_t Differ(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    uint32_t n = 0;
    for (size_t i = 0; i < a.size(); ++i) n += a[i] != b[i];
    return n;
}

int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) {
            fprintf(stderr, "no Metal device\n");
            return 77;
        }
        NSError* error = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:@R"(
#include <metal_stdlib>
using namespace metal;
// slat s of 80: a bar 0.6 px thick every 1.13 px (in a 96-px target), horizontal for s < 80, vertical after;
// drawn at w = 40 with the jitter added in clip space like a jittered projection
vertex float4 vs(uint i [[vertex_id]], constant float2& j [[buffer(0)]]) {
    const uint s = i / 6, c = i % 6, k = s % 80;
    const float2 q[6] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(1, 0), float2(1, 1), float2(0, 1)};
    const float px = 2.0 / 96.0, a = (3.0 + k * 1.13) * px, b = a + 0.6 * px;
    float2 p = s < 80 ? float2(mix(-0.9, 0.9, q[c].x), mix(a, b, q[c].y) - 1.0) : float2(mix(a, b, q[c].x) - 1.0, mix(-0.9, 0.9, q[c].y));
    const float w = 40.0;
    return float4((p + j) * w, 0.5 * w, w);
}
fragment float4 fs() { return float4(1); }
)" options:nil error:&error];
        Check(lib != nil, "compile the regression shaders");
        MTLRenderPipelineDescriptor* pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [lib newFunctionWithName:@"vs"];
        pd.fragmentFunction = [lib newFunctionWithName:@"fs"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatR8Unorm;
        id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&error];
        Check(pso != nil, "render pipeline");
        id<MTLCommandQueue> q = [dev newCommandQueue];

        const std::vector<uint8_t> still = Draw(dev, q, pso, 0, 0, 0);
        uint32_t lit = 0;
        for (uint8_t v : still) lit += v != 0;
        Check(lit > kSize * kSize / 4 && lit < kSize * kSize * 9 / 10, "the slats cover part of the target");
        // 8 phases of a Halton(2,3) jitter, centred, +-0.41 px (NDC = px * 2 / size)
        const float hx[8] = {0.f, -0.25f, 0.25f, -0.375f, 0.125f, -0.125f, 0.375f, -0.4375f};
        const float hy[8] = {-0.1667f, 0.1667f, -0.3889f, -0.0556f, 0.2778f, -0.2778f, 0.0556f, 0.3889f};
        uint32_t plain_max = 0, fixed_max = 0;
        for (int p = 0; p < 8; ++p) {
            const float jx = hx[p] * 2.f / kSize, jy = hy[p] * 2.f / kSize;
            plain_max = std::max(plain_max, Differ(still, Draw(dev, q, pso, jx, jy, 0)));
            fixed_max = std::max(fixed_max, Differ(still, Draw(dev, q, pso, jx, jy, 1)));
        }
        printf("pixels that differ from the unjittered draw, worst phase: plain %u, unjittered %u (of %u)\n", plain_max,
               fixed_max, kSize * kSize);
        Check(plain_max > kSize * kSize / 20, "the plain jittered slats flicker");
        // rounding of the moved origin against the rasteriser's sub-pixel grid may flip a pixel at an exact boundary
        Check(fixed_max <= kSize * kSize / 500, "the unjittered draw rasterises like the still one in every phase");
        // the sign matters: moving the viewport the wrong way doubles the jitter
        uint32_t wrong = 0;
        for (int p = 1; p < 8; ++p) {
            const float jx = hx[p] * 2.f / kSize, jy = hy[p] * 2.f / kSize;
            wrong = std::max(wrong, Differ(still, Draw(dev, q, pso, jx, jy, -1)));
        }
        Check(wrong > kSize * kSize / 20, "a viewport moved the wrong way is caught");
        printf("unjitter_viewport: OK\n");
    }
    return 0;
}
