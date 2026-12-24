// SPDX-License-Identifier: GPL-2.0-or-later
// ps4_gnm_cs_threads.h (PS4_GNM_CS_THREADS): the rule, the GPU-family gate, the threads a kernel's pipeline is built
// for, the archive hash that takes them, and a register-heavy synthetic kernel whose results are bit-equal when its
// pipeline is built for 64 or 1024 threads per threadgroup (the dispatch uses 64 either way).
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "ps4_gnm_cs_threads.h"
#include "ps4_gnm_pipeline_state.h"

namespace ct = ps4gnm_cs_threads;
namespace st = ps4gnm_pipeline_state;

static int g_fails = 0;
static void Check(bool ok, const char* what) {
    if (!ok) {
        fprintf(stderr, "[FAIL] %s\n", what);
        ++g_fails;
    }
}

static void TestRule() {
    ct::Rule r;
    Check(ct::ParseRule(nullptr, &r) && r.Empty(), "no rule");
    Check(ct::ParseRule("", &r) && r.Empty(), "empty rule");
    Check(ct::ParseRule("512", &r) && r.all == 512 && r.kernels.empty(), "every kernel");
    Check(ct::ParseRule("0d9b9b0df84cd0ba:768", &r) && r.all == 0 && r.kernels.size() == 1 &&
              r.kernels[0].first == 0x0d9b9b0df84cd0baull && r.kernels[0].second == 768,
          "one kernel");
    Check(ct::ParseRule("1024,ab:512,cd:256", &r) && r.all == 1024 && r.kernels.size() == 2 && r.kernels[1].first == 0xcd &&
              r.kernels[1].second == 256,
          "both forms");
    for (const char* bad : {"0", "1025", "x", "512,", ",512", "ab:", "ab:0", "ab:2000", "zz:512", "11112222333344445:64",
                            "512:", "ab:512x", "-5"}) {
        r.all = 7;
        Check(!ct::ParseRule(bad, &r) && r.Empty(), bad);
    }
}

static void TestGate() {
    ct::Gpu g;
    Check(ct::ParseGpu(nullptr, &g) && g == ct::Gpu::kAuto, "default auto");
    Check(ct::ParseGpu("all", &g) && g == ct::Gpu::kAll && ct::ParseGpu("off", &g) && g == ct::Gpu::kOff, "all / off");
    Check(!ct::ParseGpu("m2", &g), "unknown gate");
    // M1 (Apple7), M2 (Apple8: Apple7 too, not Apple9) yes; M3+ (Apple9) no; a non-Apple GPU no
    Check(ct::GpuWants(ct::Gpu::kAuto, true, false), "auto: M1/M2");
    Check(!ct::GpuWants(ct::Gpu::kAuto, true, true), "auto: M3 and later (Dynamic Caching)");
    Check(!ct::GpuWants(ct::Gpu::kAuto, false, false), "auto: not an Apple GPU");
    Check(ct::GpuWants(ct::Gpu::kAll, true, true) && !ct::GpuWants(ct::Gpu::kOff, true, false), "all / off override");
}

static void TestThreads() {
    ct::Rule r;
    ct::ParseRule("512,0d9b9b0df84cd0ba:1024,77:32", &r);
    Check(ct::Threads(r, false, 0x0d9b9b0df84cd0baull, 64) == 64, "inactive: the workgroup");
    Check(ct::Threads(r, true, 0x0d9b9b0df84cd0baull, 64) == 1024, "the kernel's own entry wins");
    Check(ct::Threads(r, true, 0x1234, 64) == 512, "every kernel");
    Check(ct::Threads(r, true, 0x1234, 768) == 768, "never below the workgroup");
    Check(ct::Threads(r, true, 0x77, 64) == 64, "an entry below the workgroup leaves it");
    Check(ct::Threads(r, true, 0x1234, 0) == 0 && ct::Threads(r, true, 0x1234, 2048) == 2048, "no or invalid workgroup");
    ct::Rule none;
    Check(ct::Threads(none, true, 0x1234, 64) == 64, "no rule");
}

static void TestHash() {
    const uint64_t msl = 0x0d9b9b0df84cd0baull, k[2] = {msl, 64};
    Check(st::ComputeArchiveHash(msl, 64, 64) == st::StableHash(k, sizeof(k)), "unhinted: the key's hash (old archives)");
    Check(st::ComputeArchiveHash(msl, 64, 512) != st::StableHash(k, sizeof(k)), "hinted: another hash");
    Check(st::ComputeArchiveHash(msl, 64, 512) != st::ComputeArchiveHash(msl, 64, 1024), "per hint");
    Check(st::ComputeArchiveHash(msl, 64, 512) != st::ComputeArchiveHash(msl, 128, 512), "per workgroup");
    // the process configuration decides ArchiveHash of compute keys; render keys never change
    const char render[24] = "a render pipeline key..";
    Check(!ct::Configure("512", "off", true, false, "test"), "gate off: inactive");
    Check(st::ArchiveHash(k, sizeof(k)) == st::StableHash(k, sizeof(k)), "inactive: the key's hash");
    Check(ct::Configure("512", "auto", true, false, "test M2"), "M2: active");
    Check(ct::Threads(msl, 64) == 512 && st::ArchiveHash(k, sizeof(k)) == st::ComputeArchiveHash(msl, 64, 512), "active: hinted hash");
    Check(st::ArchiveHash(render, sizeof(render)) == st::StableHash(render, sizeof(render)), "render keys unchanged");
    Check(!ct::Configure("512", "auto", true, true, "test M4"), "M3+: inactive");
    Check(st::ArchiveHash(k, sizeof(k)) == st::StableHash(k, sizeof(k)), "M3+: the key's hash");
    Check(!ct::Configure("bogus", "all", true, false, "test"), "a bad rule is ignored");
    Check(!ct::Configure(nullptr, nullptr, true, false, "test"), "no rule");
}

