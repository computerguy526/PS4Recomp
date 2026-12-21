// GPU test of PS4_GNM_LEAN_BARRIERS (ps4_gnm_lean_barriers.h): a wave64-style kernel (64 threads = two SIMD
// groups exchanging through threadgroup memory behind barriers, reads only, one texture write at the end) passes
// the rule; its lean text compiles and writes the same texels, bit for bit, as the original. Synthetic; run by
// tools/lean_barriers_gpu.sh.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "ps4_gnm_lean_barriers.h"

static const char* kSource = R"(#include <metal_stdlib>
using namespace metal;

kernel void main0(const device uint* in [[buffer(0)]], texture2d<float, access::write> out [[texture(0)]],
                  uint3 gid [[threadgroup_position_in_grid]], uint li [[thread_index_in_threadgroup]])
{
    threadgroup uint lds[66];
    uint v = in[gid.x * 64u + li];
    lds[li] = v;
    threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup | mem_flags::mem_texture);
    uint w = lds[63u - li];
    threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup | mem_flags::mem_texture);
    if (li < 2u)
    {
        lds[64u + li] = uint(simd_any(w > 1000u));
    }
    threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup | mem_flags::mem_texture);
    uint any64 = lds[64u] | lds[65u];
    uint acc = 0u;
    for (;;)
    {
        acc += w ^ (acc << 1u);
        lds[li] = acc;
        threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup | mem_flags::mem_texture);
        acc += lds[(li + 7u) & 63u];
        threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup | mem_flags::mem_texture);
        if ((acc & 3u) == 0u || acc > 4000000000u)
        {
            break;
        }
        if (++w > v + 6u)
        {
            break;
        }
    }
    out.write(float4(float(acc & 0xffffu), float(w), float(any64), float(v)), uint2(li, gid.x));
}
)";

static std::vector<float> Run(id<MTLDevice> dev, id<MTLCommandQueue> q, const std::string& src, id<MTLBuffer> in, uint32_t groups) {
    NSError* err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:@(src.c_str()) options:nil error:&err];
    if (!lib) {
        fprintf(stderr, "compile: %s\n", err.localizedDescription.UTF8String);
        assert(false);
    }
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"main0"] error:&err];
    assert(pso);
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                  width:64
                                                                                 height:groups
                                                                              mipmapped:NO];
    td.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
    td.storageMode = MTLStorageModeShared;
    id<MTLTexture> t = [dev newTextureWithDescriptor:td];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
    [e setComputePipelineState:pso];
    [e setBuffer:in offset:0 atIndex:0];
    [e setTexture:t atIndex:0];
    [e dispatchThreadgroups:MTLSizeMake(groups, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    std::vector<float> px(64 * groups * 4);
    [t getBytes:px.data() bytesPerRow:64 * 16 fromRegion:MTLRegionMake2D(0, 0, 64, groups) mipmapLevel:0];
    return px;
}

int main() {
    @autoreleasepool {
        std::string why;
        assert(ps4gnm::LeanBarriersCheck(kSource, &why));
        uint32_t n = 0;
        const std::string lean = ps4gnm::LeanBarriers(kSource, &n);
        assert(n == 5);
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) {
            printf("lean_barriers: no Metal device, skipped\n");
            return 0;
        }
        id<MTLCommandQueue> q = [dev newCommandQueue];
        const uint32_t groups = 512;
        std::vector<uint32_t> data(64 * groups);
        uint32_t x = 12345u;
        for (uint32_t& d : data) d = (x = x * 1664525u + 1013904223u) >> 20;
        id<MTLBuffer> in = [dev newBufferWithBytes:data.data() length:data.size() * 4 options:MTLResourceStorageModeShared];
        const std::vector<float> a = Run(dev, q, kSource, in, groups);
        const std::vector<float> b = Run(dev, q, lean, in, groups);
        assert(a.size() == b.size());
        assert(memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
        printf("lean_barriers: OK (%u barriers lean, %u texels equal)\n", n, 64 * groups);
    }
    return 0;
}
