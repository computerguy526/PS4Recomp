// SPDX-License-Identifier: GPL-2.0-or-later
// gcn_profile::wave64_real_loops (PS4_GNM_WAVE_LOOPS): a 64-thread wave64 kernel translated with and without it
// computes the same, bit for bit, as a CPU model of the GCN wave, for 32 parameter sets and workgroups of 64, 32
// and 25 threads; the threadgroup barrier sites of each text are as each rule says. The kernels (llvm-mc
// -mcpu=bonaire): an EXEC scope (lanes below p, so both halves of the wave take part) that writes LDS, so it runs
// predicated, holding
//   A: a loop whose lanes leave in different iterations and that needs nothing of the whole wave (a real loop
//      with the setting), a nested EXEC if with no LDS access (no barrier at its merge), the LDS write to the
//      lane's slot (v_mbcnt over EXEC x 4: one write, not one per half) and a read of the neighbour's slot;
//   B: the loop also reads v_readfirstlane of a lane value: it needs the wave and stays predicated;
//   C: also an LDS write every lane makes to one address: it stays split in halves;
//   D: the nested if writes LDS (its lane's slot): it stays predicated, with its exchange (in a 64-thread
//      workgroup a branch with an LDS access is always predicated, so the merge rule never meets one);
//   E: the loop counts its iterations in an SGPR that is read after it (GCN counts the wave's iterations): it
//      stays predicated. Only the 64-thread workgroup: with 32 lanes or fewer the kernel is not split, and that
//      translation gives each lane its own iteration count there, with and without the setting (a gap of the
//      unsplit path, not of this setting).
//   F: kernel A with an LDS read in the loop: no per-lane loop; with its LDS in a storage buffer the same text.
// Run by TestGcnWaveLoops (pkg/runtime).

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <stdio.h>
#include <string.h>

#include <string>

#include "gcn_recompiler.h"
#include "ps4_gnm_loop_budget.h"