// A kernel with many live values (a 48-entry array indexed by data, long dependent chains): the compiler spends
// registers freely at 64 threads per group and must fit 1024 threads with fewer.
static const char* kHeavy = R"(#include <metal_stdlib>
using namespace metal;
kernel void main0(device const float4* in [[buffer(0)]], device float4* out [[buffer(1)]],
                  device const uint* idx [[buffer(2)]], uint i [[thread_position_in_grid]]) {
    float4 v[48];
    float4 a = in[i];
    for (uint k = 0; k < 48; ++k) {
        a = fma(a, float4(1.0001f, 0.9997f, 1.0003f, 0.9999f), in[(i * 7u + k) & 1023u]);
        v[k] = a * float(k + 1) + sin(a.wzyx);
    }
    float4 acc = 0.0f;
    for (uint k = 0; k < 48; ++k) acc += v[(idx[(i + k) & 1023u] + k) % 48u] * v[k].yzwx;
    for (uint k = 0; k < 48; k += 2) acc = fma(acc, v[k], v[k + 1]) * 0.5f;
    out[i] = acc;
}
)";

static void TestBitEqual() {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev) {
        printf("cs_threads: no Metal device, GPU part skipped\n");
        return;
    }
    NSError* e = nil;
    MTLCompileOptions* o = [MTLCompileOptions new];
    id<MTLLibrary> lib = [dev newLibraryWithSource:@(kHeavy) options:o error:&e];
    Check(lib != nil, "heavy kernel compiles");
    if (!lib) {
        fprintf(stderr, "%s\n", e.localizedDescription.UTF8String);
        return;
    }
    id<MTLFunction> fn = [lib newFunctionWithName:@"main0"];
    constexpr uint32_t kN = 1024 * 64;
    std::vector<float> in(kN * 4);
    std::vector<uint32_t> idx(1024);
    uint32_t s = 12345;
    for (float& f : in) {
        s = s * 1664525u + 1013904223u;
        f = (float)(s >> 8) / 16777216.0f - 0.5f;
    }
    for (uint32_t& x : idx) {
        s = s * 1664525u + 1013904223u;
        x = s >> 16;
    }
    id<MTLBuffer> bin = [dev newBufferWithBytes:in.data() length:in.size() * 4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> bidx = [dev newBufferWithBytes:idx.data() length:idx.size() * 4 options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> q = [dev newCommandQueue];
    std::vector<float> res[2];
    NSUInteger max_threads[2] = {};
    const NSUInteger hints[2] = {64, 1024};
    for (int h = 0; h < 2; ++h) {
        MTLComputePipelineDescriptor* d = [MTLComputePipelineDescriptor new];
        d.computeFunction = fn;
        d.maxTotalThreadsPerThreadgroup = hints[h];
        id<MTLComputePipelineState> p = [dev newComputePipelineStateWithDescriptor:d options:MTLPipelineOptionNone
                                                                        reflection:nil error:&e];
        Check(p != nil, "pipeline");
        if (!p) return;
        max_threads[h] = p.maxTotalThreadsPerThreadgroup;
        id<MTLBuffer> bout = [dev newBufferWithLength:kN * 16 options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:p];
        [enc setBuffer:bin offset:0 atIndex:0];
        [enc setBuffer:bout offset:0 atIndex:1];
        [enc setBuffer:bidx offset:0 atIndex:2];
        [enc dispatchThreads:MTLSizeMake(kN, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        Check(cb.status == MTLCommandBufferStatusCompleted, "dispatch completed");
        res[h].assign((const float*)bout.contents, (const float*)bout.contents + kN * 4);
    }
    Check(max_threads[0] >= 64 && max_threads[1] > 64, "each pipeline fits its threads");
    Check(memcmp(res[0].data(), res[1].data(), res[0].size() * 4) == 0, "bit-equal results at 64 and 1024 threads");
    printf("cs_threads: %s: heavy kernel max threads %lu (hint 64) / %lu (hint 1024), results bit-equal\n",
           dev.name.UTF8String, (unsigned long)max_threads[0], (unsigned long)max_threads[1]);
}

int main() {
    @autoreleasepool {
        TestRule();
        TestGate();
        TestThreads();
        TestHash();
        TestBitEqual();
    }
    if (g_fails) return 1;
    printf("cs_threads: PASS\n");
    return 0;
}
