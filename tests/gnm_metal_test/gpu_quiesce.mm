// SPDX-License-Identifier: GPL-2.0-or-later
//
// Exit with work on the GPU (box8panic: a kernel panic while ps4_app exited with command buffers in flight and
// its replay thread still committing). GnmQuiesce (ps4_gnm_backend.h): once it is set, the Metal 4 backend
// commits nothing more (directly or through the replay thread), and WaitGpuIdle returns once the feedback of
// every command buffer committed before has run. Exit 77: no Metal 4 device.
#import <Metal/Metal.h>

#include <stdio.h>
#include <stdlib.h>

#include <atomic>
#include <memory>
#include <string>

#include "ps4_gnm_backend_metal4.h"
#include "ps4_gnm_backend_replay.h"

using namespace ps4gnm;

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

static const char* const kShader = R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void spin(device uint* dst [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    uint x = dst[i];
    for (uint k = 0; k < 20000u; ++k) x = x * 1664525u + 1013904223u;
    dst[i] = x;
}
)MSL";

static std::atomic<uint64_t> g_done{0};
static void Done(void*, const GnmCompletion& c) { g_done.store(c.seq); }
static thread_local bool t_holds = false;

static void Run(id<MTLDevice> dev, id<MTLComputePipelineState> pso, bool replay) {
    GnmQuiesce().store(false);
    g_done = 0;
    std::unique_ptr<GnmBackend> be = MakeMetal4Backend();
    ReplayBackend* rb = nullptr;
    if (replay) be.reset(rb = new ReplayBackend(std::move(be), [] { return t_holds; }, 12));
    std::string why;
    CHECK(be->Init(dev, &why));
    t_holds = true;
    id<MTLBuffer> buf = [dev newBufferWithLength:1 << 20 options:MTLResourceStorageModeShared];
    be->MakeResident(buf, GnmResidencyClass::Guest);
    uint64_t seq = 0;
    auto work = [&] {
        be->BeginCmd(GnmCmdTarget::Main, @"spin", false);
        be->BeginCompute(true);
        be->SetComputePipeline(pso);
        be->BindBuffer(GnmStage::Compute, 0, buf, 0);
        be->DispatchThreads(MTLSizeMake(1 << 18, 1, 1), MTLSizeMake(256, 1, 1));
        be->EndEncoder();
        be->Commit(++seq, Done, nullptr);
    };
    for (int i = 0; i < 6; ++i) work();
    // replay: the commits reach the backend first (a commit still in the ring when the quiesce comes is dropped)
    if (rb) rb->DrainRing();
    const uint64_t commits_before = be->Stats().commits;
    GnmQuiesce().store(true);
    CHECK(be->WaitGpuIdle(10000));
    // everything committed before the quiesce has completed
    CHECK(be->CompletedSeq() >= 6 || g_done.load() == 6);
    // nothing more reaches the GPU
    work();
    work();
    if (rb) rb->DrainRing();
    CHECK(be->WaitGpuIdle(10000));
    CHECK(be->Stats().commits == commits_before);
    CHECK(be->Stats().dropped_commits >= 2);
    t_holds = false;
    be->Evict(buf, seq);
    be.reset(); // destruction after a quiesce must not wait for the dropped commits
    GnmQuiesce().store(false);
}

int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev || ![dev supportsFamily:MTLGPUFamilyMetal4]) {
            fprintf(stderr, "no Metal 4 device\n");
            return 77;
        }
        NSError* err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:@(kShader) options:nil error:&err];
        CHECK(lib);
        id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"spin"]
                                                                             error:&err];
        CHECK(pso);
        Run(dev, pso, false);
        Run(dev, pso, true);
    }
    printf("gpu_quiesce: ok\n");
    return 0;
}
