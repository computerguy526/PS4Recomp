// SPDX-License-Identifier: GPL-2.0-or-later
// gnm-tess-sets: the recorded tessellation sets of a title's guest.rec (ps4_gnm_guest_record.h, kTessSet)
// translated again offline, as PrepareTessSets does before play: LS, HS and domain shader from the recorded
// programs and memory, then gcn_compile_tess_shaders_msl. One line per set (state of each stage, result) and a
// summary; exit 1 if a set fails.
//   gnm-tess-sets <guest.rec> [--dump <dir>]   --dump: each failing set's HS/DS program bytes (for gcn_dis)
// A failing set whose programs (LS, HS, DS hashes) also appear in a set that translates is tried once more with
// that twin's tessellation state (rt.ls, rt.tcs, rt.tes) and its own user data and memory: "translates with the
// twin's state" means the record lacks state (written before the stages kept it), not that the translator
// lacks a pattern.
// Build: tools/tess_sets_unit.sh (links the recompiler's library, scripts/build.sh).
#import <Foundation/Foundation.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>

#include "gcn_recompiler.h"
#include "ps4_gnm_guest_record.h"

namespace pg = ps4gnm_guest;

static std::string StageState(const pg::Shader* s, int i) {
    const char* n = i == 0 ? "LS" : i == 1 ? "HS" : "DS";
    if (!s) return std::string(" ") + n + " none";
    char b[256];
    snprintf(b, sizeof(b), " %s 0x%llx prog %016llx tcs(cp %u thr %u type %u offchip %d) tes(type %u topo %u part %u)", n,
             (unsigned long long)s->code_addr, (unsigned long long)s->code_hash[0], s->rt.tcs.num_input_control_points,
             s->rt.tcs.num_threads, s->rt.tcs.tess_type, (int)s->rt.tcs.offchip_lds_enable, s->rt.tes.tess_type,
             s->rt.tes.tess_topology, s->rt.tes.tess_partitioning);
    return b;
}

