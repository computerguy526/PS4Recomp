// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * gnm-extract <game folder> <out folder> [--app FILE] [--rules FILE] [--limit N] [--record FILE]...
 *
 * Reads a title's shaders out of its (extracted) game files and writes what gnm-prepare compiles before
 * play: <out>/<title>.pack, the Metal texts the renderer will ask for, and <out>/pipelines.rec, the
 * pipelines it will build. Both are found by content: what is missing or guessed wrong here is compiled
 * in play as before.
 *
 * --app: the translated title, whose own code decodes compressed files (core/ps4_guest_decode.h);
 * default $PS4_GNM_APP, else "bin" of <out>/../title.json. Without it only uncompressed files are read.
 * --rules: what resources programs bind (translate.h); default shaderlists/<title>.rules.tsv beside the
 * tool or one or two folders above it. Without it the pack holds guesses, few of them right.
 * --record: a record of the title's shaders that sessions on this machine wrote (<title cache>/guest.rec,
 * ps4_gnm_guest_record.h): each recorded shader is translated again with the guest memory it read, and the
 * recorded pipelines are listed with those texts: everything play has met is in the pack exactly. The
 * report says how many of those texts the prediction from the game files had made already.
 * The translation settings come from the environment as the renderer's do (ps4_gnm_profile_env.h).
 *
 * --guest-list: a shareable shader list (guest_list.h, shaderlists/<title>.guest.list): <out>/guest.rec, the record a session
 * would have written, made from the programs found in the game files; the game prepares it before play. Without rules
 * the prediction is skipped then. --make-guest-list FILE (with --record): writes such a list of the records, checked
 * by translating every listed shader both ways.
 *
 * Exit status: 0 done, 1 an error, 2 usage, 3 no shader files found (and no list made).
 */
#include <dirent.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>

#include <algorithm>
#include <regex>
#include <set>

#include "dat1_files.h"
#include "decoder.h"
#include "game_files.h"
#include "gcn_file.h"
#include "guest_list.h"
#include "ps4_gnm_guest_record.h"
#include "ps4_gnm_loop_budget.h"
#include "ps4_gnm_profile_env.h"
#include "translate.h"

using namespace gnm_extract;

namespace {

// A shader file with an "RDSC" trailer of 12 bytes: {"RDSC", version, raw bytes |
// kind << 29}; kind 0: stored, otherwise compressed with the title's library.
bool Unpack(std::vector<uint8_t>& d, Decoder& decoder, bool* compressed) {
    *compressed = false;
    if (d.size() < 12 || memcmp(&d[d.size() - 12], "RDSC", 4)) return true; // no container: as it is
    const uint32_t word = U32(&d[d.size() - 4]), raw = word & 0x1fffffff;
    d.resize(d.size() - 12);
    if (!(word >> 29)) return true;
    *compressed = true;
    std::vector<uint8_t> out;
    if (raw > (64u << 20) || !decoder.Decode(d.data(), (uint32_t)d.size(), raw, &out)) return false;
    d.swap(out);
    return true;
}

// What kind of program a file holds, from its path: programs of one kind (a material pass, a step of a
// particle emitter, an engine effect) bind the same resources.
std::string ClassOf(const std::string& path) {
    const std::vector<std::string> dirs = Words(path, '/');
    std::string name = path.substr(path.rfind('/') + 1);
    name = name.substr(0, name.rfind('.'));
    if (!dirs.empty() && dirs[0] == "materials" && dirs.size() > 4) {
        static const std::regex pass("(.*?)_?[0-9]*(_shipping)?");
        std::smatch m;
        std::regex_match(name, m, pass);
        return "mat:" + dirs[3] + ":" + m[1].str();
    }
    if (path.rfind("particles", 0) == 0 || path.find("/particles/") != std::string::npos) {
        if (const size_t at = name.find("_shipping"); at != std::string::npos) name.erase(at, 9);
        static const std::regex emitter("emitter_[0-9]+_");
        return "part:" + std::regex_replace(name, emitter, "");
    }
    return "eng:" + (dirs.size() > 1 ? dirs[dirs.size() - 2] : "");
}

// The edits the renderer makes to a text before it compiles it (ps4_gnm_draw.mm FinalMslStr,
// ps4_gnm_rectlist.h PrepareMsl).
void Erase(std::string& s, const std::string& what) {
    for (size_t p; (p = s.find(what)) != std::string::npos;) s.erase(p, what.size());
}
void InvariantPosition(std::string& s) {
    const std::string from = "[[position]]", to = "[[position, invariant]]";
    for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size()) s.replace(at, from.size(), to);
}
std::string FinalText(std::string s, bool vertex) {
    Erase(s, "[[clang::optnone]] ");
    if (vertex) InvariantPosition(s);
    return ps4gnm::AddLoopBudget(s, ps4gnm::kShaderLoopBudget, true, Fnv(s.data(), s.size()));
}
std::string VariantText(const char* text, bool expansion) {
    std::string s = text;
    Erase(s, "[[clang::optnone]] ");
    if (expansion) InvariantPosition(s);
    return s;
}

struct File {
    std::string path;
    std::vector<uint8_t> data;
    std::vector<Program> programs;
};
struct Known { // one program, in the first file that has it
    size_t file, index;
};