static const uint32_t kA[] = {
    0xBEFC03C1u,  // s_mov_b32 m0, -1
    0xBE88047Eu,  // s_mov_b64 s[8:9], exec
    0xD2460001u, 0x00010008u,  // v_mbcnt_lo_u32_b32_e64 v1, s8, 0
    0x48020209u,  // v_mbcnt_hi_u32_b32_e32 v1, s9, v1
    0x34040282u,  // v_lshlrev_b32_e32 v2, 2, v1
    0x4A060004u,  // v_add_i32_e32 v3, vcc, s4, v0
    0x36060683u,  // v_and_b32_e32 v3, 3, v3
    0x7E080280u,  // v_mov_b32_e32 v4, 0
    0x7D880004u,  // v_cmp_gt_u32_e32 vcc, s4, v0
    0xBE86246Au,  // s_and_saveexec_b64 s[6:7], vcc
    0xBF880017u,  // s_cbranch_execz END
    0xD8340000u, 0x00000002u,  // ds_write_b32 v2, v0
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x7E0A0280u,  // v_mov_b32_e32 v5, 0
    0xBE8A047Eu,  // s_mov_b64 s[10:11], exec
    0x4A080B04u,  // v_add_i32_e32 v4, vcc, v4, v5
    0x4A080900u,  // v_add_i32_e32 v4, vcc, v0, v4
    0x4A0A0A81u,  // v_add_i32_e32 v5, vcc, 1, v5
    0x7D860705u,  // v_cmp_le_u32_e32 vcc, v5, v3
    0x87FE6A7Eu,  // s_and_b64 exec, exec, vcc
    0xBF89FFFAu,  // s_cbranch_execnz LOOP
    0xBEFE040Au,  // s_mov_b64 exec, s[10:11]
    0x7D840681u,  // v_cmp_eq_u32_e32 vcc, 1, v3
    0xBE8C246Au,  // s_and_saveexec_b64 s[12:13], vcc
    0xBF880002u,  // s_cbranch_execz SKIP
    0x4A0808FFu, 0x00000064u,  // v_add_i32_e32 v4, vcc, 0x64, v4
    0xBEFE040Cu,  // s_mov_b64 exec, s[12:13]
    0x3A0E0484u,  // v_xor_b32_e32 v7, 4, v2
    0xD8D80000u, 0x06000007u,  // ds_read_b32 v6, v7
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x4A080906u,  // v_add_i32_e32 v4, vcc, v6, v4
    0xBEFE0406u,  // s_mov_b64 exec, s[6:7]
    0x34100082u,  // v_lshlrev_b32_e32 v8, 2, v0
    0xE0701000u, 0x80000408u,  // buffer_store_dword v4, v8, s[0:3], 0 offen
    0xBF810000u,  // s_endpgm
};
static const uint32_t kB[] = {
    0xBEFC03C1u,  // s_mov_b32 m0, -1
    0xBE88047Eu,  // s_mov_b64 s[8:9], exec
    0xD2460001u, 0x00010008u,  // v_mbcnt_lo_u32_b32_e64 v1, s8, 0
    0x48020209u,  // v_mbcnt_hi_u32_b32_e32 v1, s9, v1
    0x34040282u,  // v_lshlrev_b32_e32 v2, 2, v1
    0x4A060004u,  // v_add_i32_e32 v3, vcc, s4, v0
    0x36060683u,  // v_and_b32_e32 v3, 3, v3
    0x7E080280u,  // v_mov_b32_e32 v4, 0
    0x7D880004u,  // v_cmp_gt_u32_e32 vcc, s4, v0
    0xBE86246Au,  // s_and_saveexec_b64 s[6:7], vcc
    0xBF880019u,  // s_cbranch_execz END
    0xD8340000u, 0x00000002u,  // ds_write_b32 v2, v0
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x7E0A0280u,  // v_mov_b32_e32 v5, 0
    0xBE8A047Eu,  // s_mov_b64 s[10:11], exec
    0x4A080B04u,  // v_add_i32_e32 v4, vcc, v4, v5
    0x4A080900u,  // v_add_i32_e32 v4, vcc, v0, v4
    0x7E1C0503u,  // v_readfirstlane_b32 s14, v3
    0x4A08080Eu,  // v_add_i32_e32 v4, vcc, s14, v4
    0x4A0A0A81u,  // v_add_i32_e32 v5, vcc, 1, v5
    0x7D860705u,  // v_cmp_le_u32_e32 vcc, v5, v3
    0x87FE6A7Eu,  // s_and_b64 exec, exec, vcc
    0xBF89FFF8u,  // s_cbranch_execnz LOOP
    0xBEFE040Au,  // s_mov_b64 exec, s[10:11]
    0x7D840681u,  // v_cmp_eq_u32_e32 vcc, 1, v3
    0xBE8C246Au,  // s_and_saveexec_b64 s[12:13], vcc
    0xBF880002u,  // s_cbranch_execz SKIP
    0x4A0808FFu, 0x00000064u,  // v_add_i32_e32 v4, vcc, 0x64, v4
    0xBEFE040Cu,  // s_mov_b64 exec, s[12:13]
    0x3A0E0484u,  // v_xor_b32_e32 v7, 4, v2
    0xD8D80000u, 0x06000007u,  // ds_read_b32 v6, v7
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x4A080906u,  // v_add_i32_e32 v4, vcc, v6, v4
    0xBEFE0406u,  // s_mov_b64 exec, s[6:7]
    0x34100082u,  // v_lshlrev_b32_e32 v8, 2, v0
    0xE0701000u, 0x80000408u,  // buffer_store_dword v4, v8, s[0:3], 0 offen
    0xBF810000u,  // s_endpgm
};
static const uint32_t kC[] = {
    0xBEFC03C1u,  // s_mov_b32 m0, -1
    0xBE88047Eu,  // s_mov_b64 s[8:9], exec
    0xD2460001u, 0x00010008u,  // v_mbcnt_lo_u32_b32_e64 v1, s8, 0
    0x48020209u,  // v_mbcnt_hi_u32_b32_e32 v1, s9, v1
    0x34040282u,  // v_lshlrev_b32_e32 v2, 2, v1
    0x4A060004u,  // v_add_i32_e32 v3, vcc, s4, v0
    0x36060683u,  // v_and_b32_e32 v3, 3, v3
    0x7E080280u,  // v_mov_b32_e32 v4, 0
    0x7D880004u,  // v_cmp_gt_u32_e32 vcc, s4, v0
    0xBE86246Au,  // s_and_saveexec_b64 s[6:7], vcc
    0xBF88001Bu,  // s_cbranch_execz END
    0xD8340000u, 0x00000002u,  // ds_write_b32 v2, v0
    0x7E120205u,  // v_mov_b32_e32 v9, s5
    0x7E140204u,  // v_mov_b32_e32 v10, s4
    0xD8340000u, 0x00000A09u,  // ds_write_b32 v9, v10
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x7E0A0280u,  // v_mov_b32_e32 v5, 0
    0xBE8A047Eu,  // s_mov_b64 s[10:11], exec
    0x4A080B04u,  // v_add_i32_e32 v4, vcc, v4, v5
    0x4A080900u,  // v_add_i32_e32 v4, vcc, v0, v4
    0x4A0A0A81u,  // v_add_i32_e32 v5, vcc, 1, v5
    0x7D860705u,  // v_cmp_le_u32_e32 vcc, v5, v3
    0x87FE6A7Eu,  // s_and_b64 exec, exec, vcc
    0xBF89FFFAu,  // s_cbranch_execnz LOOP
    0xBEFE040Au,  // s_mov_b64 exec, s[10:11]
    0x7D840681u,  // v_cmp_eq_u32_e32 vcc, 1, v3
    0xBE8C246Au,  // s_and_saveexec_b64 s[12:13], vcc
    0xBF880002u,  // s_cbranch_execz SKIP
    0x4A0808FFu, 0x00000064u,  // v_add_i32_e32 v4, vcc, 0x64, v4
    0xBEFE040Cu,  // s_mov_b64 exec, s[12:13]
    0x3A0E0484u,  // v_xor_b32_e32 v7, 4, v2
    0xD8D80000u, 0x06000007u,  // ds_read_b32 v6, v7
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x4A080906u,  // v_add_i32_e32 v4, vcc, v6, v4
    0xBEFE0406u,  // s_mov_b64 exec, s[6:7]
    0x34100082u,  // v_lshlrev_b32_e32 v8, 2, v0
    0xE0701000u, 0x80000408u,  // buffer_store_dword v4, v8, s[0:3], 0 offen
    0xBF810000u,  // s_endpgm
};
static const uint32_t kE[] = {
    0xBEFC03C1u,  // s_mov_b32 m0, -1
    0xBE88047Eu,  // s_mov_b64 s[8:9], exec
    0xD2460001u, 0x00010008u,  // v_mbcnt_lo_u32_b32_e64 v1, s8, 0
    0x48020209u,  // v_mbcnt_hi_u32_b32_e32 v1, s9, v1
    0x34040282u,  // v_lshlrev_b32_e32 v2, 2, v1
    0x4A060004u,  // v_add_i32_e32 v3, vcc, s4, v0
    0x36060683u,  // v_and_b32_e32 v3, 3, v3
    0x7E080280u,  // v_mov_b32_e32 v4, 0
    0x7D880004u,  // v_cmp_gt_u32_e32 vcc, s4, v0
    0xBE86246Au,  // s_and_saveexec_b64 s[6:7], vcc
    0xBF88001Au,  // s_cbranch_execz END
    0xD8340000u, 0x00000002u,  // ds_write_b32 v2, v0
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x7E0A0280u,  // v_mov_b32_e32 v5, 0
    0xBE8E0380u,  // s_mov_b32 s14, 0
    0xBE8A047Eu,  // s_mov_b64 s[10:11], exec
    0x4A080B04u,  // v_add_i32_e32 v4, vcc, v4, v5
    0x4A080900u,  // v_add_i32_e32 v4, vcc, v0, v4
    0x800E810Eu,  // s_add_u32 s14, s14, 1
    0x4A0A0A81u,  // v_add_i32_e32 v5, vcc, 1, v5
    0x7D860705u,  // v_cmp_le_u32_e32 vcc, v5, v3
    0x87FE6A7Eu,  // s_and_b64 exec, exec, vcc
    0xBF89FFF9u,  // s_cbranch_execnz LOOP
    0xBEFE040Au,  // s_mov_b64 exec, s[10:11]
    0x4A08080Eu,  // v_add_i32_e32 v4, vcc, s14, v4
    0x7D840681u,  // v_cmp_eq_u32_e32 vcc, 1, v3
    0xBE8C246Au,  // s_and_saveexec_b64 s[12:13], vcc
    0xBF880002u,  // s_cbranch_execz SKIP
    0x4A0808FFu, 0x00000064u,  // v_add_i32_e32 v4, vcc, 0x64, v4
    0xBEFE040Cu,  // s_mov_b64 exec, s[12:13]
    0x3A0E0484u,  // v_xor_b32_e32 v7, 4, v2
    0xD8D80000u, 0x06000007u,  // ds_read_b32 v6, v7
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x4A080906u,  // v_add_i32_e32 v4, vcc, v6, v4
    0xBEFE0406u,  // s_mov_b64 exec, s[6:7]
    0x34100082u,  // v_lshlrev_b32_e32 v8, 2, v0
    0xE0701000u, 0x80000408u,  // buffer_store_dword v4, v8, s[0:3], 0 offen
    0xBF810000u,  // s_endpgm
};
static const uint32_t kD[] = {
    0xBEFC03C1u,  // s_mov_b32 m0, -1
    0xBE88047Eu,  // s_mov_b64 s[8:9], exec
    0xD2460001u, 0x00010008u,  // v_mbcnt_lo_u32_b32_e64 v1, s8, 0
    0x48020209u,  // v_mbcnt_hi_u32_b32_e32 v1, s9, v1
    0x34040282u,  // v_lshlrev_b32_e32 v2, 2, v1
    0x4A060004u,  // v_add_i32_e32 v3, vcc, s4, v0
    0x36060683u,  // v_and_b32_e32 v3, 3, v3
    0x7E080280u,  // v_mov_b32_e32 v4, 0
    0x7D880004u,  // v_cmp_gt_u32_e32 vcc, s4, v0
    0xBE86246Au,  // s_and_saveexec_b64 s[6:7], vcc
    0xBF880019u,  // s_cbranch_execz END
    0xD8340000u, 0x00000002u,  // ds_write_b32 v2, v0
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x7E0A0280u,  // v_mov_b32_e32 v5, 0
    0xBE8A047Eu,  // s_mov_b64 s[10:11], exec
    0x4A080B04u,  // v_add_i32_e32 v4, vcc, v4, v5
    0x4A080900u,  // v_add_i32_e32 v4, vcc, v0, v4
    0x4A0A0A81u,  // v_add_i32_e32 v5, vcc, 1, v5
    0x7D860705u,  // v_cmp_le_u32_e32 vcc, v5, v3
    0x87FE6A7Eu,  // s_and_b64 exec, exec, vcc
    0xBF89FFFAu,  // s_cbranch_execnz LOOP
    0xBEFE040Au,  // s_mov_b64 exec, s[10:11]
    0x7D840681u,  // v_cmp_eq_u32_e32 vcc, 1, v3
    0xBE8C246Au,  // s_and_saveexec_b64 s[12:13], vcc
    0xBF880004u,  // s_cbranch_execz SKIP
    0x4A0808FFu, 0x00000064u,  // v_add_i32_e32 v4, vcc, 0x64, v4
    0xD8340200u, 0x00000402u,  // ds_write_b32 v2, v4 offset:512
    0xBEFE040Cu,  // s_mov_b64 exec, s[12:13]
    0x3A0E0484u,  // v_xor_b32_e32 v7, 4, v2
    0xD8D80000u, 0x06000007u,  // ds_read_b32 v6, v7
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x4A080906u,  // v_add_i32_e32 v4, vcc, v6, v4
    0xBEFE0406u,  // s_mov_b64 exec, s[6:7]
    0x34100082u,  // v_lshlrev_b32_e32 v8, 2, v0
    0xE0701000u, 0x80000408u,  // buffer_store_dword v4, v8, s[0:3], 0 offen
    0xBF810000u,  // s_endpgm
};

