// SPDX-License-Identifier: GPL-2.0-or-later
// ps4_gnm_hazard_pool.h (PS4_GNM_HAZARD_POOL and its check): one-group dispatches writing disjoint slices of one
// buffer in a concurrent compute encoder without barriers give the same bytes as with a barrier after each; the
// check's kernels (kCheckSource: two runs from sentinel 1 and 2, merge into a window) call such writers order-free,
// flag writers of the same bytes with different values, count equal ones, and give the game its own result back.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "ps4_gnm_hazard_pool.h"

namespace hp = ps4gnm_hazard_pool;

static int g_fails = 0;
static void Check(bool ok, const char* what) {
    if (!ok) {
        fprintf(stderr, "[FAIL] %s\n", what);
        ++g_fails;
    }
}

// The writer: one group of 64 threads; dispatch d writes words [first + d * step, + 64) with value(d, i), and leaves a
// gap (words it does not write) when gap is set: every 4th word.
static const char* kWriter = R"(#include <metal_stdlib>
using namespace metal;
struct P { uint first, step, salt, gap; };
kernel void writer(device uint* pool [[buffer(0)]], constant P& p [[buffer(1)]], constant uint& d [[buffer(2)]],
                   uint i [[thread_position_in_grid]]) {
    if (p.gap != 0u && (i & 3u) == 3u) return;
    uint v = (d + 1u) * 0x9e3779b9u ^ (i * 0x85ebca6bu) ^ p.salt;
    // a little work so that concurrent groups overlap in time
    for (uint k = 0; k < 64u; ++k) v = v * 1664525u + 1013904223u;
    pool[p.first + d * p.step + i] = v | 1u;
}
)";

struct Gpu {
    id<MTLDevice> dev;
    id<MTLCommandQueue> q;
    id<MTLComputePipelineState> writer, copy, fill, merge;
};

struct WP {
    uint32_t first, step, salt, gap;
};

