// SPDX-License-Identifier: GPL-2.0-or-later
//
// A texture whose gpuResourceID stays in a Metal 4 argument table slot must stay alive (Metal4Backend::HoldSlot).
// Synthetic: seq 1 binds texture A at compute slot 0, dispatches, and the renderer lets A go (the texture cache's
// eviction: Evict + its last reference dropped). Seq 2 dispatches the same kernel without binding slot 0 again, as a
// dispatch whose binds were skipped as already made does: the table still holds A's id. Before the fix A was freed
// once seq 2's commit applied its removal from the residency set (the last reference), while seq 2 read it
// through its id (a page fault on the GPU; here
// the weak reference shows it without faulting). Then B replaces A in the slot: A lives until seq 2 completed and is
// released after that (no leak). Exit 77: no Metal 4 device.
#import <Metal/Metal.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <memory>
#include <string>

#include "ps4_gnm_backend_metal4.h"

using namespace ps4gnm;

#define CHECK(c) \
    do { \
        if (!(c)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            exit(1); \
        } \
    } while (0)

static const char* const kSrc = R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void rd(texture2d<float, access::read> t [[texture(0)]], device uint* dst [[buffer(0)]],
               uint i [[thread_position_in_grid]]) {
    dst[i] = pack_float_to_unorm4x8(t.read(uint2(i % 16u, i / 16u)));
}
)MSL";

static std::atomic<int> g_failed{0}, g_done{0};
static void Done(void*, const GnmCompletion& c) {
    if (c.failed) g_failed++;
    g_done++;
}

static id<MTLTexture> NewTex(id<MTLDevice> dev, uint32_t fill) {
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:16 height:16 mipmapped:NO];
    td.storageMode = MTLStorageModeShared;
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> t = [dev newTextureWithDescriptor:td];
    uint32_t px[256];
    for (uint32_t& p : px) p = fill;
    [t replaceRegion:MTLRegionMake2D(0, 0, 16, 16) mipmapLevel:0 withBytes:px bytesPerRow:64];
    return t;
}

int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev || ![dev supportsFamily:MTLGPUFamilyMetal4]) {
            fprintf(stderr, "no Metal 4 device\n");
            return 77;
        }
        std::unique_ptr<GnmBackend> be = MakeMetal4Backend();
        std::string why;
        if (!be->Init(dev, &why)) {
            fprintf(stderr, "Metal 4 backend: %s\n", why.c_str());
            return 77;
        }
        NSError* err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:@(kSrc) options:nil error:&err];
        CHECK(lib);
        id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"rd"] error:&err];
        CHECK(pso);
        id<MTLBuffer> dst = [dev newBufferWithLength:256 * 4 options:MTLResourceStorageModeShared];
        be->MakeResident(dst, GnmResidencyClass::Guest);
        uint64_t seq = 0;
        auto dispatch = [&] {
            be->DispatchThreads(MTLSizeMake(256, 1, 1), MTLSizeMake(64, 1, 1));
        };
        auto commit_wait = [&] {
            be->EndEncoder();
            be->Commit(++seq, Done, nullptr);
            CHECK(be->WaitForRoom(seq, 1, 10000));
            CHECK(be->CompletedSeq() >= seq);
        };
        __weak id<MTLTexture> weak_a = nil;
        // seq 1: A bound, used, then evicted and dropped by its owner
        be->BeginCmd(GnmCmdTarget::Main, @"seq 1", false);
        be->BeginCompute(false);
        be->SetComputePipeline(pso);
        be->BindBuffer(GnmStage::Compute, 0, dst, 0);
        @autoreleasepool {
            id<MTLTexture> a = NewTex(dev, 0x11223344u);
            weak_a = a;
            be->MakeResident(a, GnmResidencyClass::Texture);
            be->BindTexture(GnmStage::Compute, 0, a);
            dispatch();
            be->Evict(a, seq + 1);
            a = nil;
        }
        commit_wait();
        CHECK(((const uint32_t*)dst.contents)[7] == 0x11223344u);
        // seq 2: the part of seq 1 is recycled here; slot 0 still holds A's id and is not bound again
        be->BeginCmd(GnmCmdTarget::Main, @"seq 2", false);
        @autoreleasepool {
            CHECK(weak_a != nil); // its residency set still holds it: the removal is applied at the next commit
        }
        be->BeginCompute(false);
        be->SetComputePipeline(pso);
        be->BindBuffer(GnmStage::Compute, 0, dst, 0);
        memset(dst.contents, 0, 256 * 4);
        dispatch(); // reads slot 0 = A
        // B replaces A in the slot (A stays for the dispatch above, kept by this part)
        @autoreleasepool {
            id<MTLTexture> b = NewTex(dev, 0x55667788u);
            be->MakeResident(b, GnmResidencyClass::Texture);
            be->BindTexture(GnmStage::Compute, 0, b);
        }
        be->EndEncoder();
        be->Commit(++seq, Done, nullptr); // applies A's removal from its residency set (the set lets it go)
        @autoreleasepool {
            CHECK(weak_a != nil); // fails before the fix: the GPU work of seq 2 reads A through its id
        }
        CHECK(be->WaitForRoom(seq, 1, 10000));
        CHECK(((const uint32_t*)dst.contents)[7] == 0x11223344u);
        // seq 3: seq 2's part recycled: A is released now (no slot holds it, no part keeps it). With frame batching
        // (PS4_GNM_RES_FRAME_COMMIT, default on) its removal waits for a frame end: the residency set holds it until the
        // first commit after one (released below, after seq 3's commit).
        const char* fc = getenv("PS4_GNM_RES_FRAME_COMMIT");
        const bool batched = !(fc && !strcmp(fc, "0"));
        be->NoteFrameEnd();
        be->BeginCmd(GnmCmdTarget::Main, @"seq 3", false);
        @autoreleasepool {
            CHECK(batched ? weak_a != nil : weak_a == nil);
        }
        be->BeginCompute(false);
        be->SetComputePipeline(pso);
        be->BindBuffer(GnmStage::Compute, 0, dst, 0);
        dispatch(); // slot 0 = B
        commit_wait();
        CHECK(((const uint32_t*)dst.contents)[7] == 0x55667788u);
        @autoreleasepool {
            CHECK(weak_a == nil); // released in either order: no leak
        }
        for (int i = 0; i < 1000 && g_done.load() < 3; ++i) usleep(1000); // completions run on Metal's queue
        if (g_failed.load() || g_done.load() != 3) fprintf(stderr, "completions %d, failed %d\n", g_done.load(), g_failed.load());
        CHECK(g_failed.load() == 0 && g_done.load() == 3);
    }
    printf("slot_lifetime: ok\n");
    return 0;
}
