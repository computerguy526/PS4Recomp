// SPDX-License-Identifier: GPL-2.0-or-later
// tools/gnm_extract on made-up data. Run by TestGnmExtract (pkg/runtime):
//   extract_test                    the modules
//   extract_test make <folder>      writes a made-up game: an archive with a stored and a "compressed" shader file
//   extract_test check <out> <n>    the pack and pipelines gnm-extract made of it: n compute programs
//   extract_test decoder            speaks the decode protocol; its "compression" is XOR 0x5a
//   extract_test record <file>      writes a made-up session record: one kernel and its pipeline
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <set>
#include <sys/stat.h>

#include "decoder.h"
#include "game_files.h"
#include "gcn_file.h"
#include "ps4_gnm_guest_record.h"
#include "ps4_gnm_profile_env.h"
namespace ps4gnm_prepare { enum { kCompute = 3 }; } // ps4_gnm_prepare.h, which is Objective-C++
#include "translate.h"

using namespace gnm_extract;
using Bytes = std::vector<uint8_t>;

static int g_failed;
static void Check(bool ok, const char* what) {
    if (!ok) fprintf(stderr, "FAIL: %s\n", what), g_failed = 1;
}
static void Add(Bytes& b, const void* p, size_t n) { b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n); }
static void Add32(Bytes& b, uint32_t v) { Add(b, &v, 4); }
static void AddBig(Bytes& b, uint64_t v, int n) {
    while (n--) b.push_back((uint8_t)(v >> n * 8));
}

// A shader file: a GNM header and v_mov v1, <k>; buffer_store_dword v0 at offset v1 of the descriptor in s[0:3]; s_endpgm.
// indexed: the store is at element v1 (idxen) instead, whose address the V#'s stride gives.
static Bytes ShaderFile(uint32_t k, uint32_t threads = 8, bool indexed = false) {
    Bytes b(8, 0xff); // what an engine puts in front
    Add(b, "Shdr", 4);
    Add32(b, 0x00020007);
    Add32(b, 0x03000b04); // type 4: compute
    Add32(b, 0);
    Add32(b, 24);         // no input usage slots
    Add32(b, 0);
    for (uint32_t v : {0u, 0xffffffffu, 0x002c0000u, 4u << 1, threads, 4u, 1u, 0u}) Add32(b, v); // RSRC1, RSRC2 (4 user SGPRs), threads
    for (uint32_t v : {0xBEEB03FFu, 2u, 0x7E020280u + k, indexed ? 0xE0702000u : 0xE0701000u, 0x80000001u, 0xBF810000u}) Add32(b, v);
    Add(b, "OrbShdr\x01", 8);
    Add32(b, 24u << 8);
    Add32(b, 0);
    Add32(b, 0x1234 + k);
    Add32(b, 0);
    Add32(b, 0);
    return b;
}
static Bytes Trailer(Bytes d, uint32_t kind, uint32_t raw) {
    Add(d, "RDSC", 4);
    Add32(d, 0x13);
    Add32(d, kind << 29 | raw);
    return d;
}
static Bytes Xor(Bytes d) {
    for (uint8_t& c : d) c ^= 0x5a;
    return d;
}