class Extractor {
public:
    Extractor(const Rules& rules, FILE* pack, FILE* rec) : rules_(rules), pack_(pack), rec_(rec) {
        gcn_profile_default_metal(&profile_);
        profile_.supports_expanded_vertex_params = true; // as the renderer's (ps4_gnm_draw.mm Init)
        ps4gnm::ApplyProfileEnv(&profile_);
        gcn_msl_options_default(&msl_);
    }
    std::vector<File> files;
    size_t texts = 0, pipelines = 0, untranslated = 0, programs = 0;

    void Run(size_t limit) {
        for (size_t f = 0; f < files.size(); ++f)
            for (size_t i = 0; i < files[f].programs.size(); ++i) known_.try_emplace(files[f].programs[i].hash, Known{f, i});
        FindStrides();
        // which pixel programs each vertex program is used with, and the other way round
        std::map<uint64_t, std::set<uint64_t>> pairs;
        std::map<uint64_t, uint64_t> vertex_of;
        for (const File& f : files)
            for (size_t i = 0; i < f.programs.size(); ++i) {
                const Header h = ParseHeader(f.data.data(), f.programs[i].code);
                if (!h.ok || h.hw != GCN_HW_VS) continue;
                std::set<uint64_t>& with = pairs[f.programs[i].hash];
                if (f.programs.size() != 2 || i != 0) continue;
                const Header p = ParseHeader(f.data.data(), f.programs[1].code);
                if (!p.ok || p.hw != GCN_HW_PS) continue;
                with.insert(f.programs[1].hash);
                vertex_of.try_emplace(f.programs[1].hash, f.programs[0].hash);
            }
        const size_t total = known_.size();
        size_t done = 0;
        const auto tick = [&] {
            if (++done % 500 == 0 || done == total) printf("extract %zu %zu %zu %zu\n", done, total, texts, untranslated), fflush(stdout);
            return !limit || done < limit;
        };
        for (const auto& [hash, at] : known_) { // compute and pixel
            Job j = MakeJob(hash, at);
            if (j.header.ok && j.header.hw != GCN_HW_VS) {
                Header vh;
                if (const auto v = vertex_of.find(hash); v != vertex_of.end()) vh = HeaderOf(v->second);
                ++programs;
                bool any = false;
                const auto emit = [&](gcn_shader* s) {
                    any = true;
                    const std::string final = FinalText(s->msl, false);
                    const uint64_t text = Put(j.header.hw == GCN_HW_PS ? 2 : 3, final);
                    if (j.header.hw == GCN_HW_CS) {
                        const uint64_t key[2] = {text, ThreadsPerGroup(j.header)};
                        Pipeline(std::string((const char*)key, sizeof(key)));
                    } else {
                        gcn_shader_info in;
                        gcn_shader_get_info(s, &in);
                        pixel_[hash].push_back({text, in.vertex_param_locations, in.barycentric_inputs});
                        outputs_.try_emplace(text, PixelOutputs(final));
                        if (!vertex_of.count(hash))
                            loose_.push_back({j.cls, text, PixelOutputs(final), in.vertex_param_locations, in.barycentric_inputs});
                    }
                    gcn_shader_destroy(s);
                };
                for (const gcn_runtime_info& rt : RuntimeInfos(rules_, j.header, vh.ok ? &vh : nullptr, j.cls, profile_)) {
                    j.rt = rt;
                    j.pick.clear();
                    std::vector<Choice> choices;
                    const bool cs = j.header.hw == GCN_HW_CS;
                    if (gcn_shader* s = Translate(j, rules_, profile_, msl_, cs ? &choices : nullptr)) emit(s);
                    int tries = 0; // a kernel's next recorded resource type (ComputeTries)
                    for (const Choice& c : choices)
                        for (int t = 1; t < c.types && tries < kComputeTries; ++t, ++tries) {
                            j.pick = {{c.resource, t}};
                            if (gcn_shader* s = Translate(j, rules_, profile_, msl_, nullptr)) emit(s);
                        }
                }
                untranslated += !any;
            }
            if ((!j.header.ok || j.header.hw != GCN_HW_VS) && !tick()) return;
        }
        for (const auto& [hash, with] : pairs)
            if (with.empty()) loose_vertex_classes_.insert(ClassOf(files[known_.at(hash).file].path));
        for (const auto& [hash, with] : pairs) {
            Vertex(hash, with);
            if (!tick()) return;
        }
    }

