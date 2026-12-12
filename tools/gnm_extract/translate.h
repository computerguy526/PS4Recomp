// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * gnm-extract: translating a program that has not been drawn with.
 *
 * The recompiler specializes a program on the resources its draw binds, which it reads through a
 * callback. Here it gets a made-up memory in which every 8-byte slot reads as a pointer to a region of
 * its own, so a first translation's resource table says where each descriptor is read from, its path
 * ("u0>18>b0": the pointer in user SGPR 0, +0x18, +0xb0); a second one gets chosen descriptors there.
 * The choices come from a rule table per title (shaderlists/<title>.rules.tsv): what recorded play
 * bound at that path in that kind of program. A wrong choice makes a text the game never asks for.
 *
 * Rule table lines, keys as FNV-1a of the key's text, so that the table holds no names:
 *   R <key> <type>:<count> ...   key "I|<class>|<path>|<flags>" (image) or "B|..." (buffer); then with
 *                                 "hw<stage>" for the class; then "I|<flags>"
 *   C <key> <hex> ...            class of a pixel program -> gcn_color_buffer[8]
 *   V <key> <0|1> ...            class of a vertex program -> clip_disable
 *   P <key> <hex> ...            "<class>|<X|C|V|D>" -> pipeline state (ps4_gnm_pipeline_state.h, after
 *                                 the two hashes)
 *   S <key> <hex> ...            PixelOutputs of a pixel text -> pipeline states, most frequent first
 * A type is t<image type>[i][g]... for an image, s<stride>[m..][f<data>.<number>.<swizzle>] for a buffer.
 */
#pragma once

#include <algorithm>
#include <csetjmp>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "api/gcn_shader_internal.h"
#include "gcn_file.h"
#include "gcn_recompiler.h"

namespace gnm_extract {

inline std::vector<std::string> Words(const std::string& s, char sep = ' ') {
    std::vector<std::string> v;
    std::istringstream in(s);
    for (std::string w; std::getline(in, w, sep);)
        if (!w.empty()) v.push_back(w);
    return v;
}
inline std::string Unhex(const std::string& h) {
    std::string o;
    for (size_t i = 0; i + 1 < h.size(); i += 2) o += (char)strtoul(h.substr(i, 2).c_str(), nullptr, 16);
    return o;
}

struct Rules {
    std::map<char, std::unordered_map<uint64_t, std::vector<std::string>>> table;
    bool Load(const std::string& file) {
        std::ifstream f(file);
        for (std::string l; std::getline(f, l);) {
            const std::vector<std::string> w = Words(l, '\t');
            if (w.size() == 3 && w[0].size() == 1) table[w[0][0]][strtoull(w[1].c_str(), nullptr, 16)] = Words(w[2]);
        }
        return !table.empty();
    }
    const std::vector<std::string>* Find(char kind, const std::string& key) const {
        const auto t = table.find(kind);
        if (t == table.end()) return nullptr;
        const auto it = t->second.find(Fnv(key.data(), key.size()));
        return it == t->second.end() ? nullptr : &it->second;
    }
    // The types seen for a resource, most frequent first, from the most specific rule that has any.
    std::vector<std::string> Types(char kind, const std::string& cls, uint32_t hw, const std::string& path,
                                   const std::string& flags) const {
        const std::string k(1, kind);
        for (const std::string& key : {k + "|" + cls + "|" + path + "|" + flags,
                                       k + "|hw" + std::to_string(hw) + "|" + path + "|" + flags, k + "|" + flags})
            if (const auto* v = Find('R', key)) {
                std::vector<std::string> out;
                for (const std::string& t : *v) out.push_back(t.substr(0, t.rfind(':')));
                return out;
            }
        return {};
    }
};

// The made-up memory of one translation.
class Memory {
public:
    static constexpr uint64_t kCode = 0x40000000, kRegions = 0x100000000ull;
    Memory(const uint8_t* code, size_t n) : code_(code), n_(n) {}