// An archive: entries after the first in the order of their paths' md5.
static Bytes MakePsarc(const std::vector<std::pair<std::string, Bytes>>& in, uint32_t block) {
    std::vector<std::pair<std::string, Bytes>> e = in; // md5, data
    std::string list;
    for (auto& [path, d] : e) {
        list += (list.empty() ? "" : "\n") + path;
        std::string low = path;
        for (char& c : low) c = (char)tolower(c);
        uint8_t h[16];
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        CC_MD5(low.data(), (CC_LONG)low.size(), h);
        path.assign((const char*)h, 16);
    }
    std::sort(e.begin(), e.end());
    e.insert(e.begin(), {std::string(16, '\0'), Bytes(list.begin(), list.end())});
    std::vector<uint32_t> sizes;
    Bytes entries, blocks;
    size_t total = 0;
    for (auto& [md5, d] : e) total += (d.size() + block - 1) / block;
    const size_t toc = 32 + e.size() * 30 + total * 2;
    for (auto& [md5, d] : e) {
        Add(entries, md5.data(), 16);
        AddBig(entries, sizes.size(), 4);
        AddBig(entries, d.size(), 5);
        AddBig(entries, toc + blocks.size(), 5);
        for (size_t at = 0; at < d.size(); at += block) {
            const size_t n = std::min<size_t>(block, d.size() - at);
            Bytes z(compressBound(n));
            uLongf k = z.size();
            compress(z.data(), &k, &d[at], n);
            if (k < n) Add(blocks, z.data(), k), sizes.push_back((uint32_t)k);
            else Add(blocks, &d[at], n), sizes.push_back(n == block ? 0 : (uint32_t)n);
        }
    }
    Bytes out;
    Add(out, "PSAR\0\1\0\4zlib", 12);
    for (uint64_t v : {(uint64_t)toc, (uint64_t)30, (uint64_t)e.size(), (uint64_t)block, (uint64_t)0}) AddBig(out, v, 4);
    Add(out, entries.data(), entries.size());
    for (uint32_t s : sizes) AddBig(out, s, 2);
    Add(out, blocks.data(), blocks.size());
    return out;
}
static void Save(const std::string& file, const Bytes& b) {
    FILE* f = fopen(file.c_str(), "wb");
    if (!f || fwrite(b.data(), 1, b.size(), f) != b.size()) perror(file.c_str()), exit(1);
    fclose(f);
}

static void TestPsarc(const std::string& dir) {
    Bytes noise(3000), zeros(5000, 0);
    uint32_t x = 1;
    for (uint8_t& c : noise) c = (uint8_t)((x = x * 1103515245 + 12345) >> 16);
    Bytes both = zeros;
    Add(both, noise.data(), noise.size());
    const std::vector<std::pair<std::string, Bytes>> in = {{"B/Two.bin", both}, {"a/one.bin", noise}, {"z/last", Bytes(1, 7)}, {"c", zeros}};
    const Bytes file = MakePsarc(in, 1024);
    Save(dir + "/t.psarc", file);
    Psarc a;
    Check(a.Open(dir + "/t.psarc") && a.Entries().size() == 4, "archive opens");
    for (const auto& [path, data] : in) {
        Bytes got;
        bool found = false;
        for (const Psarc::Entry& e : a.Entries())
            if (e.path == path) found = a.Read(e, &got);
        Check(found && got == data, path.c_str());
    }
    Psarc bad;
    Save(dir + "/short.psarc", Bytes(file.begin(), file.begin() + 60));
    Check(!bad.Open(dir + "/short.psarc"), "a cut-off archive");
    Bytes other = file;
    memcpy(&other[8], "lzma", 4);
    Save(dir + "/lzma.psarc", other);
    Psarc c;
    Check(!c.Open(dir + "/lzma.psarc") && !Psarc().Open(dir + "/none"), "another compression, no file");
}

static void TestPrograms() {
    Bytes f = ShaderFile(0);
    const size_t first = f.size();
    const Bytes g = ShaderFile(1, 16);
    Add(f, g.data(), g.size());
    const std::vector<Program> p = FindPrograms(f.data(), f.size());
    Check(p.size() == 2 && p[0].code == 64 && p[0].bytes == 24 && p[1].code == first + 64 && p[0].hash != p[1].hash, "two programs");
    for (int i = 0; i < 2; ++i) {
        const Header h = ParseHeader(f.data(), p[i].code);
        Check(h.ok && h.hw == GCN_HW_CS && ThreadsPerGroup(h) == (i ? 64 : 32), "each program's own header");
    }
    Bytes cut = ShaderFile(0);
    cut[64] = 0; // not the first instruction any more
    Check(FindPrograms(cut.data(), cut.size()).empty() && FindPrograms(cut.data(), 20).empty(), "a footer without code");
    cut = ShaderFile(0);
    cut[16] = 9;
    Check(!ParseHeader(cut.data(), 64).ok && !ParseHeader(cut.data() + 60, 4).ok, "an unknown stage, no header");
}