    // The shaders of a session record, translated with the memory they read (as the renderer's PrepareGuestTexts),
    // into the pack; its pipelines with those texts into the list. Counts what the prediction had made already.
    struct RecordStats {
        size_t shaders = 0, failed = 0, texts[6] = {}, predicted[6] = {}, pipelines = 0, new_pipelines = 0;
        size_t programs = 0, programs_in_files = 0; // recorded programs; of them found in the game files
    };
    // Translates every recorded shader of c with the memory it read (as the renderer's PrepareGuestTexts) and its
    // variants; emit(shader or variant id, kind, final text). The number not translated.
    template <class Emit>
    size_t TranslateRecorded(const ps4gnm_guest::Contents& c, Emit&& emit, RecordStats* st = nullptr) {
        namespace pg = ps4gnm_guest;
        size_t failed = 0;
        std::map<pg::Id, std::vector<size_t>> by_program; // all permutations of a program, in order
        for (size_t i = 0; i < c.shaders.size(); ++i)
            if (c.shaders[i].code_addr && c.Code(c.shaders[i]))
                by_program[pg::Id{c.shaders[i].code_hash[0], c.shaders[i].code_hash[1]}].push_back(i);
        std::unordered_map<pg::Id, std::vector<const pg::Variant*>, pg::IdHash> variants;
        for (const pg::Variant& v : c.variants) variants[v.base].push_back(&v);
        for (const auto& [prog, list] : by_program) {
            if (st) {
                ++st->programs;
                if (code_.empty())
                    for (const File& f : files)
                        for (const Program& p : f.programs) code_.insert(Fnv(f.data.data() + p.code, p.bytes));
                if (const std::vector<uint8_t>* code = c.Code(c.shaders[list[0]]))
                    st->programs_in_files += code_.count(Fnv(code->data(), code->size()));
            }
            std::map<pg::Id, gcn_shader*> made;
            for (size_t i : list) {
                const pg::Shader& s = c.shaders[i];
                if (st) ++st->shaders;
                pg::Replay rp;
                rp.s = &s;
                rp.code = c.Code(s);
                gcn_compile_desc d{};
                d.hw_stage = (gcn_hw_stage)s.rt.hw_stage, d.sw_stage = (gcn_sw_stage)s.rt.sw_stage;
                d.code_addr = s.code_addr;
                memcpy(d.user_data, s.ud, sizeof(d.user_data));
                d.runtime = &s.rt, d.profile = &profile_, d.msl = &msl_;
                d.read_guest = pg::Replay::Fn, d.read_ctx = &rp;
                d.flags = GCN_COMPILE_EMIT_MSL;
                std::vector<const gcn_shader*> pool;
                for (const pg::Id& p : s.pool)
                    if (auto m = made.find(p); m != made.end()) pool.push_back(m->second);
                d.pool = pool.data();
                d.pool_count = (uint32_t)pool.size();
                gcn_shader* sh = nullptr;
                if (sigsetjmp(g_abort, 1)) { // the recompiler aborted: what it allocated is lost
                    g_translating = 0;
                    ++failed;
                    continue;
                }
                g_translating = 1;
                char err[256] = {0};
                const gcn_status r = gcn_compile(&d, &sh, err, sizeof(err));
                g_translating = 0;
                if (r != GCN_OK || !sh) {
                    if (sh) gcn_shader_destroy(sh);
                    if (++failed <= 3 && st) fprintf(stderr, "gnm-extract: record: a shader not translated (%d, %zu reads missing): %s\n", (int)r, rp.missing, err);
                    continue;
                }
                made[s.id] = sh;
                const uint32_t hw = s.rt.hw_stage;
                emit(s.id, hw == GCN_HW_PS ? 2u : hw == GCN_HW_CS ? 3u : 1u, FinalText(sh->msl, hw == GCN_HW_VS));
                if (const auto v = variants.find(s.id); v != variants.end())
                    for (const pg::Variant* x : v->second) {
                        gcn_rectlist_msl m{};
                        const gcn_status vs = x->triangles ? gcn_shader_vertex_params_msl(sh, &msl_, x->locations, x->barycentrics, &m, nullptr, 0)
                                                           : gcn_shader_rectlist_msl(sh, &msl_, &m, nullptr, 0);
                        if (vs != GCN_OK) continue;
                        emit(x->id, x->expand ? 5u : 4u, VariantText(x->expand ? m.expand_msl : m.capture_msl, x->expand));
                        gcn_rectlist_msl_free(&m);
                    }
            }
            for (auto& [id, sh] : made) gcn_shader_destroy(sh);
        }
        return failed;
    }

    RecordStats Replay(const ps4gnm_guest::Contents& c) {
        namespace pg = ps4gnm_guest;
        RecordStats st;
        std::unordered_map<pg::Id, pg::TextKey, pg::IdHash> texts;
        const auto text = [&](const pg::Id& id, uint32_t kind, const std::string& msl) {
            const bool had = put_.count({kind, Fnv(msl.data(), msl.size())});
            st.texts[kind]++;
            st.predicted[kind] += had;
            texts[id] = {Put(kind, msl), 0, (uint32_t)msl.size(), kind == 2 ? 2u : kind == 3 ? 3u : 1u};
        };
        st.failed = TranslateRecorded(c, text, &st);
        for (const pg::Pipeline& p : c.pipelines) {
            const std::string state = pg::PipelineState(p, texts);
            if (state.empty()) continue;
            ++st.pipelines;
            st.new_pipelines += !keys_.count(state);
            Pipeline(state);
        }
        return st;
    }

private:
    struct Pixel {
        uint64_t text, params;
        uint32_t barycentrics;
    };

    Header HeaderOf(uint64_t hash) {
        const Known& k = known_.at(hash);
        return ParseHeader(files[k.file].data.data(), files[k.file].programs[k.index].code);
    }
    Job MakeJob(uint64_t hash, const Known& k) {
        const File& f = files[k.file];
        const Program& p = f.programs[k.index];
        Job j{f.data.data() + p.code, f.data.size() - p.code, ClassOf(f.path), ParseHeader(f.data.data(), p.code), {}, {}, {}};
        if (const auto s = strides_.find(hash); s != strides_.end()) j.strides = s->second;
        return j;
    }