enum Kernel { A, B, C, D, E };

// The GCN wave: lanes below min(p, threads) run the scope; a lane whose neighbour (lane ^ 1) did not run it
// reads an LDS slot nothing wrote: -1, not compared.
static int64_t Model(Kernel k, uint32_t lane, uint32_t p, uint32_t threads) {
    const uint32_t in = p < threads ? p : threads;
    if (lane >= in) return 0;
    if ((lane ^ 1u) >= in) return -1;
    const auto n_of = [&](uint32_t l) { return (p + l) & 3u; };
    const uint32_t n = n_of(lane);
    uint32_t acc = n * (n + 1) / 2 + (n + 1) * lane;
    if (k == B)
        for (uint32_t i = 0; i <= n; ++i) // v_readfirstlane: the first lane still in the loop in iteration i
            for (uint32_t l = 0; l < in; ++l)
                if (n_of(l) >= i) {
                    acc += n_of(l);
                    break;
                }
    if (k == E) { // s14: the iterations of the wave, those of its longest-staying lane
        uint32_t most = 0;
        for (uint32_t l = 0; l < in; ++l) most = n_of(l) > most ? n_of(l) : most;
        acc += most + 1;
    }
    if (n == 1) acc += 100;
    return acc + (lane ^ 1u);
}