static void TestPlainVertex() {
    Check(PlainVertexWanted(false, false, nullptr), "plain text for a program with only expanded partners");
    Check(PlainVertexWanted(true, false, nullptr) && PlainVertexWanted(false, true, nullptr), "plain text otherwise");
    Check(!PlainVertexWanted(false, false, "0"), "the earlier choice: not for expanded partners only");
    Check(PlainVertexWanted(true, false, "0") && PlainVertexWanted(false, true, "0"), "the earlier choice: the others");
    Check(PlainVertexWanted(false, false, "1"), "any other value: all");
}

static void TestPixelOutputs() {
    const std::string gbuffer = "struct main0_in\n{\n    float4 m0 [[user(locn0)]];\n};\n\nstruct main0_out\n{\n"
                                "    float4 frag_color0 [[color(0)]];\n    float4 frag_color1 [[color(1)]];\n"
                                "    uint4 frag_color2 [[color(2)]];\n    float gl_FragDepth [[depth(any)]];\n};\n"
                                "fragment main0_out main0(main0_in in [[stage_in]])\n{\n    main0_out out = {};\n    return out;\n}\n";
    Check(PixelOutputs(gbuffer) == "0f1f2ud", "colour outputs, their types, depth");
    Check(PixelOutputs("struct main0_out\n{\n    half4 c [[color(3)]];\n    uint s [[stencil]];\n};\n") == "3hs", "a stencil output");
    Check(PixelOutputs("fragment void main0()\n{\n}\n").empty(), "no outputs");
    Check(PixelOutputs("struct main0_out\n{\n    float4 c [[color(0)]];\n};\nstruct other\n{\n    float4 x [[color(1)]];\n};\n") == "0f",
          "only the output struct counts");
}

static void TestLoosePartners() {
    const std::vector<Loose> loose = {{"eng:light", 1, "0f"}, {"eng:light", 2, "0f1f"}, {"eng:blur", 3, "0f"}, {"eng:fur", 4, "0f"}};
    const std::set<std::string> vertex = {"eng:light", "eng:fur", "eng:fullscreen"};
    const auto texts = [](const std::vector<const Loose*>& v) {
        std::vector<uint64_t> t;
        for (const Loose* p : v) t.push_back(p->text);
        return t;
    };
    Check(texts(LoosePartners("eng:light", vertex, loose)) == std::vector<uint64_t>{1, 2}, "the pixel texts of its own class");
    Check(texts(LoosePartners("eng:fullscreen", vertex, loose)) == std::vector<uint64_t>{3},
          "a class without pixel texts: those of classes without vertex programs");
    Check(LoosePartners("eng:none", vertex, {}).empty(), "none");
    const std::vector<Loose> particles = {{"eng:spark", 5, "0f", 0x58, 0}, {"eng:spark", 6, "0f", 0, 0}};
    Check(texts(LoosePartners("eng:spark", {"eng:spark"}, particles)) == std::vector<uint64_t>{5, 6}, "plain and per-vertex ones alike");
    Check(RectListWanted("eng:fullscreen", loose) && !RectListWanted("eng:light", loose), "RectList texts for a shared vertex program only");
}

static void TestSignatureStateCount() {
    Check(SignatureStateCount(nullptr) == 2 && SignatureStateCount("") == 2 && SignatureStateCount("x") == 2, "default 2");
    Check(SignatureStateCount("0") == 0 && SignatureStateCount("4") == 4 && SignatureStateCount("99") == 8, "a number, at most 8");
}

// A state as ps4_gnm_pipeline_state.h has it after the two hashes: colour formats (write mask 15, no blending), depth.
static std::string StateOf(std::initializer_list<uint32_t> formats, uint32_t depth) {
    Bytes b;
    int n = 0;
    for (uint32_t f : formats) {
        Add32(b, f), ++n;
        if (f) {
            Add32(b, 15);
            for (int i = 0; i < 7; ++i) Add32(b, 0);
        }
    }
    for (; n < 8; ++n) Add32(b, 0);
    for (uint32_t v : {depth, 1u, 0u, 0u}) Add32(b, v);
    return std::string(b.begin(), b.end());
}