static void Writer(Gpu& g, id<MTLComputeCommandEncoder> e, id<MTLBuffer> pool, const WP& p, uint32_t d) {
    [e setComputePipelineState:g.writer];
    [e setBuffer:pool offset:0 atIndex:0];
    [e setBytes:&p length:sizeof(p) atIndex:1];
    [e setBytes:&d length:sizeof(d) atIndex:2];
    [e dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
}
static void Copy(Gpu& g, id<MTLComputeCommandEncoder> e, id<MTLBuffer> src, id<MTLBuffer> dst, uint32_t n) {
    [e setComputePipelineState:g.copy];
    [e setBuffer:src offset:0 atIndex:0];
    [e setBuffer:dst offset:0 atIndex:1];
    [e setBytes:&n length:4 atIndex:2];
    [e dispatchThreads:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
}
static void Fill(Gpu& g, id<MTLComputeCommandEncoder> e, id<MTLBuffer> dst, uint32_t n, uint8_t v) {
    const uint32_t p[2] = {n, v};
    [e setComputePipelineState:g.fill];
    [e setBuffer:dst offset:0 atIndex:0];
    [e setBytes:p length:sizeof(p) atIndex:1];
    [e dispatchThreads:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
}
static void Bar(id<MTLComputeCommandEncoder> e) { [e memoryBarrierWithScope:MTLBarrierScopeBuffers]; }

static id<MTLBuffer> Buf(Gpu& g, size_t n) { return [g.dev newBufferWithLength:n options:MTLResourceStorageModeShared]; }

// The dispatches of one encoder, with or without a barrier after each.
static std::vector<uint32_t> RunPool(Gpu& g, const WP& p, uint32_t n, size_t words, bool barriers) {
    id<MTLBuffer> pool = Buf(g, words * 4);
    memset(pool.contents, 0x11, words * 4);
    id<MTLCommandBuffer> cb = [g.q commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent];
    for (uint32_t d = 0; d < n; ++d) {
        Writer(g, e, pool, p, d);
        if (barriers) Bar(e);
    }
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const uint32_t* w = (const uint32_t*)pool.contents;
    return std::vector<uint32_t>(w, w + words);
}

// The check as PoolCheckBefore/After run it for each dispatch of a window, on one pool buffer. Returns the result block
// and the pool's bytes after the window.
static std::vector<uint32_t> CheckWindow(Gpu& g, const WP& p, uint32_t n, size_t words, std::vector<uint32_t>* final_words) {
    const uint32_t bytes = (uint32_t)(words * 4);
    id<MTLBuffer> pool = Buf(g, bytes), start = Buf(g, bytes), run1 = Buf(g, bytes), val = Buf(g, bytes), mark = Buf(g, bytes),
                  res = Buf(g, 64);
    memset(pool.contents, 0x11, bytes);
    memset(res.contents, 0, 64);
    id<MTLCommandBuffer> cb = [g.q commandBuffer];
    id<MTLComputeCommandEncoder> e = [cb computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent];
    Fill(g, e, mark, bytes, 0);
    Bar(e);
    for (uint32_t d = 0; d < n; ++d) {
        Copy(g, e, pool, start, bytes); // before: save, sentinel 1
        Bar(e);
        Fill(g, e, pool, bytes, hp::kSent1);
        Bar(e);
        Writer(g, e, pool, p, d); // run 1
        Bar(e);
        Copy(g, e, pool, run1, bytes); // after: copy run 1, sentinel 2, run 2, merge
        Bar(e);
        Fill(g, e, pool, bytes, hp::kSent2);
        Bar(e);
        Writer(g, e, pool, p, d);
        Bar(e);
        const uint32_t mp[4] = {bytes, 0, 1, 0};
        [e setComputePipelineState:g.merge];
        [e setBuffer:pool offset:0 atIndex:0];
        [e setBuffer:run1 offset:0 atIndex:1];
        [e setBuffer:start offset:0 atIndex:2];
        [e setBuffer:val offset:0 atIndex:3];
        [e setBuffer:mark offset:0 atIndex:4];
        [e setBuffer:res offset:0 atIndex:5];
        [e setBytes:mp length:sizeof(mp) atIndex:6];
        [e dispatchThreads:MTLSizeMake(bytes, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
        Bar(e);
    }
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const uint32_t* w = (const uint32_t*)pool.contents;
    final_words->assign(w, w + words);
    const uint32_t* r = (const uint32_t*)res.contents;
    return std::vector<uint32_t>(r, r + hp::kResUints);
}

int main() {
    @autoreleasepool {
        Gpu g;
        g.dev = MTLCreateSystemDefaultDevice();
        if (!g.dev) {
            fprintf(stderr, "no Metal device\n");
            return 77;
        }
        g.q = [g.dev newCommandQueue];
        NSError* err = nil;
        id<MTLLibrary> lw = [g.dev newLibraryWithSource:@(kWriter) options:nil error:&err];
        id<MTLLibrary> lc = [g.dev newLibraryWithSource:@(hp::kCheckSource) options:nil error:&err];
        if (!lw || !lc) {
            fprintf(stderr, "[FAIL] kernels did not compile: %s\n", err.localizedDescription.UTF8String);
            return 1;
        }
        g.writer = [g.dev newComputePipelineStateWithFunction:[lw newFunctionWithName:@"writer"] error:&err];
        g.copy = [g.dev newComputePipelineStateWithFunction:[lc newFunctionWithName:@"hp_copy"] error:&err];
        g.fill = [g.dev newComputePipelineStateWithFunction:[lc newFunctionWithName:@"hp_fill"] error:&err];
        g.merge = [g.dev newComputePipelineStateWithFunction:[lc newFunctionWithName:@"hp_merge"] error:&err];
        if (!g.writer || !g.copy || !g.fill || !g.merge) {
            fprintf(stderr, "[FAIL] pipelines\n");
            return 1;
        }
        const uint32_t n = 48;
        const size_t words = 16 + n * 64 + 16;

        // 1. disjoint slices: no barrier = barriers, 20 times over (the culling pool under a row)
        const WP disjoint{16, 64, 0x1234, 0};
        const std::vector<uint32_t> ref = RunPool(g, disjoint, n, words, true);
        bool same = true;
        for (int k = 0; k < 20; ++k) same &= RunPool(g, disjoint, n, words, false) == ref;
        Check(same, "disjoint writers without barriers give the barriered result");

        // 2. the check on them: order-free, every written byte counted once, the result is the game's
        std::vector<uint32_t> fin;
        std::vector<uint32_t> r = CheckWindow(g, disjoint, n, words, &fin);
        Check(r[hp::kResDifferent] == 0 && r[hp::kResEqual] == 0, "check: disjoint writers order-free");
        Check(r[hp::kResWritten] == n * 64 * 4, "check: every written byte counted");
        Check(r[hp::kResUnstable] == 0, "check: deterministic writer stable");
        Check(fin == ref, "check: the pool after the check = the barriered result (unwritten bytes restored)");

        // 3. with gaps (each writes 3 of 4 words): unwritten words keep their earlier bytes
        const WP gaps{16, 64, 0x55, 1};
        const std::vector<uint32_t> ref_gaps = RunPool(g, gaps, n, words, true);
        r = CheckWindow(g, gaps, n, words, &fin);
        Check(r[hp::kResDifferent] == 0 && r[hp::kResWritten] == n * 48 * 4, "check: gaps, order-free, written bytes");
        Check(fin == ref_gaps && fin[16 + 3] == 0x11111111u, "check: gaps restored");

        // 4. overlapping writers (each slice half over the next) with different values: flagged
        const WP overlap{16, 32, 0x99, 0};
        r = CheckWindow(g, overlap, n, words, &fin);
        Check(r[hp::kResDifferent] > 0 && r[hp::kResFirstSet] == 1, "check: overlapping writers flagged as different");
        Check(r[hp::kResFirst] >= 16 * 4 + 32 * 4 && r[hp::kResFirst] < 16 * 4 + 64 * 4, "check: first different byte in the first overlap");
        const std::vector<uint32_t> ref_overlap = RunPool(g, overlap, n, words, true);
        Check(fin == ref_overlap, "check: overlapping writers, the pool = the in-order result");

        // 5. every dispatch writes the same words with the same values (step 0, same d-independent salt is not enough:
        //    the value depends on d, so use n = 1 run twice as two dispatches of one kernel with d fixed) -> equal
        {
            const uint32_t bytes = 64 * 4;
            id<MTLBuffer> pool = Buf(g, bytes), start = Buf(g, bytes), run1 = Buf(g, bytes), val = Buf(g, bytes),
                          mark = Buf(g, bytes), res = Buf(g, 64);
            memset(pool.contents, 0, bytes);
            memset(res.contents, 0, 64);
            id<MTLCommandBuffer> cb = [g.q commandBuffer];
            id<MTLComputeCommandEncoder> e = [cb computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent];
            Fill(g, e, mark, bytes, 0);
            Bar(e);
            const WP same_words{0, 0, 7, 0};
            for (int k = 0; k < 2; ++k) {
                Copy(g, e, pool, start, bytes);
                Bar(e);
                Fill(g, e, pool, bytes, hp::kSent1);
                Bar(e);
                Writer(g, e, pool, same_words, 5);
                Bar(e);
                Copy(g, e, pool, run1, bytes);
                Bar(e);
                Fill(g, e, pool, bytes, hp::kSent2);
                Bar(e);
                Writer(g, e, pool, same_words, 5);
                Bar(e);
                const uint32_t mp[4] = {bytes, 0, 1, 0};
                [e setComputePipelineState:g.merge];
                [e setBuffer:pool offset:0 atIndex:0];
                [e setBuffer:run1 offset:0 atIndex:1];
                [e setBuffer:start offset:0 atIndex:2];
                [e setBuffer:val offset:0 atIndex:3];
                [e setBuffer:mark offset:0 atIndex:4];
                [e setBuffer:res offset:0 atIndex:5];
                [e setBytes:mp length:sizeof(mp) atIndex:6];
                [e dispatchThreads:MTLSizeMake(bytes, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
                Bar(e);
            }
            [e endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            const uint32_t* rr = (const uint32_t*)res.contents;
            Check(rr[hp::kResDifferent] == 0 && rr[hp::kResEqual] == bytes, "check: same bytes, same values = overlapping equal");
        }

        // 6. run 1 alone (the second bind failed): written bytes from run 1, the rest restored
        {
            const uint32_t bytes = 128 * 4;
            id<MTLBuffer> pool = Buf(g, bytes), start = Buf(g, bytes), run1 = Buf(g, bytes);
            memset(pool.contents, 0x22, bytes);
            id<MTLCommandBuffer> cb = [g.q commandBuffer];
            id<MTLComputeCommandEncoder> e = [cb computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent];
            Copy(g, e, pool, start, bytes);
            Bar(e);
            Fill(g, e, pool, bytes, hp::kSent1);
            Bar(e);
            Writer(g, e, pool, WP{0, 64, 3, 1}, 0);
            Bar(e);
            Copy(g, e, pool, run1, bytes);
            Bar(e);
            Fill(g, e, pool, bytes, hp::kSent2);
            Bar(e);
            const uint32_t mp[4] = {bytes, 0, 0, 1};
            [e setComputePipelineState:g.merge];
            [e setBuffer:pool offset:0 atIndex:0];
            [e setBuffer:run1 offset:0 atIndex:1];
            [e setBuffer:start offset:0 atIndex:2];
            [e setBuffer:run1 offset:0 atIndex:3];
            [e setBuffer:run1 offset:0 atIndex:4];
            [e setBuffer:start offset:0 atIndex:5];
            [e setBytes:mp length:sizeof(mp) atIndex:6];
            [e dispatchThreads:MTLSizeMake(bytes, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
            [e endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            const uint32_t* w = (const uint32_t*)pool.contents;
            Check(w[0] != 0x22222222u && w[3] == 0x22222222u && w[64] == 0x22222222u && w[127] == 0x22222222u,
                  "check: run 1 alone keeps its writes, restores the rest");
        }

        if (g_fails) {
            fprintf(stderr, "[hazard-pool] %d failed\n", g_fails);
            return 1;
        }
        printf("[hazard-pool] all passed\n");
        return 0;
    }
}