static size_t Count(const char* s, const char* what) {
    size_t n = 0;
    for (const char* q = s; (q = strstr(q, what)) != nullptr; q += strlen(what)) ++n;
    return n;
}

// F: kernel A with an LDS read of the lane's slot inside the loop: the loop stays lock step. With workgroup
// memory too large for Metal (a storage buffer, SharedMemoryToStoragePass) the text must not change.
static const uint32_t kF[] = {
    0xBEFC03C1u,  // s_mov_b32 m0, -1
    0xBE88047Eu,  // s_mov_b64 s[8:9], exec
    0xD2460001u, 0x00010008u,  // v_mbcnt_lo_u32_b32_e64 v1, s8, 0
    0x48020209u,  // v_mbcnt_hi_u32_b32_e32 v1, s9, v1
    0x34040282u,  // v_lshlrev_b32_e32 v2, 2, v1
    0x4A060004u,  // v_add_i32_e32 v3, vcc, s4, v0
    0x36060683u,  // v_and_b32_e32 v3, 3, v3
    0x7E080280u,  // v_mov_b32_e32 v4, 0
    0x7D880004u,  // v_cmp_gt_u32_e32 vcc, s4, v0
    0xBE86246Au,  // s_and_saveexec_b64 s[6:7], vcc
    0xBF88001Bu,  // s_cbranch_execz END
    0xD8340000u, 0x00000002u,  // ds_write_b32 v2, v0
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x7E0A0280u,  // v_mov_b32_e32 v5, 0
    0xBE8A047Eu,  // s_mov_b64 s[10:11], exec
    0x4A080B04u,  // v_add_i32_e32 v4, vcc, v4, v5
    0xD8D80000u, 0x09000002u,  // ds_read_b32 v9, v2
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x4A080909u,  // v_add_i32_e32 v4, vcc, v9, v4
    0x4A080900u,  // v_add_i32_e32 v4, vcc, v0, v4
    0x4A0A0A81u,  // v_add_i32_e32 v5, vcc, 1, v5
    0x7D860705u,  // v_cmp_le_u32_e32 vcc, v5, v3
    0x87FE6A7Eu,  // s_and_b64 exec, exec, vcc
    0xBF89FFF6u,  // s_cbranch_execnz LOOP
    0xBEFE040Au,  // s_mov_b64 exec, s[10:11]
    0x7D840681u,  // v_cmp_eq_u32_e32 vcc, 1, v3
    0xBE8C246Au,  // s_and_saveexec_b64 s[12:13], vcc
    0xBF880002u,  // s_cbranch_execz SKIP
    0x4A0808FFu, 0x00000064u,  // v_add_i32_e32 v4, vcc, 0x64, v4
    0xBEFE040Cu,  // s_mov_b64 exec, s[12:13]
    0x3A0E0484u,  // v_xor_b32_e32 v7, 4, v2
    0xD8D80000u, 0x06000007u,  // ds_read_b32 v6, v7
    0xBF8C007Fu,  // s_waitcnt lgkmcnt(0)
    0x4A080906u,  // v_add_i32_e32 v4, vcc, v6, v4
    0xBEFE0406u,  // s_mov_b64 exec, s[6:7]
    0x34100082u,  // v_lshlrev_b32_e32 v8, 2, v0
    0xE0701000u, 0x80000408u,  // buffer_store_dword v4, v8, s[0:3], 0 offen
    0xBF810000u,  // s_endpgm
};