// A class whose programs write float targets in one pass and integer ones in another: its float state does not fit an
// integer text (Metal refuses such a pipeline at every start); the recorded state of the same outputs takes its place.
static void TestFittingStates(const std::string& dir) {
    const std::string rgba16f = StateOf({115}, 260), r32u = StateOf({53, 53}, 260), mixed = StateOf({115, 53}, 260);
    Check(ColorFormatKind(115) == 'f' && ColorFormatKind(53) == 'u' && ColorFormatKind(54) == 'i' && ColorFormatKind(10) == 'f',
          "format kinds");
    Check(StateFits(rgba16f, "0f") && StateFits(rgba16f, "0h") && !StateFits(rgba16f, "0u") && !StateFits(r32u, "0f1u"),
          "an output fits a format of its kind only");
    Check(StateFits(mixed, "0f1u") && !StateFits(mixed, "0f1i") && StateFits(rgba16f, "0f1u") && StateFits(r32u, "d"),
          "targets the state does not have, depth outputs");
    Check(!StateFits(rgba16f.substr(0, 10), "0f"), "a cut-off state");
    const std::string sig = "0u1u";
    char line[512];
    std::string hex;
    for (const std::string& s : {rgba16f, r32u})
        for (unsigned char c : s) snprintf(line, 3, "%02x", c), hex += line;
    // S: a float state first (made from a damaged record, say), then the fitting one
    const std::string l = "S\t" + [&] { char k[17]; snprintf(k, 17, "%016llx", (unsigned long long)Fnv(sig.data(), sig.size())); return std::string(k); }() +
                          "\t" + hex.substr(0, rgba16f.size() * 2) + " " + hex.substr(rgba16f.size() * 2) + "\n";
    Save(dir + "/fit.tsv", Bytes(l.begin(), l.end()));
    Rules rules;
    Check(rules.Load(dir + "/fit.tsv"), "rules load");
    Check(FittingStates(rules, {rgba16f}, sig) == std::vector<std::string>{r32u}, "a state that does not fit: the fitting S state");
    Check(FittingStates(rules, {rgba16f}, "0f") == std::vector<std::string>{rgba16f}, "negative control: a fitting state stays");
    Check(FittingStates(rules, {rgba16f, r32u}, sig) == std::vector<std::string>{r32u}, "no state twice");
    Check(FittingStates(rules, {rgba16f}, "").size() == 1, "unknown outputs: the class states as before");
    Check(FittingStates(rules, {rgba16f}, "0i").empty(), "nothing fits: no pipeline");
}

// A kernel whose written buffer has two recorded types (aligned, and 2 bytes off): the translation names it as a
// choice (with kComputeTries the extractor translates it again with the second), and each type gives a text.
static void TestComputeChoice(const std::string& dir) {
    const Bytes f = ShaderFile(4);
    const std::vector<Program> p = FindPrograms(f.data(), f.size());
    Check(p.size() == 1, "one kernel");
    if (p.size() != 1) return;
    char line[256];
    const std::string k = "B|eng:x|u0|w";
    snprintf(line, sizeof(line), "R\t%016llx\ts16:5 s16m2:2\n", (unsigned long long)Fnv(k.data(), k.size()));
    Save(dir + "/cs.tsv", Bytes(line, line + strlen(line)));
    Rules rules;
    Check(rules.Load(dir + "/cs.tsv"), "rules load");
    gcn_profile profile;
    gcn_profile_default_metal(&profile);
    gcn_msl_options msl;
    gcn_msl_options_default(&msl);
    Job j{f.data() + p[0].code, f.size() - p[0].code, "eng:x", ParseHeader(f.data(), p[0].code), {}, {}, {}};
    const std::vector<gcn_runtime_info> rts = RuntimeInfos(rules, j.header, nullptr, j.cls, profile);
    Check(j.header.ok && rts.size() == 1, "a kernel's state");
    if (rts.empty()) return;
    j.rt = rts[0];
    std::vector<Choice> choices;
    gcn_shader* first = Translate(j, rules, profile, msl, &choices);
    Check(first && choices.size() == 1 && choices[0].resource == "B0" && choices[0].types == 2, "the buffer is a choice of two");
    j.pick = {{"B0", 1}};
    gcn_shader* second = Translate(j, rules, profile, msl, nullptr);
    Check(second && first && std::string(first->msl) != std::string(second->msl), "the second type gives another text");
    if (first) gcn_shader_destroy(first);
    if (second) gcn_shader_destroy(second);
}