    uint32_t Dword(uint64_t a) {
        if (auto it = set_.find(a); it != set_.end()) return it->second;
        const auto [it, made] = region_.try_emplace(a & ~7ull, (uint32_t)slot_.size());
        if (made) slot_.push_back(a & ~7ull);
        const uint64_t base = kRegions + (uint64_t)it->second * 0x10000;
        return a & 4 ? (uint32_t)(base >> 32) : (uint32_t)base;
    }
    bool Set(uint64_t a, uint32_t v) {
        const auto [it, made] = set_.try_emplace(a, v);
        if (!made && it->second == v) return false;
        it->second = v;
        return true;
    }
    void UserData(uint32_t ud[16]) {
        for (uint32_t i = 0; i < 16; ++i) ud[i] = Dword(i * 4); // user SGPRs: slots at 0..63
    }
    static bool Read(void* self, uint64_t a, void* dst, uint64_t n) {
        Memory* m = (Memory*)self;
        uint8_t* out = (uint8_t*)dst;
        if (a >= kCode && a < kCode + 0x1000000) {
            for (uint64_t i = 0; i < n; ++i) out[i] = a + i - kCode < m->n_ ? m->code_[a + i - kCode] : 0;
            return true;
        }
        if (a < kRegions) return false;
        for (uint64_t i = 0; i < n; ++i) {
            const uint32_t v = m->Dword((a + i) & ~3ull);
            out[i] = (uint8_t)(v >> ((a + i) & 3) * 8);
        }
        return true;
    }
    // Where the dword of the flattened user data was read from; ~0 if its value is no slot's.
    uint64_t Source(const std::vector<uint32_t>& flat, uint32_t at) const {
        if (at < 16) return at * 4;
        if (at >= flat.size()) return ~0ull;
        const uint32_t v = flat[at], id = v >> 16;
        return !(v & 0xffff) && id && id < slot_.size() ? slot_[id] : ~0ull;
    }
    std::string Path(uint64_t a) const {
        if (a == ~0ull) return "?";
        char b[32];
        if (a < 64) return snprintf(b, sizeof(b), "u%llu", (unsigned long long)(a / 4)), b;
        const uint32_t id = (uint32_t)((a - kRegions) >> 16);
        snprintf(b, sizeof(b), ">%llx", (unsigned long long)((a - kRegions) & 0xffff));
        return (id < slot_.size() ? Path(slot_[id]) : "?") + b;
    }

private:
    const uint8_t* code_;
    size_t n_;
    std::unordered_map<uint64_t, uint32_t> set_, region_;
    std::vector<uint64_t> slot_{0};
};

// The recompiler calls abort() on some combinations of resource types its callers never make.
inline sigjmp_buf g_abort;
inline volatile sig_atomic_t g_translating = 0;
inline void OnAbort(int sig) {
    if (g_translating) siglongjmp(g_abort, 1);
    signal(sig, SIG_DFL);
}
inline void CatchAborts() {
    struct sigaction a {};
    a.sa_handler = OnAbort;
    a.sa_flags = SA_NODEFER;
    for (int s : {SIGABRT, SIGSEGV, SIGBUS}) sigaction(s, &a, nullptr);
}

inline AmdGpu::Image MakeImage(const std::string& type, const Shader::ImageResource& r, uint32_t index) {
    AmdGpu::Image t = AmdGpu::Image::Null(false);
    char* q = const_cast<char*>(type.c_str()) + 1;
    const uint32_t kind = (uint32_t)strtoul(q, &q, 10);
    bool integer = false, srgb = false;
    std::string swizzle;
    for (; *q; ++q) {
        if (*q == 'i') integer = true;
        else if (*q == 'g') srgb = true;
        else if (*q == 'n') t.last_level = strtoul(q + 1, nullptr, 10) - 1, q += strlen(q) - 1;
        else if (isdigit((unsigned char)*q)) swizzle += *q;
    }
    t.base_address = 0x1000 + index;
    t.type = r.post_op == Shader::SharpFetchPostOp::ConvertCubeTo2DArray ? (uint32_t)AmdGpu::ImageType::Cube : kind;
    if (r.is_depth) t.data_format = 4, t.num_format = 7;
    else if (integer) t.data_format = 4, t.num_format = 4;
    else if (srgb) t.num_format = 9;
    if (swizzle.size() >= 4)
        t.dst_sel_x = swizzle[0] - '0', t.dst_sel_y = swizzle[1] - '0', t.dst_sel_z = swizzle[2] - '0', t.dst_sel_w = swizzle[3] - '0';
    return t;
}

inline AmdGpu::Buffer MakeBuffer(const std::string& type, uint32_t index) {
    AmdGpu::Buffer b{};
    b.base_address = 0x200000000ull + index * 0x100000;
    b.num_records = 0x1000;
    b.mtype = 3; // what PS4 titles' written buffers have; it makes them coherent in the text
    b.dst_sel_x = 4, b.dst_sel_y = 5, b.dst_sel_z = 6, b.dst_sel_w = 7;
    b.data_format = 10;
    char* q = const_cast<char*>(type.c_str()) + 1;
    b.stride = strtoul(q, &q, 10);
    if (*q == 'm') b.base_address += strtoul(q + 1, &q, 10);
    if (*q == 'S') {
        b.swizzle_enable = 1;
        b.index_stride = strtoul(q + 1, &q, 10);
        if (*q == '.') b.element_size = strtoul(q + 1, &q, 10);
    }
    if (*q == 'f') {
        b.data_format = strtoul(q + 1, &q, 10);
        if (*q == '.') b.num_format = strtoul(q + 1, &q, 10);
        if (*q == '.' && strlen(q) > 4) b.dst_sel_x = q[1] - '0', b.dst_sel_y = q[2] - '0', b.dst_sel_z = q[3] - '0', b.dst_sel_w = q[4] - '0';
    }
    return b;
}

// One program to translate.
struct Job {
    const uint8_t* code;  // and what follows it in the file
    size_t bytes;
    std::string cls;      // what kind of program it is (rules)
    Header header;
    gcn_runtime_info rt;
    std::map<std::string, uint32_t> strides; // RecordBytes
    std::map<std::string, int> pick;         // "I3" / "B2" -> the nth type of the rule, not the first
};
struct Choice {
    std::string resource;
    int types;
};

// The translation, or nullptr. choices (optional): the resources with more than one type to choose from.
inline gcn_shader* Translate(const Job& j, const Rules& rules, const gcn_profile& profile, const gcn_msl_options& msl,
                             std::vector<Choice>* choices) {
    Memory m(j.code, j.bytes);
    gcn_shader* sh = nullptr;
    for (int round = 0; round < 4; ++round) {
        gcn_compile_desc d{};
        d.hw_stage = j.header.hw, d.sw_stage = j.header.sw;
        d.code_addr = Memory::kCode;
        m.UserData(d.user_data);
        d.runtime = &j.rt, d.profile = &profile, d.msl = &msl;
        d.read_guest = Memory::Read, d.read_ctx = &m;
        d.flags = GCN_COMPILE_EMIT_MSL;
        gcn_shader* s = nullptr;
        if (sigsetjmp(g_abort, 1)) { // what that translation allocated is lost
            g_translating = 0;
            return nullptr;
        }
        g_translating = 1;
        const gcn_status st = gcn_compile(&d, &s, nullptr, 0);
        g_translating = 0;
        if (sh) gcn_shader_destroy(sh);
        sh = s;
        if (st != GCN_OK) {
            if (sh) gcn_shader_destroy(sh);
            return nullptr;
        }
        if (round) { // the descriptors are in place
            break;
        }
        bool changed = false;
        const std::vector<uint32_t>& flat = sh->info.flattened_ud_buf;
        const auto place = [&](const auto& fetch, const uint32_t* v, uint32_t dwords) {
            const bool single = (int)fetch.summary == 0;
            for (uint32_t i = 0; i < dwords; ++i) {
                if (!single && !((fetch.load_mask >> i) & 1)) continue;
                // a slot's first dword tells where the slot is; its second follows it
                uint64_t a = m.Source(flat, single ? fetch.offsets[0] + i : fetch.offsets[i]);
                if (i & 1) {
                    const uint64_t even = single || ((fetch.load_mask >> (i - 1)) & 1) ? m.Source(flat, single ? fetch.offsets[0] + i - 1 : fetch.offsets[i - 1]) : ~0ull;
                    if (even != ~0ull) a = even + 4;
                }
                if (a != ~0ull) changed |= m.Set(a, v[i]);
            }
        };
        const auto path = [&](const auto& fetch) {
            if ((int)fetch.summary == 2) return std::string("?");
            uint32_t first = 0;
            while ((int)fetch.summary == 1 && first + 1 < fetch.offsets.size() && !((fetch.load_mask >> first) & 1)) ++first;
            return m.Path(m.Source(flat, fetch.offsets[first]));
        };
        const auto chosen = [&](char kind, size_t i, const std::vector<std::string>& types, const std::string& other) {
            const std::string name = kind + std::to_string(i);
            if (choices && types.size() > 1) choices->push_back({name, (int)types.size()});
            const auto p = j.pick.find(name);
            const size_t n = p == j.pick.end() ? 0 : (size_t)p->second;
            return n < types.size() ? types[n] : types.empty() ? other : types[0];
        };
        for (size_t i = 0; i < sh->info.images.size(); ++i) {
            const Shader::ImageResource& r = sh->info.images[i];
            std::string flags;
            if (r.is_written) flags += 'W';
            if (r.is_array) flags += 'a';
            if (r.is_depth) flags += 'd';
            if (r.is_r128) flags += 'r';
            const AmdGpu::Image t = MakeImage(chosen('I', i, rules.Types('I', j.cls, j.header.hw, path(r.sharp_fetch), flags), r.is_array ? "t13" : "t9"), r, (uint32_t)i);
            place(r.sharp_fetch, (const uint32_t*)&t, r.is_r128 ? 4 : 8);
        }
        for (size_t i = 0; i < sh->info.buffers.size(); ++i) {
            const Shader::BufferResource& r = sh->info.buffers[i];
            if (r.IsSpecial()) continue;
            const std::string p = path(r.sharp_fetch), flags = std::string(r.is_formatted ? "f" : "") + (r.is_written ? "w" : "");
            std::vector<std::string> types = rules.Types('B', j.cls, j.header.hw, p, flags);
            if (const auto it = j.strides.find(p); it != j.strides.end() && !r.is_formatted && types.size() != 1)
                types = {"s" + std::to_string((it->second + 3) / 4 * 4)};
            const AmdGpu::Buffer b = MakeBuffer(chosen('B', i, types, r.is_formatted ? "s4f4.4.4000" : "s16"), (uint32_t)i);
            place(r.sharp_fetch, (const uint32_t*)&b, 4);
        }
        const uint32_t none[4] = {};
        for (const Shader::SamplerResource& r : sh->info.samplers) place(r.sharp_fetch, none, 4);
        if (!changed) break;
    }
    return sh;
}

// The register-derived states to translate a program with.
inline std::vector<gcn_runtime_info> RuntimeInfos(const Rules& rules, const Header& h, const Header* vertex, const std::string& cls,
                                                  const gcn_profile& profile) {
    gcn_runtime_info rt;
    std::vector<uint32_t> regs = h.regs;
    if (h.hw == GCN_HW_PS) regs[0xA1B1] = 31u << 1; // SPI_VS_OUT_CONFIG: every parameter is exported
    if (!gcn_runtime_info_from_regs(regs.data(), regs.size(), h.hw, h.sw, &profile, &rt)) return {};
    std::vector<gcn_runtime_info> out;
    if (h.hw == GCN_HW_PS) {
        for (uint32_t i = 0; i < rt.fs.num_inputs && i < 32; ++i) {
            gcn_ps_input in{};
            in.param_index = (uint8_t)i;
            if (i < h.inputs.size()) {
                const uint16_t v = h.inputs[i];
                if (vertex)
                    for (const auto& [semantic, param] : vertex->exports)
                        if (semantic == (v & 0xff)) in.param_index = param;
                if (v & 0x1000) in.is_default = in.is_flat = 1; // read per vertex
                else if (v & 0x400) in.is_flat = 1;
            }
            rt.fs.inputs[i] = in;
        }
        const auto* c = rules.Find('C', cls);
        for (const std::string& hex : c ? *c : std::vector<std::string>{}) {
            const std::string b = Unhex(hex);
            if (b.size() != sizeof(rt.fs.color_buffers)) continue;
            out.push_back(rt);
            memcpy(out.back().fs.color_buffers, b.data(), b.size());
        }
    } else if (h.hw == GCN_HW_VS) {
        const auto* c = rules.Find('V', cls);
        for (const std::string& clip : c ? *c : std::vector<std::string>{}) {
            out.push_back(rt);
            out.back().vs.clip_disable = clip == "1";
        }
    }
    if (out.empty()) out.push_back(rt);
    return out;
}

// What a pixel text writes, as the pipeline must match it: "<n><f|u|i|h...>" per [[color(n)]] output in the order of
// its output struct (the first letter of the Metal type), then "d" for a depth and "s" for a stencil output; "" for
// a text without outputs. Recorded pipeline states are kept per such signature (rules 'S').
inline std::string PixelOutputs(const std::string& msl) {
    const size_t at = msl.find("struct main0_out");
    if (at == std::string::npos) return "";
    const size_t end = msl.find("};", at);
    std::string out;
    std::istringstream in(msl.substr(at, end == std::string::npos ? std::string::npos : end - at));
    for (std::string l; std::getline(in, l);) {
        const size_t t = l.find_first_not_of(" \t");
        if (t == std::string::npos) continue;
        if (const size_t c = l.find("[[color("); c != std::string::npos) out += std::to_string(atoi(l.c_str() + c + 8)) + l[t];
        else if (l.find("[[depth(") != std::string::npos) out += 'd';
        else if (l.find("[[stencil]]") != std::string::npos) out += 's';
    }
    return out;
}

// A text of a pixel program that has no vertex program in its file (an engine pass: its vertex program is in a file
// of its own, often in the same folder).
struct Loose {
    std::string cls;     // ClassOf its file
    uint64_t text;
    std::string outputs; // PixelOutputs
    uint64_t params = 0; // parameters it reads per vertex (gcn_shader_info), 0: a plain one
    uint32_t barycentrics = 0;
};

// The pixel texts the vertex program of a file without a pixel program is drawn with: those of its own class; for a
// class without loose pixel texts (a shared vertex program, as a full-screen one), those of the classes without loose
// vertex programs. In a first-start run 97 of 165 render pipelines compiled in play paired a plain one with a plain
// loose pixel text, 93 of them of these two kinds; 10 of 27 capture and expansion texts were made for loose pixel
// texts of its class that read parameters per vertex.
inline std::vector<const Loose*> LoosePartners(const std::string& cls, const std::set<std::string>& vertex_classes,
                                               const std::vector<Loose>& loose) {
    std::vector<const Loose*> own, other;
    for (const Loose& p : loose) {
        if (p.cls == cls) own.push_back(&p);
        else if (!vertex_classes.count(p.cls)) other.push_back(&p);
    }
    return own.empty() ? other : own;
}

// Whether such a vertex program also gets the two texts of a RectList draw: when its class has no loose pixel texts
// (a shared one; full-screen passes are RectLists).
inline bool RectListWanted(const std::string& cls, const std::vector<Loose>& loose) {
    for (const Loose& p : loose)
        if (p.cls == cls) return false;
    return true;
}

// The rules 'S' key of a pipeline without a pixel shader (a capture's).
inline const std::string kNoPixel = "-";

// The first n pipeline states (bytes after the two shader hashes) recorded with pixel texts of these outputs (rules 'S').
inline std::vector<std::string> StatesFor(const Rules& rules, const std::string& outputs, size_t n) {
    std::vector<std::string> out;
    if (const auto* v = rules.Find('S', outputs))
        for (size_t i = 0; i < v->size() && i < n; ++i) out.push_back(Unhex((*v)[i]));
    return out;
}

// What a fragment output must be for a Metal colour format (MTLPixelFormat numbers): 'u' unsigned integer, 'i' signed
// integer, 'f' float (also unorm, snorm and half).
inline char ColorFormatKind(uint32_t format) {
    switch (format) {
    case 13: case 23: case 33: case 53: case 63: case 73: case 91: case 103: case 113: case 123: return 'u';
    case 14: case 24: case 34: case 54: case 64: case 74: case 104: case 114: case 124: return 'i';
    default: return 'f';
    }
}

// The colour formats of a pipeline state (bytes after the two shader hashes, ps4_gnm_pipeline_state.h); false if the
// bytes are cut short.
inline bool StateFormats(const std::string& state, uint32_t formats[8]) {
    size_t at = 0;
    for (int i = 0; i < 8; ++i) {
        if (at + 4 > state.size()) return false;
        memcpy(&formats[i], state.data() + at, 4);
        at += formats[i] ? 4 + 4 + 7 * 4 : 4;
    }
    return true;
}

// Whether a pipeline state fits a pixel text's outputs (PixelOutputs): every colour target the text writes, when the
// state has it, has a format of the output's kind. Metal refuses the pipeline otherwise ("output of type uint4 is not
// compatible with a MTLPixelFormatRGBA16Float color attachment"), at every start.
inline bool StateFits(const std::string& state, const std::string& outputs) {
    uint32_t formats[8];
    if (!StateFormats(state, formats)) return false;
    for (size_t i = 0; i + 1 < outputs.size(); ++i) {
        if (!isdigit((unsigned char)outputs[i])) continue;
        const int slot = outputs[i] - '0';
        const char type = outputs[i + 1];
        if (slot > 7 || !formats[slot] || !isalpha((unsigned char)type)) continue;
        if (ColorFormatKind(formats[slot]) != (type == 'u' || type == 'i' ? type : 'f')) return false;
        ++i;
    }
    return true;
}

// The states a pair of texts gets from the rules of its class (P): those that fit the pixel text. When some do not (a
// class whose programs write integer targets in one pass and float ones in another), the states recorded with pixel
// texts of the same outputs (S) that fit take their place, as many as were left out. outputs empty: no pixel text, or
// its outputs are unknown: all class states, as before.
inline std::vector<std::string> FittingStates(const Rules& rules, const std::vector<std::string>& class_states,
                                              const std::string& outputs) {
    std::vector<std::string> out;
    size_t left_out = 0;
    for (const std::string& s : class_states) {
        if (outputs.empty() || StateFits(s, outputs)) out.push_back(s);
        else ++left_out;
    }
    if (left_out)
        for (const std::string& s : StatesFor(rules, outputs, SIZE_MAX)) {
            if (!left_out) break;
            if (!StateFits(s, outputs) || std::find(out.begin(), out.end(), s) != out.end()) continue;
            out.push_back(s);
            --left_out;
        }
    return out;
}

// How many of the states of an output signature a loose pair gets (PS4_GNM_EXTRACT_STATES, 0 to 8; default 2, as the
// per-class rules keep). Each pipeline costs about 30 ms of the first start (pipelines are built before the first
// picture); in a first-start run the loose pairs met 41 of the render pipelines compiled in play with 1 state (+563
// pipelines), 64 with 2 (+1,122), 77 with 3, 88 with 4 (+2,216).
inline size_t SignatureStateCount(const char* env) {
    if (!env || !*env || !isdigit((unsigned char)env[0])) return 2;
    return std::min<size_t>(strtoul(env, nullptr, 10), 8);
}

// How many other resource types a kernel is translated with besides the first of each rule: the next one of the first
// resource that has several. In a first-start run 66 kernels compiled in play were permutations the first types missed;
// the next type of one resource made 15 of them (+158 texts), two and three more only 5 more (+434 texts).
constexpr int kComputeTries = 1;

// Whether a vertex program also gets its plain text (not the capture/expansion pair of a per-vertex-parameter
// draw). Play draws plain with programs whose predicted pixel partners all read per-vertex parameters: in a first
// start run 177 of 215 plain vertex libraries compiled live were exactly the plain text of such a program. So all get
// it (about 1,050 texts more, +9 %); PS4_GNM_EXTRACT_PLAIN=0 gives the earlier choice: only with a plain partner
// (or no partner at all).
inline bool PlainVertexWanted(bool no_partners, bool plain_partner, const char* env) {
    if (env && env[0] == '0') return no_partners || plain_partner;
    return true;
}

} // namespace gnm_extract