// Loops of a text that run per lane: a `for (;;)` whose body exchanges nothing between the SIMD groups
// (no simd_any / simd_ballot: a lock-step loop decides "any lane still in it" through them).
static size_t PerLaneLoops(const std::string& t) {
    size_t n = 0;
    for (size_t at = 0; (at = t.find("for (;;)", at)) != std::string::npos; at += 8) {
        const size_t open = t.find('{', at);
        if (open == std::string::npos) break;
        size_t depth = 0, end = open;
        for (; end < t.size(); ++end) {
            if (t[end] == '{') ++depth;
            else if (t[end] == '}' && --depth == 0) break;
        }
        const std::string body = t.substr(open, end - open);
        n += body.find("simd_any") == std::string::npos && body.find("simd_ballot") == std::string::npos;
    }
    return n;
}

// The text of kernel k for a workgroup of `threads`, with or without the setting.
static std::string Text(const uint32_t* code, size_t bytes, uint32_t threads, bool real_loops, uint32_t lds_bytes = 2048) {
    gcn_runtime_info rt;
    gcn_compile_desc d;
    gcn_profile prof;
    memset(&rt, 0, sizeof(rt));
    memset(&d, 0, sizeof(d));
    gcn_profile_default_metal(&prof);
    prof.wave64_real_loops = real_loops;
    rt.hw_stage = GCN_HW_CS;
    rt.sw_stage = GCN_SW_COMPUTE;
    rt.num_allocated_vgprs = 16;
    rt.num_user_data = 6;
    rt.cs.workgroup_size[0] = threads;
    rt.cs.workgroup_size[1] = rt.cs.workgroup_size[2] = 1;
    rt.cs.shared_memory_size = lds_bytes;
    d.hw_stage = GCN_HW_CS;
    d.sw_stage = GCN_SW_COMPUTE;
    d.code = code;
    d.code_size = (uint32_t)bytes;
    d.code_addr = 0x1000;
    d.user_data[0] = 0x600000;
    d.user_data[2] = 4096;
    d.user_data[3] = 4 | (5 << 3) | (6 << 6) | (7 << 9) | (4 << 12) | (4 << 15);
    d.runtime = &rt;
    d.profile = &prof;
    d.flags = GCN_COMPILE_EMIT_MSL | GCN_COMPILE_ALLOW_NO_FOOTER;
    gcn_shader* sh = nullptr;
    char err[256] = {0};
    std::string msl;
    if (gcn_compile(&d, &sh, err, sizeof(err)) == GCN_OK && sh && gcn_shader_msl(sh)) msl = gcn_shader_msl(sh);
    else fprintf(stderr, "FAIL: compile: %s\n", sh ? gcn_shader_msl_error(sh) : err);
    if (sh) gcn_shader_destroy(sh);
    return msl;
}