// The translation settings come from the environment, the same for the renderer and the extractor.
static const char* const* g_env;
static char* FakeEnv(const char* name) {
    for (const char* const* e = g_env; e && *e; e += 2)
        if (!strcmp(e[0], name)) return const_cast<char*>(e[1]);
    return nullptr;
}
static void TestProfileEnv() {
    gcn_profile p, d;
    gcn_profile_default_metal(&d);
    p = d;
    g_env = nullptr;
    ps4gnm::ApplyProfileEnv(&p, FakeEnv);
    Check(!memcmp(&p, &d, sizeof(p)), "no settings: the profile as it was");
    static const char* const all[] = {"PS4_GNM_LANE_PAST_END", "1", "PS4_GNM_POINTER_READS", "1", "PS4_GNM_IMAGE_TABLE_CAP", "99",
                                      "PS4_GNM_DYNAMIC_STRIDES", "1", "PS4_GNM_NO_BOUNDS_EMIT", "", nullptr};
    g_env = all;
    ps4gnm::ApplyProfileEnv(&p, FakeEnv);
    Check(p.emulate_absent_lanes && p.lower_lane_pointers && p.open_table_entries == 64 && p.dynamic_buffer_strides &&
              !p.needs_buffer_bounds_checks, "every setting; the table cap at most 64");
    static const char* const off[] = {"PS4_GNM_LANE_PAST_END", "0", "PS4_GNM_DYNAMIC_STRIDES", "0", "PS4_GNM_IMAGE_TABLE_CAP", "x", nullptr};
    g_env = off;
    ps4gnm::ApplyProfileEnv(&p, FakeEnv);
    Check(!p.emulate_absent_lanes && !p.dynamic_buffer_strides && p.open_table_entries == 64 && p.lower_lane_pointers,
          "0 turns a switch off; what is not set stays");
    g_env = nullptr;
}

// A kernel that stores at element v1 of a buffer: its text holds the buffer's stride, unless the profile has it read
// the stride at run time (gcn_profile::dynamic_buffer_strides): then strides 16 and 48 give one text.
static std::string IndexedText(bool dynamic, uint32_t stride) {
    const Bytes f = ShaderFile(5, 8, true);
    const std::vector<Program> p = FindPrograms(f.data(), f.size());
    if (p.size() != 1) return "";
    gcn_profile profile;
    gcn_profile_default_metal(&profile);
    profile.dynamic_buffer_strides = dynamic;
    gcn_msl_options msl;
    gcn_msl_options_default(&msl);
    Rules rules;
    Job j{f.data() + p[0].code, f.size() - p[0].code, "eng:x", ParseHeader(f.data(), p[0].code), {}, {{"u0", stride}}, {}};
    const std::vector<gcn_runtime_info> rts = RuntimeInfos(rules, j.header, nullptr, j.cls, profile);
    if (rts.empty()) return "";
    j.rt = rts[0];
    gcn_shader* s = Translate(j, rules, profile, msl, nullptr);
    const std::string t = s ? s->msl : "";
    if (s) gcn_shader_destroy(s);
    return t;
}
static void TestDynamicStrides() {
    const std::string a = IndexedText(false, 16), b = IndexedText(false, 48), c = IndexedText(true, 16), d = IndexedText(true, 48);
    Check(!a.empty() && !b.empty() && !c.empty() && !d.empty(), "indexed kernels translate");
    Check(a != b, "the stride is in the text");
    Check(c == d, "read at run time: one text for every stride");
    Check(c != a && c.find("16u") != std::string::npos, "it reads the V# (stride bits 16..29)");
}

