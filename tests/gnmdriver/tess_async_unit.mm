// Unit test of the contract PS4_GNM_TESS_ASYNC relies on (ps4_gnm_draw.mm CompileStageFn): a stage text
// started on the background compiler is found again by its hash on every retry (started once), is not
// done at once, and once done gives the library with its "main0"; a text Metal rejects gives no library
// and an error (the set is then invalid, as with the in-frame compile). Exit 77: no Metal device.
#import <Metal/Metal.h>
#include <cstdio>
#include <string>
#include <unistd.h>
#include "ps4_gnm_kernel_compile.h"

static int fails;
#define CHECK(c, what) do { if (c) printf("PASS %s\n", what); else { printf("FAIL %s\n", what); fails++; } } while (0)

static MTLCompileOptions* Opts(const char*) { return [MTLCompileOptions new]; }

int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) return 77;
        ps4gnm_kernels::Compiler c(dev, Opts, 2);
        // a hull-like kernel and a post-tessellation-like vertex function, each with main0
        const std::string hs = "#include <metal_stdlib>\nusing namespace metal;\n"
                               "kernel void main0(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]) { o[i] = float(i) * 2.0; }\n";
        const std::string ds = "#include <metal_stdlib>\nusing namespace metal;\n"
                               "vertex float4 main0(uint v [[vertex_id]]) { return float4(float(v), 0.0, 0.0, 1.0); }\n";
        bool st1 = false, st2 = false, st3 = false;
        auto j1 = c.Start(0x1111, hs, &st1, ps4gnm_kernels::Compiler::kDraw);
        auto j2 = c.Start(0x1111, hs, &st2, ps4gnm_kernels::Compiler::kDraw);
        auto jd = c.Start(0x2222, ds, &st3, ps4gnm_kernels::Compiler::kDraw);
        CHECK(st1 && !st2 && st3, "started once per text; a retry finds the same job");
        CHECK(j1.get() == j2.get(), "retry returns the same job");
        for (int i = 0; i < 2000 && !(j1->Done() && jd->Done()); i++) usleep(5000);
        CHECK(j1->Done() && jd->Done(), "both done in the background");
        id<MTLLibrary> l1 = j1->Library(), ld = jd->Library();
        CHECK(l1 && [l1 newFunctionWithName:@"main0"], "HS library has main0");
        CHECK(ld && [ld newFunctionWithName:@"main0"], "DS library (vertex) has main0");
        bool st4 = true;
        auto j3 = c.Start(0x1111, hs, &st4, ps4gnm_kernels::Compiler::kDraw);
        CHECK(!st4 && j3->Done() && j3->Library() == l1, "after done: the same library, no new compile");
        auto bad = c.Start(0x3333, "kernel void main0( { nope", nullptr, ps4gnm_kernels::Compiler::kDraw);
        for (int i = 0; i < 2000 && !bad->Done(); i++) usleep(5000);
        CHECK(bad->Done() && !bad->Library() && !bad->Error().empty(), "rejected text: no library, an error");
    }
    printf("tess_async_unit: %d failed\n", fails);
    return fails != 0;
}