    // Compute programs' record sizes (RecordBytes). The three programs of one particle emitter share
    // their records, and each reads only some of the fields: the largest size found counts.
    void FindStrides() {
        static const std::regex emitter("(.*emitter_[0-9]+)_(spawn|update|emit)(_shipping)?\\.[a-z]+");
        const auto record = [](const std::string& step, const std::string& path) -> char {
            if (step == "emit") return path == "u0>10>20" ? 'C' : 0; // its constants are one slot lower
            if (path == "u0>10>30" || path == "u0>20>30") return 'C';
            if (path == "u0>10>50" || path == "u0>10>100" || path == "u0>20>50" || path == "u0>20>100") return 'P';
            return 0;
        };
        std::map<std::string, uint32_t> largest; // emitter + record
        for (int pass = 0; pass < 2; ++pass)
            for (const File& f : files)
                for (const Program& p : f.programs) {
                    const Header h = ParseHeader(f.data.data(), p.code);
                    if (!h.ok || h.hw != GCN_HW_CS) continue;
                    std::map<std::string, uint32_t>& s = strides_[p.hash];
                    if (!pass) s = RecordBytes(f.data.data() + p.code, p.bytes);
                    std::smatch m;
                    if (!std::regex_match(f.path, m, emitter)) continue;
                    for (auto& [path, n] : s)
                        if (const char r = record(m[2].str(), path)) {
                            uint32_t& big = largest[m[1].str() + r];
                            if (!pass) big = std::max(big, n);
                            else n = std::max(n, big);
                        }
                }
    }

    void Vertex(uint64_t hash, const std::set<uint64_t>& with) {
        Job j = MakeJob(hash, known_.at(hash));
        ++programs;
        std::map<std::pair<uint64_t, uint32_t>, std::vector<uint64_t>> expanded; // parameters read per vertex -> pixel texts
        std::vector<uint64_t> plain;
        for (uint64_t p : with)
            for (const Pixel& x : pixel_[p]) {
                if (x.params || x.barycentrics) expanded[{x.params, x.barycentrics}].push_back(x.text);
                else plain.push_back(x.text);
            }
        // a program without a pixel program in its file: the loose pixel texts it is likely drawn with
        std::vector<const Loose*> loose_plain;
        std::map<std::pair<uint64_t, uint32_t>, std::vector<const Loose*>> loose_expanded;
        const bool rectlist = with.empty() && RectListWanted(j.cls, loose_);
        if (with.empty())
            for (const Loose* p : LoosePartners(j.cls, loose_vertex_classes_, loose_)) {
                if (p->params || p->barycentrics) loose_expanded[{p->params, p->barycentrics}].push_back(p);
                else loose_plain.push_back(p);
            }
        for (const auto& [reads, pixels] : loose_expanded) expanded.try_emplace(reads);
        std::vector<gcn_shader*> made;
        for (const gcn_runtime_info& rt : RuntimeInfos(rules_, j.header, nullptr, j.cls, profile_)) {
            j.rt = rt;
            j.pick.clear();
            std::vector<Choice> choices;
            if (gcn_shader* s = Translate(j, rules_, profile_, msl_, &choices)) made.push_back(s);
            int tries = 0; // a mesh's vertex formats are the only choice with several common answers
            for (const Choice& c : choices)
                for (int t = 1; t < c.types && tries < kVertexTries; ++t, ++tries) {
                    j.pick = {{c.resource, t}};
                    if (gcn_shader* s = Translate(j, rules_, profile_, msl_, nullptr)) made.push_back(s);
                }
        }
        untranslated += made.empty();
        for (gcn_shader* s : made) {
            if (PlainVertexWanted(with.empty(), !plain.empty(), getenv("PS4_GNM_EXTRACT_PLAIN"))) {
                const uint64_t v = Put(1, FinalText(s->msl, true));
                if (with.empty()) States(j.cls, 'D', v, 0);
                for (uint64_t p : plain) States(j.cls, 'V', v, p);
                for (const Loose* p : loose_plain) SignatureStates(v, p->text, p->outputs);
            }
            for (const auto& [reads, pixels] : expanded) {
                gcn_rectlist_msl m{};
                if (gcn_shader_vertex_params_msl(s, &msl_, reads.first, reads.second, &m, nullptr, 0) != GCN_OK) continue;
                const uint64_t capture = Put(4, VariantText(m.capture_msl, false)), expand = Put(5, VariantText(m.expand_msl, true));
                gcn_rectlist_msl_free(&m);
                States(j.cls, 'C', capture, 0);
                for (uint64_t p : pixels) States(j.cls, 'X', expand, p);
                if (const auto l = loose_expanded.find(reads); l != loose_expanded.end()) {
                    SignatureStates(capture, 0, kNoPixel);
                    for (const Loose* p : l->second) SignatureStates(expand, p->text, p->outputs);
                }
            }
            // a shared vertex program (a full-screen one) also draws RectLists: their two texts, and the capture's pipelines
            gcn_rectlist_msl m{};
            if (rectlist && gcn_shader_rectlist_msl(s, &msl_, &m, nullptr, 0) == GCN_OK) {
                SignatureStates(Put(4, VariantText(m.capture_msl, false)), 0, kNoPixel);
                Put(5, VariantText(m.expand_msl, true));
                gcn_rectlist_msl_free(&m);
            }
            gcn_shader_destroy(s);
        }
    }