static void TestStrides() {
    const uint32_t code[] = {
        0x18u << 27 | 1u << 22 | 2u << 15 | 0u << 9 | 1u << 8 | 4u,     // s_load_dwordx2 s[2:3], s[0:1], 0x10
        0x18u << 27 | 2u << 22 | 4u << 15 | 1u << 9 | 1u << 8 | 0xcu,   // s_load_dwordx4 s[4:7], s[2:3], 0x30
        0xBE800000u | 8u << 16 | 3u << 8 | 128u,                        // s_mov_b32 s8, 0
        0x38u << 26 | 13u << 18 | 1u << 13 | 48u, 1u << 16,             // buffer_load_dwordx2 ..., s[4:7], idxen offset:48
        0x38u << 26 | 12u << 18 | 1u << 13 | 4u, 1u << 16,              // buffer_load_dword offset:4
        0x38u << 26 | 14u << 18 | 400u, 1u << 16,                       // not indexed
        0xBE800000u | 4u << 16 | 3u << 8 | 128u,                        // s_mov_b32 s4, 0: the descriptor is gone
        0x38u << 26 | 12u << 18 | 1u << 13 | 900u, 1u << 16,
    };
    const auto r = RecordBytes((const uint8_t*)code, sizeof(code));
    Check(r.size() == 1 && r.count("u0>10>30") && r.at("u0>10>30") == 56, "record size from the code");
}

static void TestMemory() {
    const uint8_t code[8] = {1, 2, 3, 4};
    Memory m(code, sizeof(code));
    uint32_t ud[16], p[2], v = 0;
    m.UserData(ud);
    const uint64_t a = (ud[1] * (1ull << 32) | ud[0]) + 0x18;
    Check(ud[1] == 1 && ud[0] && ud[2] != ud[0] && Memory::Read(&m, a, p, 8), "a user SGPR pair is a pointer");
    const uint64_t b = (p[1] * (1ull << 32) | p[0]) + 0xb0;
    Check(Memory::Read(&m, b, &v, 4) && m.Path(m.Source({std::vector<uint32_t>(16, 0)}, 0)) == "u0", "a user SGPR's own path");
    std::vector<uint32_t> flat(16, 0);
    flat.push_back(v);
    Check(m.Path(m.Source(flat, 16)) == "u0>18>b0", "the path of what was read");
    Check(m.Set(b, 42) && !m.Set(b, 42) && Memory::Read(&m, b, &v, 4) && v == 42, "a chosen value");
    Check(Memory::Read(&m, Memory::kCode + 2, &v, 4) && v == 0x0403u && !Memory::Read(&m, 0x1000, &v, 4), "code; unmapped memory");
}

static void TestRules(const std::string& dir) {
    char line[512], name[17];
    const auto key = [&](const char* k) { return snprintf(name, sizeof(name), "%016llx", (unsigned long long)Fnv(k, strlen(k))), name; };
    std::string s;
    snprintf(line, sizeof(line), "R\t%s\ts8f12.7.4567:3 s4f10.0.4567:2\n", key("B|mat:x:y|u0>10|f")), s += line;
    snprintf(line, sizeof(line), "R\t%s\tt11:1\n", key("I|hw0|u0>18|")), s += line;
    snprintf(line, sizeof(line), "R\t%s\tt9:9\nnonsense\n", key("I|")), s += line;
    snprintf(line, sizeof(line), "S\t%s\t0a0b 0c 0d\n", key("0f1f")), s += line;
    Save(dir + "/r.tsv", Bytes(s.begin(), s.end()));
    Rules r;
    Check(r.Load(dir + "/r.tsv") && !Rules().Load(dir + "/none"), "rules load");
    const auto t = r.Types('B', "mat:x:y", 1, "u0>10", "f");
    Check(t.size() == 2 && t[0] == "s8f12.7.4567" && t[1] == "s4f10.0.4567", "the kind's own rule");
    Check(r.Types('I', "other", 0, "u0>18", "") == std::vector<std::string>{"t11"}, "the stage's rule");
    Check(StatesFor(r, "0f1f", 2) == std::vector<std::string>{"\x0a\x0b", "\x0c"}, "the first states of an output signature");
    Check(StatesFor(r, "0f1f", 9).size() == 3 && StatesFor(r, "0f", 4).empty(), "all of them; an unknown signature");
    Check(r.Types('I', "other", 0, "elsewhere", "") == std::vector<std::string>{"t9"}, "the general rule");
    Check(r.Types('I', "other", 0, "elsewhere", "W").empty(), "none");
    const AmdGpu::Buffer b = MakeBuffer("s8m2f12.7.4501", 0);
    Check(b.stride == 8 && (b.base_address & 3) == 2 && b.data_format == 12 && b.num_format == 7 && b.dst_sel_x == 4 && b.dst_sel_y == 5 &&
              b.dst_sel_z == 0 && b.dst_sel_w == 1, "a buffer type");
    Shader::ImageResource res{};
    const AmdGpu::Image i = MakeImage("t13gn4", res, 0);
    Check(i.type == 13 && i.num_format == 9 && i.last_level == 3, "an image type");
}