// Runs a text for the 32 parameter sets p = 0, 2, .. 62 (one threadgroup each; user data 4 = p, 5 = 1024);
// out[set * 64 + lane].
static bool Run(id<MTLDevice> dev, const std::string& text, uint32_t threads, std::vector<uint32_t>& out) {
    const std::string msl = ps4gnm::AddLoopBudget(text, 1000u, false, 0);
    NSError* e = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:@(msl.c_str()) options:nil error:&e];
    if (!lib) {
        fprintf(stderr, "FAIL: msl: %s\n", e.localizedDescription.UTF8String);
        return false;
    }
    MTLComputePipelineReflection* refl = nil;
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"main0"]
                                                                       options:MTLPipelineOptionBindingInfo |
                                                                               MTLPipelineOptionBufferTypeInfo
                                                                    reflection:&refl
                                                                         error:&e];
    if (!pso) {
        fprintf(stderr, "FAIL: pipeline: %s\n", e.localizedDescription.UTF8String);
        return false;
    }
    id<MTLCommandQueue> queue = [dev newCommandQueue];
    out.assign(32 * 64, 0);
    for (uint32_t set = 0; set < 32; ++set) {
        const uint32_t p = set * 2; // even: a lane's neighbour runs the scope with it
        id<MTLBuffer> buf = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];
        memset(buf.contents, 0xFF, buf.length);
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
        [enc setComputePipelineState:pso];
        for (id<MTLBinding> b in refl.bindings) {
            if (b.type != MTLBindingTypeBuffer) continue;
            if ([b.name isEqualToString:@"push_data"]) {
                uint8_t push[1024] = {};
                MTLStructType* st = ((id<MTLBufferBinding>)b).bufferStructType;
                if (MTLStructMember* sizes = [st memberByName:@"buf_sizes"])
                    for (NSUInteger i = 0; i < sizes.arrayType.arrayLength; ++i) {
                        const uint32_t n = 4096;
                        memcpy(push + sizes.offset + 4 * i, &n, 4);
                    }
                [enc setBytes:push length:((id<MTLBufferBinding>)b).bufferDataSize atIndex:b.index];
            } else if ([b.name isEqualToString:@"srt_flatbuf"]) {
                // the flattened user data: dwords 4 and 5 are the kernel's p and the shared address
                uint32_t ud[16] = {};
                ud[4] = p;
                ud[5] = 1024u;
                [enc setBytes:ud length:sizeof(ud) atIndex:b.index];
            } else {
                [enc setBuffer:buf offset:0 atIndex:b.index];
            }
        }
        [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(threads, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) {
            fprintf(stderr, "FAIL: command buffer: %s\n", cb.error.localizedDescription.UTF8String);
            return false;
        }
        memcpy(&out[set * 64], buf.contents, 64 * 4);
    }
    return true;
}