    // A text into the pack, once; its hash.
    uint64_t Put(uint32_t kind, const std::string& s) {
        const uint64_t h = Fnv(s.data(), s.size());
        if (!s.empty() && put_.insert({kind, h}).second) {
            const uint32_t head[3] = {0x4c534d50u, kind, (uint32_t)s.size()}; // ps4_gnm_prepare.h
            fwrite(head, 4, 3, pack_);
            fwrite(s.data(), 1, s.size(), pack_);
            ++texts;
        }
        return h;
    }
    void Pipeline(const std::string& key) {
        if (!keys_.insert(key).second) return;
        const uint32_t n = (uint32_t)key.size();
        fwrite(&n, 4, 1, rec_);
        fwrite(key.data(), 1, n, rec_);
        ++pipelines;
    }
    // The pipelines of a vertex text with a pixel text (0: none), in the states recorded pipelines with pixel texts that
    // write the same outputs (kNoPixel: none) have most often (rules 'S', SignatureStateCount of them).
    void SignatureStates(uint64_t vertex, uint64_t pixel, const std::string& outputs) {
        const uint64_t shaders[2] = {vertex, pixel};
        for (const std::string& state : StatesFor(rules_, outputs, signature_states_))
            if (outputs == kNoPixel || StateFits(state, outputs)) Pipeline(std::string((const char*)shaders, sizeof(shaders)) + state);
    }
    // The pipelines of two texts, in the states recorded ones of this kind of program have that fit the pixel text's
    // outputs (FittingStates).
    void States(const std::string& cls, char use, uint64_t vertex, uint64_t pixel) {
        const auto* states = rules_.Find('P', cls + "|" + use);
        std::vector<std::string> bytes;
        for (const std::string& hex : states ? *states : std::vector<std::string>{}) bytes.push_back(Unhex(hex));
        const auto o = pixel ? outputs_.find(pixel) : outputs_.end();
        const uint64_t shaders[2] = {vertex, pixel};
        for (const std::string& state : FittingStates(rules_, bytes, o == outputs_.end() ? std::string() : o->second))
            Pipeline(std::string((const char*)shaders, sizeof(shaders)) + state);
    }

    static constexpr int kVertexTries = 5;
    const size_t signature_states_ = SignatureStateCount(getenv("PS4_GNM_EXTRACT_STATES"));
    const Rules& rules_;
    FILE *pack_, *rec_;
    gcn_profile profile_;
    gcn_msl_options msl_;
    std::map<uint64_t, Known> known_;
    std::map<uint64_t, std::map<std::string, uint32_t>> strides_;
    std::map<uint64_t, std::vector<Pixel>> pixel_;
    std::unordered_map<uint64_t, std::string> outputs_; // PixelOutputs of each pixel text
    std::vector<Loose> loose_;                   // texts of pixel programs without a vertex program in their file
    std::set<std::string> loose_vertex_classes_; // classes of vertex programs without a pixel program in their file
    std::set<std::pair<uint32_t, uint64_t>> put_;
    std::set<uint64_t> code_; // hashes of the game files' programs' code (Replay)
    std::set<std::string> keys_;
};

void Walk(const std::string& dir, int depth, std::vector<std::string>* out) {
    DIR* d = depth < 8 ? opendir(dir.c_str()) : nullptr;
    if (!d) return;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        const std::string p = dir + "/" + e->d_name;
        struct stat st;
        if (stat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) Walk(p, depth + 1, out);
        else out->push_back(p);
    }
    closedir(d);
}

bool EndsWith(const std::string& s, const char* e) {
    const size_t n = strlen(e);
    return s.size() >= n && !s.compare(s.size() - n, n, e);
}

// TITLE_ID of sce_sys/param.sfo, else the one in the folder's path; "shaders" without either.
std::string TitleOf(const std::string& game) {
    static const std::regex id("CUSA[0-9]{5}");
    std::smatch m;
    std::ifstream f(game + "/sce_sys/param.sfo", std::ios::binary);
    for (const std::string& s : {std::string((std::istreambuf_iterator<char>(f)), {}), game})
        if (std::regex_search(s, m, id)) return m.str();
    return "shaders";
}

std::string FindRules(const std::string& title) {
    char self[4096];
    uint32_t n = sizeof(self);
    if (_NSGetExecutablePath(self, &n) != 0) return "";
    std::string dir = self;
    for (int up = 0; up < 3; ++up) {
        dir = dir.substr(0, dir.rfind('/'));
        const std::string p = dir + "/shaderlists/" + title + ".rules.tsv";
        if (access(p.c_str(), R_OK) == 0) return p;
    }
    return "";
}