int main(int argc, char** argv) {
    if (argc < 2) return fprintf(stderr, "usage: gnm-tess-sets <guest.rec> [--dump <dir>]\n"), 2;
    std::string dump;
    for (int i = 2; i + 1 < argc; i += 2)
        if (!strcmp(argv[i], "--dump")) dump = argv[i + 1];
    pg::Contents c;
    if (!pg::Load(argv[1], &c)) return fprintf(stderr, "cannot read %s\n", argv[1]), 2;
    std::unordered_map<pg::Id, const pg::Shader*, pg::IdHash> by_id;
    for (const pg::Shader& s : c.shaders) by_id[s.id] = &s;
    gcn_msl_options msl;
    gcn_msl_options_default(&msl);
    size_t sets = 0, failed = 0;
    std::map<std::string, size_t> reasons;
    // one set: "" or why it fails; tcs/tes (optional): the tessellation state to translate each stage with
    const auto translate = [&](const pg::Shader* const ss[3], const gcn_runtime_info* state[3]) -> std::string {
        gcn_shader* sh[3] = {nullptr, nullptr, nullptr};
        std::string why;
        for (int i = 0; i < 3 && why.empty(); ++i) {
            const pg::Shader* s = ss[i];
            if (!s || !s->code_addr || !c.Code(*s) || !pg::TessCovered(s->rt.hw_stage, s->rt.sw_stage)) {
                why = "stage " + std::to_string(i) + (!s ? ": no shader record" : !c.Code(*s) ? ": no program" : ": not a tessellation stage");
                break;
            }
            gcn_runtime_info rt = s->rt;
            if (state && state[i]) {
                rt.ls = state[i]->ls; // the LS's stride
                rt.tcs = state[i]->tcs;
                rt.tes = state[i]->tes;
            }
            pg::Replay rp;
            rp.s = s;
            rp.code = c.Code(*s);
            gcn_compile_desc d{};
            d.hw_stage = rt.hw_stage;
            d.sw_stage = rt.sw_stage;
            d.code_addr = s->code_addr;
            memcpy(d.user_data, s->ud, sizeof(d.user_data));
            d.runtime = &rt;
            d.read_guest = pg::Replay::Fn;
            d.read_ctx = &rp;
            d.msl = &msl;
            char err[512] = {0};
            if (gcn_compile(&d, &sh[i], err, sizeof(err)) != GCN_OK || !sh[i]) why = "stage " + std::to_string(i) + " translation: " + err;
        }
        GcnTessShaderSet t{};
        if (why.empty() && !gcn_compile_tess_shaders_msl(sh[0], sh[1], sh[2], &msl, &t))
            why = std::string("set: ") + (t.error ? t.error : "unknown");
        gcn_free_tess_shaders_msl(&t);
        for (gcn_shader* x : sh)
            if (x) gcn_shader_destroy(x);
        return why;
    };
    const auto programs = [](const pg::Shader* const ss[3]) {
        std::string k;
        for (int i = 0; i < 3; ++i)
            if (ss[i]) k.append((const char*)ss[i]->code_hash, 16);
        return k;
    };
    struct Set {
        const pg::Pipeline* p;
        uint8_t mode;
        const pg::Shader* ss[3];
        std::string why;
    };
    std::vector<Set> all;
    std::map<std::string, size_t> good; // programs -> a set that translates
    for (const pg::Pipeline& p : c.pipelines) {
        pg::Id ids[3];
        uint8_t mode = 0;
        if (!pg::ParseTessSet(p, &ids[0], &ids[1], &ids[2], &mode)) continue;
        ++sets;
        Set e{&p, mode, {nullptr, nullptr, nullptr}, {}};
        for (int i = 0; i < 3; ++i) {
            auto it = by_id.find(ids[i]);
            e.ss[i] = it == by_id.end() ? nullptr : it->second;
        }
        e.why = translate(e.ss, nullptr);
        if (e.why.empty()) good.emplace(programs(e.ss), all.size());
        all.push_back(e);
    }
    size_t twin_ok = 0, no_twin = 0;
    for (const Set& e : all) {
        const pg::Pipeline& p = *e.p;
        const uint8_t mode = e.mode;
        const pg::Shader* const* ss = e.ss;
        std::string why = e.why;
        if (!why.empty()) {
            auto g = good.find(programs(ss));
            if (g == good.end()) {
                ++no_twin;
                why += " [no twin with the same programs]";
            } else {
                const gcn_runtime_info* state[3];
                for (int i = 0; i < 3; ++i) state[i] = &all[g->second].ss[i]->rt;
                const std::string again = translate(ss, state);
                if (again.empty()) {
                    ++twin_ok;
                    why += " [translates with the state of twin set " + std::to_string(all[g->second].p->id.a) + ": record without state]";
                } else {
                    ++no_twin;
                    why += " [with the twin's state too: " + again + "]";
                }
            }
        }
        std::string st;
        for (int i = 0; i < 3; ++i) st += StageState(ss[i], i);
        printf("set %016llx mode %u%s: %s\n", (unsigned long long)p.id.a, mode, st.c_str(), why.empty() ? "ok" : why.c_str());
        if (!why.empty()) {
            ++failed;
            reasons[e.why.substr(0, 60)]++;
            if (!dump.empty()) {
                for (int i = 1; i < 3; ++i) {
                    if (!ss[i] || !c.Code(*ss[i])) continue;
                    char name[512];
                    snprintf(name, sizeof(name), "%s/%s_%016llx.bin", dump.c_str(), i == 1 ? "hs" : "ds",
                             (unsigned long long)ss[i]->code_hash[0]);
                    if (FILE* f = fopen(name, "wb")) {
                        fwrite(c.Code(*ss[i])->data(), 1, c.Code(*ss[i])->size(), f);
                        fclose(f);
                    }
                }
            }
        }
    }
    printf("sets=%zu failed=%zu translate_with_twin_state=%zu other=%zu\n", sets, failed, twin_ok, no_twin);
    for (const auto& [r, n] : reasons) printf("  %zux %s\n", n, r.c_str());
    return no_twin ? 1 : 0; // a set that does not translate even with complete state: a translator gap
}