struct Case {
    const char* name;
    Kernel k;
    const uint32_t* code;
    size_t bytes;
    size_t barriers_off, barriers_on; // threadgroup_barrier sites of the 64-thread texts
    bool split_only;                  // run with the 64-thread workgroup only
};

int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        const Case cases[] = {
            {"A real loop, merge without LDS, lane-slot write", A, kA, sizeof(kA), 8, 4, false},
            {"B loop that needs the wave", B, kB, sizeof(kB), 10, 8, false},
            {"C LDS write to one address", C, kC, sizeof(kC), 10, 6, false},
            {"D nested if with an LDS write", D, kD, sizeof(kD), 11, 7, false},
            {"E loop with a scalar result", E, kE, sizeof(kE), 8, 6, true},
        };
        int fails = 0;
        for (const Case& c : cases)
            for (uint32_t threads : {64u, 32u, 25u}) {
                if (c.split_only && threads != 64) continue;
                const std::string off = Text(c.code, c.bytes, threads, false), on = Text(c.code, c.bytes, threads, true);
                if (off.empty() || on.empty()) return 1;
                const size_t b_off = Count(off.c_str(), "threadgroup_barrier("), b_on = Count(on.c_str(), "threadgroup_barrier(");
                if (getenv("WAVE_LOOPS_PRINT")) printf("%s, %u threads: barriers %zu -> %zu\n", c.name, threads, b_off, b_on);
                if (threads <= 32 && off != on) {
                    fprintf(stderr, "FAIL: %s, %u threads: the setting changed a text the wave64 split does not touch\n", c.name, threads);
                    ++fails;
                }
                if (threads == 64 && (b_off != c.barriers_off || b_on != c.barriers_on)) {
                    fprintf(stderr, "FAIL: %s: barrier sites %zu -> %zu, want %zu -> %zu\n", c.name, b_off, b_on, c.barriers_off,
                            c.barriers_on);
                    ++fails;
                }
                std::vector<uint32_t> r_off, r_on;
                if (!Run(dev, off, threads, r_off) || !Run(dev, on, threads, r_on)) return 1;
                size_t checked = 0;
                for (uint32_t set = 0; set < 32; ++set)
                    for (uint32_t lane = 0; lane < threads; ++lane) {
                        const int64_t want = Model(c.k, lane, set * 2, threads);
                        const uint32_t a = r_off[set * 64 + lane], b = r_on[set * 64 + lane];
                        if (want < 0) continue;
                        ++checked;
                        if (a != (uint32_t)want || b != (uint32_t)want) {
                            fprintf(stderr, "FAIL: %s, %u threads, p %u, lane %u: without %u, with %u, want %lld\n", c.name,
                                    threads, set * 2, lane, a, b, (long long)want);
                            if (++fails > 8) return 1;
                        }
                    }
                printf("wave loops: %s, %u threads: %zu lanes as the GCN wave, with and without the setting\n", c.name, threads,
                       checked);
            }
        // per-lane loops: A has one with the setting, F (LDS in the loop) none; with its LDS in a storage buffer (64 KiB:
        // over Metal's 32 KiB) F is not split at all, and the setting changes nothing
        struct LoopCase {
            const char* name;
            const uint32_t* code;
            size_t bytes;
            uint32_t lds;
            size_t want_on;
        } loops[] = {{"A", kA, sizeof(kA), 2048, 1}, {"F", kF, sizeof(kF), 2048, 0}, {"F storage LDS", kF, sizeof(kF), 65536, 1}};
        for (const LoopCase& l : loops) {
            const std::string off = Text(l.code, l.bytes, 64, false, l.lds), on = Text(l.code, l.bytes, 64, true, l.lds);
            if (off.empty() || on.empty()) return 1;
            const size_t n_off = PerLaneLoops(off), n_on = PerLaneLoops(on);
            if (getenv("WAVE_LOOPS_PRINT"))
                printf("%s: per-lane loops %zu -> %zu, threadgroup LDS %s\n", l.name, n_off, n_on,
                       on.find("threadgroup spvUnsafeArray") != std::string::npos ? "yes" : "no");
            const bool storage = l.lds > 32768;
            if (storage ? off != on : (n_off != 0 || n_on != l.want_on)) {
                fprintf(stderr, "FAIL: %s: per-lane loops %zu -> %zu, want %s\n", l.name, n_off, n_on,
                        storage ? "the same text" : l.want_on ? "0 -> 1" : "0 -> 0");
                ++fails;
            }
        }
        if (fails) return 1;
        printf("wave loops: ok\n");
    }
    return 0;
}
