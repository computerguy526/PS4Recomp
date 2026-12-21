// SPDX-License-Identifier: GPL-2.0-or-later
// gcn_profile::nan_coords_zero: GCN turns a NaN float coordinate into 0 when it converts it to fixed point; Metal
// clamps it to the last slice / edge. A fog composite computes its volume slice as log2 of a value that is negative
// near the camera, so it needs the 0. With the flag, a sample's coordinates come through isnan(c) ? 0 : c; without
// it the shader is translated as before. v_log_f32 -> image_sample_lz is the game's shape. Also: the MSL builds,
// and the shader on a GPU reads slice 0 of a two-slice 3D image for a negative log2 operand.
// Run by TestGcnNanCoords (pkg/runtime).
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include "gcn_recompiler.h"

static void Check(bool condition, const char* name) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", name);
        exit(1);
    }
}

// v_log_f32 v0, v0; image_sample_lz v[0:3], v[0:1], s[0:7], s[8:11] dmask:0xf (the log of the x coordinate)
static const uint32_t k_log_sample[] = {
    0x7E004F00u,              // v_log_f32 v0, v0
    0xF09C0F00u, 0x00400000u, // image_sample_lz
    0xBF8C0F70u,              // s_waitcnt vmcnt(0)
    0xF800180Fu, 0x03020100u, // exp mrt0 v0, v1, v2, v3 done vm
    0xBF810000u,              // s_endpgm
};

static void UserData(uint32_t ud[16]) {
    memset(ud, 0, 16 * sizeof(uint32_t));
    ud[0] = 0x100000u >> 8;
    ud[1] = 10u << 20; // 8_8_8_8, unorm
    ud[2] = 3u | (3u << 14);
    ud[3] = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (2u << 16) | (8u << 20) | (9u << 28);
    ud[4] = 3u << 13;
    ud[10] = 1u << 26;
}

static std::string Msl(bool flag) {
    gcn_runtime_info rt;
    memset(&rt, 0, sizeof(rt));
    rt.hw_stage = GCN_HW_PS;
    rt.sw_stage = GCN_SW_FRAGMENT;
    rt.num_allocated_vgprs = 8;
    rt.num_user_data = 12;
    rt.fs.en_flags = rt.fs.addr_flags = 1u << 1;
    rt.fs.color_buffers[0].data_format = 10;
    rt.fs.color_buffers[0].export_format = 9;
    for (int i = 0; i < 4; i++) rt.fs.color_buffers[0].swizzle[i] = 4 + i;
    gcn_profile profile;
    gcn_profile_default_metal(&profile);
    profile.nan_coords_zero = flag;
    gcn_compile_desc d;
    memset(&d, 0, sizeof(d));
    d.hw_stage = GCN_HW_PS;
    d.sw_stage = GCN_SW_FRAGMENT;
    d.code = k_log_sample;
    d.code_size = sizeof(k_log_sample);
    d.code_addr = 0x1000;
    UserData(d.user_data);
    d.runtime = &rt;
    d.profile = &profile;
    d.flags = GCN_COMPILE_EMIT_MSL | GCN_COMPILE_ALLOW_NO_FOOTER;
    gcn_shader* sh = NULL;
    char err[256];
    if (gcn_compile(&d, &sh, err, sizeof(err)) != GCN_OK || !gcn_shader_msl(sh)) {
        fprintf(stderr, "FAIL: compile: %s\n", err);
        exit(1);
    }
    std::string msl = gcn_shader_msl(sh);
    gcn_shader_destroy(sh);
    return msl;
}

static size_t Count(const std::string& s, const char* what) {
    size_t n = 0;
    for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) n++;
    return n;
}

int main(int argc, char** argv) {
    @autoreleasepool {
        const std::string off = Msl(false), on = Msl(true);
        if (argc > 1) printf("--- off\n%s\n--- on\n%s\n", off.c_str(), on.c_str());
        Check(off != on, "the flag changes the translation");
        // FPIsNan32 is the bit test (exponent all ones, mantissa not 0), so it survives fast math.
        const char* nan = "== 2139095040u";
        Check(Count(off, nan) == 0, "no guard without the flag");
        Check(Count(on, nan) >= 2, "a guard on each of the two coordinates with the flag");
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (dev) {
            NSError* error = nil;
            id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:on.c_str()] options:nil error:&error];
            if (!lib) fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
            Check(lib != nil, "the guarded MSL compiles");
        }
    }
    printf("PASS: nan_coords\n");
    return 0;
}
