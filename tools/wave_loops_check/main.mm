// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * wave-loops-check <guest.rec> [dump dir]   (tools/wave_loops_check/main.mm)
 *
 * Translates every recorded wave64 compute shader of a session record (<title cache>/guest.rec,
 * ps4_gnm_guest_record.h) twice, with the memory it read: as the profile of the environment has it, and
 * with gcn_profile::wave64_real_loops (PS4_GNM_WAVE_LOOPS) the other way round. For each kernel whose text
 * changes: its threadgroup_barrier sites in both texts and whether Metal compiles the new one. With a dump
 * directory, both texts of each changed kernel go there (<n>_off.metal, <n>_on.metal). The program bytes are
 * the title's own: the record and the dumps stay on this machine.
 *
 * Exit status: 0 done (every changed text compiles), 1 a changed text does not compile, 2 usage / no record.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include <string>

#include "gcn_recompiler.h"
#include "ps4_gnm_guest_record.h"
#include "ps4_gnm_profile_env.h"

static sigjmp_buf g_abort;
static volatile sig_atomic_t g_translating = 0;

static void OnSignal(int sig) {
    if (g_translating) siglongjmp(g_abort, 1);
    signal(sig, SIG_DFL);
    raise(sig);
}

static size_t Count(const char* text, const char* what) {
    size_t n = 0;
    for (const char* p = text; (p = strstr(p, what)) != nullptr; p += strlen(what)) ++n;
    return n;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: wave-loops-check <guest.rec> [dump dir]\n");
        return 2;
    }
    namespace pg = ps4gnm_guest;
    pg::Contents c;
    if (!pg::Load(argv[1], &c)) {
        fprintf(stderr, "wave-loops-check: cannot read %s\n", argv[1]);
        return 2;
    }
    const std::string dump = argc > 2 ? argv[2] : "";
    struct sigaction a{};
    a.sa_handler = OnSignal;
    for (int s : {SIGABRT, SIGSEGV, SIGBUS}) sigaction(s, &a, nullptr);

    gcn_profile base;
    gcn_profile_default_metal(&base);
    base.supports_expanded_vertex_params = true; // as the renderer's
    ps4gnm::ApplyProfileEnv(&base);
    gcn_profile other = base;
    other.wave64_real_loops = !base.wave64_real_loops;
    gcn_msl_options msl;
    gcn_msl_options_default(&msl);
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();

    size_t kernels = 0, changed = 0, failed = 0, bad = 0, sites_off = 0, sites_on = 0;
    uint64_t digest = 0xcbf29ce484222325ull;
    for (const pg::Shader& s : c.shaders) {
        const uint32_t threads = s.rt.cs.workgroup_size[0] * s.rt.cs.workgroup_size[1] * s.rt.cs.workgroup_size[2];
        if (s.rt.hw_stage != GCN_HW_CS || threads <= 32 || !s.code_addr || !c.Code(s)) continue;
        ++kernels;
        std::string text[2];
        bool ok = true;
        for (int i = 0; i < 2 && ok; ++i) {
            pg::Replay rp;
            rp.s = &s;
            rp.code = c.Code(s);
            gcn_compile_desc d{};
            d.hw_stage = GCN_HW_CS, d.sw_stage = (gcn_sw_stage)s.rt.sw_stage;
            d.code_addr = s.code_addr;
            memcpy(d.user_data, s.ud, sizeof(d.user_data));
            d.runtime = &s.rt;
            d.profile = i == 0 ? &base : &other;
            d.msl = &msl;
            d.read_guest = pg::Replay::Fn, d.read_ctx = &rp;
            d.flags = GCN_COMPILE_EMIT_MSL;
            gcn_shader* sh = nullptr;
            if (sigsetjmp(g_abort, 1)) {
                g_translating = 0;
                ok = false;
                break;
            }
            g_translating = 1;
            const gcn_status st = gcn_compile(&d, &sh, nullptr, 0);
            g_translating = 0;
            if (st != GCN_OK || !sh || !gcn_shader_msl(sh)) {
                ok = false;
            } else {
                text[i] = gcn_shader_msl(sh);
            }
            if (sh) gcn_shader_destroy(sh);
        }
        if (!ok) {
            ++failed;
            continue;
        }
        // text[1] is the one with wave64_real_loops on when the environment has it off
        std::string& off = base.wave64_real_loops ? text[1] : text[0];
        std::string& on = base.wave64_real_loops ? text[0] : text[1];
        for (unsigned char ch : off) digest = (digest ^ ch) * 0x100000001b3ull; // FNV-1a over every text without the setting
        const size_t b_off = Count(off.c_str(), "threadgroup_barrier("), b_on = Count(on.c_str(), "threadgroup_barrier(");
        sites_off += b_off;
        sites_on += b_on;
        if (off == on) continue;
        ++changed;
        NSError* e = nil;
        const bool compiles = [dev newLibraryWithSource:@(on.c_str()) options:nil error:&e] != nil;
        bad += !compiles;
        printf("kernel %zu cs 0x%llx %u threads: barriers %zu -> %zu, loops %zu -> %zu, text %zu -> %zu bytes%s\n", kernels,
               (unsigned long long)s.code_addr, threads, b_off, b_on, Count(off.c_str(), "for (;;)") + Count(off.c_str(), "do\n"),
               Count(on.c_str(), "for (;;)") + Count(on.c_str(), "do\n"), off.size(), on.size(),
               compiles ? "" : " DOES NOT COMPILE");
        if (!compiles) fprintf(stderr, "%s\n", e.localizedDescription.UTF8String);
        if (!dump.empty()) {
            for (int i = 0; i < 2; ++i) {
                const std::string path = dump + "/" + std::to_string(kernels) + (i ? "_on.metal" : "_off.metal");
                if (FILE* f = fopen(path.c_str(), "w")) {
                    fwrite((i ? on : off).data(), 1, (i ? on : off).size(), f);
                    fclose(f);
                }
            }
        }
    }
    printf("wave-loops-check: %zu wave64 kernels, %zu changed, %zu not translated, %zu changed texts that do not compile; "
           "barrier sites %zu -> %zu; texts without the setting: digest %016llx\n",
           kernels, changed, failed, bad, sites_off, sites_on, (unsigned long long)digest);
    return bad ? 1 : 0;
}
