// SPDX-License-Identifier: GPL-2.0-or-later
// s_memtime without a shader clock (Metal has none). gcn_profile::memtime_ticks_per_read = n: an invocation's
// clock starts at 1 and each read returns n more, so a loop that waits for an amount of GPU time (as a title's
// single-thread "wait until t0 + d" kernel does) ends after d / n reads. 0: every read is 1 and the
// loop runs until the loop budget ends it. Run by TestGcnMemtimeClock (pkg/runtime).

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "gcn_recompiler.h"
#include "ps4_gnm_loop_budget.h"

// s_memtime s[10:11]; s_mov_b32 s20, 0
// loop: s_memtime s[12:13]; s_add_u32 s20, s20, 1; s_sub_u32 s14, s12, s10; s_cmp_lt_u32 s14, 400; s_cbranch_scc1 loop
// out[0] = s20 (the loop's iterations); out[1] = s14 (the time it saw pass); buffer_store_dword (V# s[0:3])
static std::vector<uint32_t> Program() {
    return {0xC7850000u, 0xBF8C0000u, 0xBE940380u,                                     // t0; n = 0
            0xC7860000u, 0xBF8C0000u, 0x80148114u, 0x808E0A0Cu, 0xBF0AFF0Eu, 400u, 0xBF85FFF9u, // loop
            0x7E280214u, 0x7E020280u, 0xE0701000u, 0x80001401u,                     // out[0] = n
            0x7E28020Eu, 0x7E020284u, 0xE0701000u, 0x80001401u,                     // out[1] = t - t0
            0xBF810000u};
}

static int Run(uint32_t ticks, uint32_t want_n, uint32_t want_d) {
    std::vector<uint32_t> code = Program();
    @autoreleasepool {
        gcn_runtime_info rt;
        gcn_compile_desc d;
        gcn_profile p;
        gcn_shader* sh = NULL;
        char err[256];
        memset(&rt, 0, sizeof(rt));
        memset(&d, 0, sizeof(d));
        gcn_profile_default_metal(&p);
        p.memtime_ticks_per_read = ticks;
        rt.hw_stage = GCN_HW_CS;
        rt.sw_stage = GCN_SW_COMPUTE;
        rt.num_allocated_vgprs = 24;
        rt.num_user_data = 4;
        rt.cs.workgroup_size[0] = 1;
        rt.cs.workgroup_size[1] = rt.cs.workgroup_size[2] = 1;
        d.hw_stage = GCN_HW_CS;
        d.sw_stage = GCN_SW_COMPUTE;
        d.code = code.data();
        d.code_size = (uint32_t)(code.size() * 4);
        d.code_addr = 0x1000;
        d.user_data[0] = 0x600000;
        d.user_data[2] = 4096;
        d.user_data[3] = 4 | (5 << 3) | (6 << 6) | (7 << 9) | (4 << 12) | (4 << 15);
        d.runtime = &rt;
        d.profile = &p;
        d.flags = GCN_COMPILE_EMIT_MSL | GCN_COMPILE_ALLOW_NO_FOOTER;
        if (gcn_compile(&d, &sh, err, sizeof(err)) != GCN_OK || !gcn_shader_msl(sh)) {
            fprintf(stderr, "FAIL: compile: %s\n", sh ? gcn_shader_msl_error(sh) : err);
            return 1;
        }
        const std::string msl = ps4gnm::AddLoopBudget(gcn_shader_msl(sh), 1000u, false, 0);
        if ((msl.find("memtime_clock") != std::string::npos) != (ticks != 0)) {
            fprintf(stderr, "FAIL: ticks %u: clock variable %s\n%s\n", ticks, ticks ? "missing" : "present", msl.c_str());
            return 1;
        }
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        NSError* e = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:@(msl.c_str()) options:nil error:&e];
        if (!lib) {
            fprintf(stderr, "FAIL: msl: %s\n%s\n", e.localizedDescription.UTF8String, msl.c_str());
            return 1;
        }
        MTLComputePipelineReflection* refl = nil;
        id<MTLComputePipelineState> pso =
            [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"main0"]
                                             options:MTLPipelineOptionBindingInfo | MTLPipelineOptionBufferTypeInfo
                                          reflection:&refl
                                               error:&e];
        if (!pso) {
            fprintf(stderr, "FAIL: pipeline: %s\n", e.localizedDescription.UTF8String);
            return 1;
        }
        id<MTLBuffer> out = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];
        memset(out.contents, 0x55, 4096);
        id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:pso];
        for (id<MTLBinding> b in refl.bindings) {
            if (b.type != MTLBindingTypeBuffer) continue;
            if ([b.name isEqualToString:@"push_data"]) {
                uint8_t push[4096] = {};
                MTLStructMember* sizes = [((id<MTLBufferBinding>)b).bufferStructType memberByName:@"buf_sizes"];
                for (NSUInteger i = 0; sizes && i < sizes.arrayType.arrayLength; ++i) {
                    const uint32_t n = 4096;
                    memcpy(push + sizes.offset + 4 * i, &n, 4);
                }
                [enc setBytes:push length:((id<MTLBufferBinding>)b).bufferDataSize atIndex:b.index];
            } else {
                [enc setBuffer:out offset:0 atIndex:b.index];
            }
        }
        [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) {
            fprintf(stderr, "FAIL: command buffer: %s\n", cb.error.localizedDescription.UTF8String);
            return 1;
        }
        const uint32_t* r = (const uint32_t*)out.contents;
        if (r[0] != want_n || r[1] != want_d) {
            fprintf(stderr, "FAIL: ticks %u: %u reads, %u ticks seen; want %u, %u\n%s\n", ticks, r[0], r[1], want_n, want_d,
                    msl.c_str());
            return 1;
        }
        printf("memtime clock: %u ticks a read: the wait for 400 ticks took %u reads\n", ticks, r[0]);
        gcn_shader_destroy(sh);
    }
    return 0;
}

int main() {
    int bad = 0;
    bad |= Run(40, 10, 400);   // the loop ends after 400 / 40 reads
    bad |= Run(1000, 1, 1000); // one read
    bad |= Run(0, 1000, 0);    // no clock: the time never passes, the loop budget (1000) ends the loop
    return bad;
}