static void TestDecoder(const char* self) {
    // this program as the decoder: argv[1] cannot be given, so the mode comes from the environment (main)
    setenv("EXTRACT_TEST_DECODER", "1", 1);
    Decoder d;
    Check(d.Start(self), "decoder starts");
    const Bytes data = {1, 2, 3, 4, 5};
    const Bytes z = Xor(data);
    Bytes out;
    Check(d.Decode(z.data(), 5, 5, &out) && out == data, "decodes");
    Check(!d.Decode(z.data(), 5, 6, &out) && d.Running(), "refuses, and goes on");
    Check(d.Decode(z.data(), 2, 2, &out) && out == Bytes({1, 2}), "the next one");
    d.Stop();
    Check(!d.Decode(z.data(), 5, 5, &out), "stopped");
    setenv("EXTRACT_TEST_DECODER", "none", 1);
    Decoder none, missing;
    Check(!none.Start(self) && !missing.Start("/nonexistent/app"), "a title without one; no title");
    Decoder old; // would start the game: it must not be run at all
    Check(!old.Start("/usr/bin/yes"), "a program that does not know the mode");
    unsetenv("EXTRACT_TEST_DECODER");
}

static int RunDecoder(bool has) {
    const uint32_t hello[2] = {0x43454447u, has};
    fwrite(hello, 4, 2, stdout);
    fflush(stdout);
    for (uint32_t h[2]; has && fread(h, 4, 2, stdin) == 2;) {
        Bytes b(h[0]);
        if (fread(b.data(), 1, h[0], stdin) != h[0]) return 1;
        const int32_t r = h[0] == h[1] ? (int32_t)h[1] : -1;
        b = Xor(b);
        fwrite(&r, 4, 1, stdout);
        if (r >= 0) fwrite(b.data(), 1, b.size(), stdout);
        fflush(stdout);
    }
    return 0;
}

// A session record (ps4_gnm_guest_record.h) of a kernel the game files do not have (indexed, stride 64 in user
// SGPRs 0..3) and of its pipeline (32 threads), as the renderer writes them.
static int MakeRecord(const std::string& file) {
    namespace pg = ps4gnm_guest;
    Bytes f = ShaderFile(16, 8, true);
    const std::vector<Program> p = FindPrograms(f.data(), f.size());
    if (p.size() != 1) return 1;
    f.resize(f.size() + 64); // the recompiler reads the footer in one piece of its own size
    gcn_profile profile;
    gcn_profile_default_metal(&profile);
    const std::vector<gcn_runtime_info> rts = RuntimeInfos(Rules(), ParseHeader(f.data(), p[0].code), nullptr, "", profile);
    if (rts.empty()) return 1;
    pg::Shader s;
    s.code_hash[0] = 0x1111, s.code_hash[1] = 0x2222;
    s.code_size = (uint32_t)(f.size() - p[0].code);
    s.rt = rts[0];
    s.rt.hw_stage = GCN_HW_CS, s.rt.sw_stage = GCN_SW_COMPUTE;
    s.code_addr = 0x100000;
    AmdGpu::Buffer v = MakeBuffer("s64", 0);
    memcpy(s.ud, &v, sizeof(v));
    s.id = pg::ShaderId(s.code_hash, s.code_size, s.rt, 0, 0);
    pg::Pipeline k;
    k.kind = 'c';
    k.vs = s.id;
    const uint64_t threads = 32;
    k.rest.assign((const char*)&threads, sizeof(threads));
    k.id = pg::PipelineId(k.kind, k.vs, k.ps, k.rest.data(), k.rest.size());
    pg::Recorder r;
    if (!r.Open(file, 1)) return 1;
    r.Add(s, f.data() + p[0].code, s.code_size);
    r.AddPipeline(k);
    r.Close();
    return 0;
}

