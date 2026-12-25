// SPDX-License-Identifier: GPL-2.0-or-later
//
// PS4_GNM_RES_TRIM on the Metal 4 backend (ps4_gnm_restrim.h), with PS4_GNM_RESIDENCY_CHECK=1 on: every bind,
// use, draw, copy and attachment is checked against the residency sets after the trim's touch.
// Synthetic: buffers src, other, dst (Guest set), a pinned buffer and a texture (Texture set). Frame 1 copies
// src + 1 into dst. Later frames bind only dst at slot 1 while table slot 0 still holds src: src counts as used
// (TouchSlots) and stays resident. Then other replaces src in slot 0; after the idle frames src leaves its set
// (IsResident false, the sets' allocated size drops), the pinned buffer does not (never used, Pin), dst does not
// (used every frame). The CPU then rewrites src (its memory is still there) and a frame binds it again: the bind
// puts it back before the commit, the GPU reads the new values, 0 residency asserts, 0 failed command buffers.
// The texture: bound once, idle, trimmed, sampled again through a view (its root goes back), value right.
// Exit 77: no Metal 4 device.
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
kernel void cp(device const uint* src [[buffer(0)]], device uint* dst [[buffer(1)]], uint i [[thread_position_in_grid]]) {
    dst[i] = src[i] + 1u;
}
kernel void inc(device uint* dst [[buffer(1)]], uint i [[thread_position_in_grid]]) { dst[i] += 0u; }
kernel void rd(texture2d<float, access::read> t [[texture(0)]], device uint* dst [[buffer(1)]],
               uint i [[thread_position_in_grid]]) {
    dst[i] = pack_float_to_unorm4x8(t.read(uint2(i % 16u, i / 16u)));
}
)MSL";

static std::atomic<int> g_failed{0}, g_done{0};
static void Done(void*, const GnmCompletion& c) {
    if (c.failed) g_failed++;
    g_done++;
}

int main() {
    setenv("PS4_GNM_RES_TRIM", "4", 1);
    setenv("PS4_GNM_RESIDENCY_CHECK", "1", 1);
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
        id<MTLComputePipelineState> cp = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"cp"] error:&err];
        id<MTLComputePipelineState> inc = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"inc"] error:&err];
        id<MTLComputePipelineState> rd = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"rd"] error:&err];
        CHECK(cp && inc && rd);
        const uint32_t n = 256;
        auto newbuf = [&](uint32_t mul) {
            id<MTLBuffer> b = [dev newBufferWithLength:(1u << 20) options:MTLResourceStorageModeShared];
            uint32_t* p = (uint32_t*)b.contents;
            for (uint32_t i = 0; i < n; ++i) p[i] = i * mul;
            be->MakeResident(b, GnmResidencyClass::Guest);
            return b;
        };
        id<MTLBuffer> src = newbuf(3), other = newbuf(7), dst = newbuf(0), pin = newbuf(0);
        be->PinResident(pin);
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                      width:16 height:16 mipmapped:NO];
        td.storageMode = MTLStorageModeShared;
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
        id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
        {
            uint32_t px[256];
            for (uint32_t& p : px) p = 0x10203040u;
            [tex replaceRegion:MTLRegionMake2D(0, 0, 16, 16) mipmapLevel:0 withBytes:px bytesPerRow:64];
        }
        be->MakeResident(tex, GnmResidencyClass::Texture);
        uint64_t seq = 0;
        const uint32_t* out = (const uint32_t*)dst.contents;
        // one frame: a part, one compute encoder, `body`, commit, wait, frame end
        auto frame = [&](auto body) {
            be->BeginCmd(GnmCmdTarget::Main, @"frame", false);
            be->BeginCompute(false);
            body();
            be->EndEncoder();
            be->Commit(++seq, Done, nullptr);
            CHECK(be->WaitForRoom(seq, 1, 10000));
            CHECK(be->CompletedSeq() >= seq);
            be->NoteFrameEnd();
        };
        auto copy_from = [&](id<MTLBuffer> from) {
            be->SetComputePipeline(cp);
            be->BindBuffer(GnmStage::Compute, 0, from, 0);
            be->BindBuffer(GnmStage::Compute, 1, dst, 0);
            be->DispatchThreads(MTLSizeMake(n, 1, 1), MTLSizeMake(64, 1, 1));
        };
        auto dst_only = [&] {
            be->SetComputePipeline(inc);
            be->BindBuffer(GnmStage::Compute, 1, dst, 0);
            be->DispatchThreads(MTLSizeMake(n, 1, 1), MTLSizeMake(64, 1, 1));
        };
        frame([&] { copy_from(src); });
        CHECK(out[10] == 31);
        const uint64_t full = be->Stats().resident_bytes;
        // src stays in table slot 0: counted as used by every part (TouchSlots), never trimmed
        for (int i = 0; i < 16; ++i) frame(dst_only);
        CHECK(be->IsResident(src) && be->IsResident(dst) && be->IsResident(pin));
        CHECK(!be->IsResident(tex)); // never bound since its creation: trimmed
        // other replaces src in slot 0: src idle from here
        frame([&] { copy_from(other); });
        CHECK(out[10] == 71);
        for (int i = 0; i < 16; ++i) frame(dst_only);
        CHECK(!be->IsResident(src));                                        // trimmed
        CHECK(be->IsResident(dst) && be->IsResident(pin) && be->IsResident(other)); // used / pinned / in slot 0
        CHECK(be->Stats().resident_bytes < full);
        // its memory is intact and the CPU may write it; the next bind puts it back before the commit
        for (uint32_t i = 0; i < n; ++i) ((uint32_t*)src.contents)[i] = i * 5;
        frame([&] { copy_from(src); });
        CHECK(out[10] == 51 && out[255] == 255 * 5 + 1);
        CHECK(be->IsResident(src));
        // the trimmed texture, sampled through a view: its root goes back
        id<MTLTexture> view = [tex newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm];
        frame([&] {
            be->SetComputePipeline(rd);
            be->BindTexture(GnmStage::Compute, 0, view);
            be->BindBuffer(GnmStage::Compute, 1, dst, 0);
            be->DispatchThreads(MTLSizeMake(n, 1, 1), MTLSizeMake(64, 1, 1));
        });
        CHECK(out[3] == 0x10203040u && be->IsResident(tex));
        const GnmBackendStats s = be->Stats();
        if (s.residency_asserts) fprintf(stderr, "residency asserts: %llu\n", (unsigned long long)s.residency_asserts);
        CHECK(s.residency_asserts == 0);
        const int frames = (int)seq;
        for (int i = 0; i < 1000 && g_done.load() < frames; ++i) usleep(1000);
        if (g_failed.load() || g_done.load() != frames) fprintf(stderr, "completions %d, failed %d\n", g_done.load(), g_failed.load());
        CHECK(g_failed.load() == 0 && g_done.load() == frames);
    }
    printf("restrim_backend: ok\n");
    return 0;
}