std::string AppOf(const std::string& out) {
    if (const char* e = getenv("PS4_GNM_APP")) return e;
    std::ifstream f(out + "/../title.json");
    const std::string s((std::istreambuf_iterator<char>(f)), {});
    static const std::regex bin("\"bin\"\\s*:\\s*\"([^\"]+)\"");
    std::smatch m;
    return std::regex_search(s, m, bin) ? m[1].str() : "";
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> dirs;
    std::string app, rules_file, guest_list, make_list;
    std::vector<std::string> records;
    size_t limit = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a.rfind("--", 0) != 0) dirs.push_back(a);
        else if (i + 1 == argc) return fprintf(stderr, "gnm-extract: %s needs a value\n", argv[i]), 2;
        else if (a == "--app") app = argv[++i];
        else if (a == "--rules") rules_file = argv[++i];
        else if (a == "--limit") limit = (size_t)atoll(argv[++i]);
        else if (a == "--record") records.push_back(argv[++i]);
        else if (a == "--guest-list") guest_list = argv[++i];
        else if (a == "--make-guest-list") make_list = argv[++i];
        else return fprintf(stderr, "gnm-extract: unknown option %s\n", argv[i]), 2;
    }
    if (dirs.size() != 2)
        return fprintf(stderr, "usage: gnm-extract <game folder> <out folder> [--app FILE] [--rules FILE] [--limit N] [--record FILE]... "
                               "[--guest-list FILE] [--make-guest-list FILE]\n"), 2;
    if (!make_list.empty() && records.empty()) return fprintf(stderr, "gnm-extract: --make-guest-list needs --record\n"), 2;
    const std::string title = TitleOf(dirs[0]);
    if (app.empty()) app = AppOf(dirs[1]);
    if (rules_file.empty()) rules_file = FindRules(title);
    Rules rules;
    const bool have_rules = rules.Load(rules_file);
    // the prediction from the game files: with rules, or when there is nothing better (a shader list names exactly
    // what play met; guesses without rules are mostly wrong and would cost minutes and hundreds of MB)
    const bool predict = make_list.empty() && (have_rules || guest_list.empty());
    if (!have_rules && predict) fprintf(stderr, "gnm-extract: no rules for %s: most texts will be guesses\n", title.c_str());
    gnm_extract::GuestList list;
    if (!guest_list.empty()) {
        std::ifstream f(guest_list, std::ios::binary);
        const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), {});
        std::string why;
        if (!ReadList(b.data(), b.size(), &list, &why))
            return fprintf(stderr, "gnm-extract: cannot read the shader list %s: %s\n", guest_list.c_str(), why.c_str()), 1;
    }
    Decoder decoder;
    if (!decoder.Start(app)) fprintf(stderr, "gnm-extract: no decoder (%s): compressed files are skipped\n", app.empty() ? "the title is not built" : app.c_str());

    mkdir(dirs[1].c_str(), 0755);
    const std::string pack = dirs[1] + "/" + title + ".pack", rec = dirs[1] + "/pipelines.rec", guest = dirs[1] + "/guest.rec";
    FILE *pf = fopen((pack + ".tmp").c_str(), "wb"), *rf = fopen((rec + ".tmp").c_str(), "wb");
    if (!pf || !rf) return perror(dirs[1].c_str()), 1;
    Extractor x(rules, pf, rf);
    size_t refused = 0, damaged = 0, dat1_spans = 0, dat1_unread = 0;
    std::set<uint64_t> seen; // programs of asset archive spans read so far
    const auto add = [&](const std::string& path, std::vector<uint8_t>& data, bool dedupe) {
        bool compressed;
        if (!Unpack(data, decoder, &compressed)) return (void)++refused;
        File f{path, {}, FindPrograms(data.data(), data.size())};
        size_t fresh = 0; // one program sits in many spans of an asset archive: a span adds only new ones
        for (const Program& p : f.programs) fresh += seen.insert(p.hash).second;
        if (f.programs.empty() || (dedupe && !fresh)) return;
        f.data.swap(data);
        x.files.push_back(std::move(f));
    };
    std::vector<std::string> all;
    Walk(dirs[0], 0, &all);
    std::sort(all.begin(), all.end());
    for (const std::string& file : all) {
        std::vector<uint8_t> data;
        if (EndsWith(file, ".psarc")) {
            Psarc a;
            if (!a.Open(file)) {
                ++damaged;
                continue;
            }
            // a debug and a shipping build of each shader: the game loads the second
            bool shipping = false;
            for (const Psarc::Entry& e : a.Entries()) shipping |= EndsWith(e.path, "_shipping.csdr");
            for (const Psarc::Entry& e : a.Entries()) {
                if (!EndsWith(e.path, shipping ? "_shipping.csdr" : ".csdr")) continue;
                if (a.Read(e, &data)) add(e.path, data, false);
                else ++damaged;
            }
        } else if (EndsWith(file, ".csdr") || EndsWith(file, ".sb")) {
            std::ifstream f(file, std::ios::binary);
            data.assign((std::istreambuf_iterator<char>(f)), {});
            add(file.substr(dirs[0].size() + 1), data, false);
        }
    }
    // an engine's own programs may sit in its executable: for a list (no rules predict them)
    const auto read_eboot = [&] {
        std::ifstream f(dirs[0] + "/eboot.bin", std::ios::binary);
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), {});
        if (!data.empty()) add("eboot.bin", data, false);
    };
    if (!predict) read_eboot();
    // Insomniac-style asset archives (asset_archive/toc + LZ4 spans; dat1_files.h)
    Dat1Archives dat1;
    if (dat1.Open(dirs[0])) {
        std::vector<Dat1Archives::Span> order = dat1.Spans();
        std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.archive != b.archive ? a.archive < b.archive : a.offset < b.offset; });
        order.erase(std::unique(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.archive == b.archive && a.offset == b.offset; }), order.end());
        const auto name = [&](const Dat1Archives::Span& sp) { return "dat1/" + dat1.ArchiveName(sp.archive) + "@" + std::to_string(sp.offset); };
        const auto read = [&](const std::set<std::string>* only) {
            for (const Dat1Archives::Span& sp : order) {
                std::vector<uint8_t> data;
                if (only && !only->count(name(sp))) continue;
                ++dat1_spans;
                if (!dat1.Read(sp, &data)) {
                    ++dat1_unread;
                    continue;
                }
                add(name(sp), data, true);
            }
        };
        // a list says where its programs are: those spans first, all of them only if a program is still missing
        bool all_found = false;
        if (!list.hints.empty() && make_list.empty() && !predict) {
            const std::set<std::string> hinted(list.hints.begin(), list.hints.end());
            read(&hinted);
            all_found = true;
            for (const ps4gnm_guest::Shader& s : list.contents.shaders) all_found &= seen.count(s.code_hash[0]) > 0;
            printf("gnm-extract: asset_archive: %zu listed spans read, %s\n", dat1_spans, all_found ? "every listed program found" : "programs missing: reading all");
        }
        if (!all_found) read(nullptr);
        printf("gnm-extract: asset_archive: %zu spans, %zu not readable (archives missing or other formats)\n", dat1_spans, dat1_unread);
    }
    decoder.Stop();
    gcn_set_log_level(5);
    CatchAborts();
    if (predict) x.Run(limit);
    if (predict && !guest_list.empty()) read_eboot(); // after the prediction, which does not know them
    // programs of the game files by the renderer's key (code_hash[0])
    std::unordered_map<uint64_t, std::pair<size_t, size_t>> program_at; // file, program
    for (size_t f = 0; f < x.files.size(); ++f)
        for (size_t i = 0; i < x.files[f].programs.size(); ++i) program_at.try_emplace(x.files[f].programs[i].hash, f, i);
    const auto find = [&](uint64_t hash, gnm_extract::Located* loc) {
        const auto it = program_at.find(hash);
        if (it == program_at.end()) return false;
        const File& f = x.files[it->second.first];
        *loc = {f.data.data(), f.data.size(), f.programs[it->second.second].code};
        return true;
    };
    if (!make_list.empty()) { // a shareable list of the records (guest_list.h), checked: it translates as the records do
        namespace pg = ps4gnm_guest;
        pg::Contents c;
        for (const std::string& r : records)
            if (!pg::Load(r, &c)) fprintf(stderr, "gnm-extract: cannot read the record %s\n", r.c_str());
        size_t no_program = 0, no_code = 0, refused_code = 0, differ = 0, blanked = 0;
        std::set<std::string> hints;
        std::map<std::string, size_t> why;
        for (const pg::Shader& s : c.shaders) {
            const std::vector<uint8_t>* code = c.Code(s);
            gnm_extract::Located loc;
            if (!code || !s.code_addr) {
                ++no_code;
                continue;
            }
            if (!find(s.code_hash[0], &loc) || loc.at + code->size() > loc.size || memcmp(loc.file + loc.at, code->data(), code->size())) {
                ++no_program;
                continue;
            }
            gnm_extract::Recipe r;
            r.code_len = (uint32_t)code->size();
            r.code_addr = s.code_addr;
            memcpy(r.ud, s.ud, sizeof(r.ud));
            bool ok = true;
            std::string w;
            for (const pg::Span& sp : s.reads) {
                gnm_extract::SpanRecipe sr;
                if (!(ok = Classify(sp, s.code_addr, loc.file, loc.size, loc.at, &sr, &w))) break;
                if (!w.empty()) ++blanked, w.clear();
                r.spans.push_back(std::move(sr));
            }
            if (!ok) {
                ++refused_code;
                ++why[w];
                if (getenv("GNM_LIST_WHY") && refused_code <= 12) { // the pieces of the span that was refused
                    fprintf(stderr, "list: left out: stage %u, code %llx +%u, span %llx +%zu:", s.rt.hw_stage, (unsigned long long)s.code_addr,
                            s.code_size, (unsigned long long)s.reads[r.spans.size()].addr, s.reads[r.spans.size()].bytes.size());
                    gnm_extract::SpanRecipe sr;
                    std::string w2;
                    Classify(s.reads[r.spans.size()], s.code_addr, loc.file, loc.size, loc.at, &sr, &w2);
                    for (const auto& p : sr.pieces) {
                        fprintf(stderr, " %c@%u+%u", p.kind, p.off, p.len);
                        for (size_t k = 0; p.kind == 'S' && k + 4 <= p.bytes.size() && k < 64; k += 4) fprintf(stderr, " %08x", U32(&p.bytes[k]));
                    }
                    fprintf(stderr, "\n");
                }
                continue;
            }
            list.recipes[s.id] = std::move(r);
            hints.insert(x.files[program_at.at(s.code_hash[0]).first].path);
        }
        // the check: every listed shader made again from the game files translates to the text its record makes
        list.contents = c;
        list.contents.code.clear();
        const auto keep_listed = [&] {
            pg::Contents k = list.contents;
            k.shaders.clear();
            k.shader_at.clear();
            for (const pg::Shader& s : list.contents.shaders)
                if (list.recipes.count(s.id)) k.shader_at[s.id] = k.shaders.size(), k.shaders.push_back(s);
            for (pg::Shader& s : k.shaders) s.reads.clear();
            list.contents = std::move(k);
        };
        keep_listed();
        size_t made = 0, missing = 0;
        const pg::Contents again = gnm_extract::Rehydrate(list, find, &made, &missing);
        std::map<pg::Id, uint64_t> want, got;
        const size_t failed_rec = x.TranslateRecorded(c, [&](const pg::Id& id, uint32_t kind, const std::string& t) { want[id] = Fnv(t.data(), t.size(), kind); });
        const size_t failed_again = x.TranslateRecorded(again, [&](const pg::Id& id, uint32_t kind, const std::string& t) { got[id] = Fnv(t.data(), t.size(), kind); });
        for (const pg::Shader& s : again.shaders) {
            const auto a = want.find(s.id), b = got.find(s.id);
            if (a == want.end() ? b != got.end() : b == got.end() || a->second != b->second) {
                ++differ;
                list.recipes.erase(s.id);
            }
        }
        keep_listed();
        list.hints.assign(hints.begin(), hints.end());
        const std::vector<uint8_t> out = gnm_extract::WriteList(list);
        std::ofstream o(make_list, std::ios::binary);
        o.write((const char*)out.data(), (std::streamsize)out.size());
        size_t state = 0, fetch = 0, file_bytes = 0;
        for (const auto& [id, r] : list.recipes)
            for (const auto& sp : r.spans)
                for (const auto& p : sp.pieces) state += p.kind == 'S' ? p.len : 0, fetch += p.kind == 'L', file_bytes += p.kind == 'F' ? p.len : 0;
        printf("gnm-extract: list: %zu of %zu recorded shaders listed (%zu without program, %zu programs not in the game files, %zu with code "
               "outside their file, %zu translate otherwise), %zu pipelines, %zu variants, %zu hints; %zu state bytes, %zu fetch layouts, %zu "
               "file bytes, %zu spans with neighbouring code as zeros; records not translated %zu, made again not translated %zu; %zu bytes\n",
               list.recipes.size(), c.shaders.size(), no_code, no_program, refused_code, differ, list.contents.pipelines.size(),
               list.contents.variants.size(), list.hints.size(), state, fetch, file_bytes, blanked, failed_rec, failed_again, out.size());
        for (const auto& [w, n] : why) printf("gnm-extract: list: left out %zu: %s\n", n, w.c_str());
        fclose(pf), fclose(rf);
        remove((pack + ".tmp").c_str());
        remove((rec + ".tmp").c_str());
        return o.good() ? 0 : 1;
    }
    bool listed = false;
    if (!guest_list.empty()) { // the record a session would have written, from the player's own game files
        size_t made = 0, missing = 0;
        const ps4gnm_guest::Contents c = gnm_extract::Rehydrate(list, find, &made, &missing);
        const std::vector<uint8_t> b = ps4gnm_guest::Serialize(c);
        std::ofstream o(guest + ".tmp", std::ios::binary);
        o.write((const char*)b.data(), (std::streamsize)b.size());
        listed = o.good() && made > 0;
        o.close();
        if (listed) listed = rename((guest + ".tmp").c_str(), guest.c_str()) == 0;
        else remove((guest + ".tmp").c_str());
        printf("gnm-extract: list: %zu of %zu shaders made from the game files (%zu not found), %zu pipelines\n", made, list.contents.shaders.size(),
               missing, c.pipelines.size());
    }
    if (!records.empty()) {
        ps4gnm_guest::Contents c;
        for (const std::string& r : records)
            if (!ps4gnm_guest::Load(r, &c)) fprintf(stderr, "gnm-extract: cannot read the record %s\n", r.c_str());
        const auto st = x.Replay(c);
        static const char* const kKind[6] = {"", "vertex", "pixel", "compute", "capture", "expansion"};
        printf("gnm-extract: record: %zu shaders (%zu not translated) of %zu programs (%zu of them in the game files), %zu pipelines "
               "(%zu not in the list before)\n", st.shaders, st.failed, st.programs, st.programs_in_files, st.pipelines, st.new_pipelines);
        for (int k = 1; k < 6; ++k)
            if (st.texts[k]) printf("gnm-extract: record: %s texts %zu, made from the game files already %zu\n", kKind[k], st.texts[k], st.predicted[k]);
    }
    const bool ok = fclose(pf) == 0 && fclose(rf) == 0;
    printf("gnm-extract: %s: %zu shader files (%zu compressed ones not readable, %zu damaged), %zu programs, %zu not translated; "
           "%zu texts, %zu pipelines\n", title.c_str(), x.files.size(), refused, damaged, x.programs, x.untranslated, x.texts, x.pipelines);
    if (!ok || !x.texts) { // no pack made: a pack and list of an earlier run stay as they are
        remove((pack + ".tmp").c_str());
        remove((rec + ".tmp").c_str());
        return !ok ? (perror(pack.c_str()), 1) : listed ? 0 : 3;
    }
    if (rename((pack + ".tmp").c_str(), pack.c_str()) != 0 || rename((rec + ".tmp").c_str(), rec.c_str()) != 0)
        return perror(pack.c_str()), 1;
    return 0;
}