static int Make(const std::string& dir) {
    const Bytes a = ShaderFile(4), b = ShaderFile(8), old = ShaderFile(12); // offsets 4, 8, 12
    mkdir((dir + "/CUSA00000").c_str(), 0755);
    Save(dir + "/CUSA00000/data.psarc", MakePsarc({{"shaders/a_shipping.csdr", Trailer(a, 0, (uint32_t)a.size())},
                                                  {"shaders/b_shipping.csdr", Trailer(Xor(b), 3, (uint32_t)b.size())},
                                                  {"shaders/c.csdr", Trailer(old, 0, (uint32_t)old.size())}, // not a shipping one
                                                  {"readme.txt", Bytes(100, 'x')}}, 4096));
    Save(dir + "/CUSA00000/broken.psarc", Bytes(50, 1));
    return 0;
}

static int CheckOut(const std::string& out, size_t n) {
    Bytes pack, rec;
    std::ifstream p(out + "/CUSA00000.pack", std::ios::binary), r(out + "/pipelines.rec", std::ios::binary);
    pack.assign((std::istreambuf_iterator<char>(p)), {});
    rec.assign((std::istreambuf_iterator<char>(r)), {});
    std::set<uint64_t> texts;
    for (size_t at = 0; at + 12 <= pack.size();) {
        Check(U32(&pack[at]) == 0x4c534d50u && U32(&pack[at + 4]) == ps4gnm_prepare::kCompute, "a compute text");
        const uint32_t k = U32(&pack[at + 8]);
        const std::string t((const char*)&pack[at + 12], k);
        Check(t.find("kernel void main0(") != std::string::npos, "is Metal");
        texts.insert(Fnv(t.data(), t.size()));
        at += 12 + k;
    }
    Check(texts.size() == n, "texts");
    size_t states = 0;
    for (size_t at = 0; at + 20 <= rec.size(); at += 20, ++states) {
        uint64_t key[2];
        memcpy(key, &rec[at + 4], 16);
        Check(U32(&rec[at]) == 16 && texts.count(key[0]) && key[1] == 32, "a compute pipeline of a text, 32 threads");
    }
    Check(states == n && rec.size() == n * 20, "pipelines");
    return g_failed;
}

int main(int argc, char** argv) {
    if (const char* e = getenv("EXTRACT_TEST_DECODER")) return RunDecoder(!strcmp(e, "1"));
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "make") return Make(argv[2]);
    if (mode == "check") return CheckOut(argv[2], (size_t)atoi(argv[3]));
    if (mode == "record") return MakeRecord(argv[2]);
    char dir[] = "/tmp/gnm-extract-test.XXXXXX";
    if (!mkdtemp(dir)) return 1;
    TestPsarc(dir);
    TestPrograms();
    TestPlainVertex();
    TestPixelOutputs();
    TestLoosePartners();
    TestSignatureStateCount();
    TestFittingStates(dir);
    TestComputeChoice(dir);
    TestProfileEnv();
    TestDynamicStrides();
    TestStrides();
    TestMemory();
    TestRules(dir);
    TestDecoder(argv[0]);
    return g_failed;
}
