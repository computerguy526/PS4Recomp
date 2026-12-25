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

#include "dat1_files.h"
#include "decoder.h"
#include "game_files.h"
#include "gcn_file.h"
#include "guest_list.h"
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
                                      "PS4_GNM_DYNAMIC_STRIDES", "1", "PS4_GNM_NO_BOUNDS_EMIT", "", "PS4_GNM_WAVE_LOOPS", "1", nullptr};
    g_env = all;
    ps4gnm::ApplyProfileEnv(&p, FakeEnv);
    Check(p.emulate_absent_lanes && p.lower_lane_pointers && p.open_table_entries == 64 && p.dynamic_buffer_strides &&
              !p.needs_buffer_bounds_checks && p.wave64_real_loops, "every setting; the table cap at most 64");
    static const char* const off[] = {"PS4_GNM_LANE_PAST_END", "0", "PS4_GNM_DYNAMIC_STRIDES", "0", "PS4_GNM_IMAGE_TABLE_CAP", "x",
                                      "PS4_GNM_WAVE_LOOPS", "0", nullptr};
    g_env = off;
    ps4gnm::ApplyProfileEnv(&p, FakeEnv);
    Check(!p.emulate_absent_lanes && !p.dynamic_buffer_strides && p.open_table_entries == 64 && p.lower_lane_pointers &&
              !p.wave64_real_loops, "0 turns a switch off; what is not set stays");
    static const char* const nochk[] = {"PS4_GNM_NO_ADDRESS_CHECK", "1", nullptr};
    static const char* const chk0[] = {"PS4_GNM_NO_ADDRESS_CHECK", "0", nullptr};
    g_env = nullptr;
    Check(ps4gnm::AddressCheckOn(FakeEnv), "the address check is on by default");
    g_env = nochk;
    Check(!ps4gnm::AddressCheckOn(FakeEnv), "PS4_GNM_NO_ADDRESS_CHECK=1 turns it off");
    g_env = chk0;
    Check(ps4gnm::AddressCheckOn(FakeEnv), "=0 leaves it on");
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

static void TestLz4() {
    // 3 literals "abc", a match of 7 at distance 3 (a, b, c, a, b, c, a, b, c, a), then 20 literals (length 15 + 5)
    Bytes in = {0x33 | 0x00, 'a', 'b', 'c', 3, 0};
    in[0] = 3 << 4 | 3; // 3 literals, match length 3 + 4 = 7
    Bytes tail = {0xf0, 5};
    for (int i = 0; i < 20; ++i) tail.push_back((uint8_t)('A' + i));
    in.insert(in.end(), tail.begin(), tail.end());
    Bytes out(30);
    Check(Lz4Block(in.data(), in.size(), out.data(), 30) && !memcmp(out.data(), "abcabcabca", 10) && out[10] == 'A' && out[29] == 'T', "an LZ4 block");
    Check(!Lz4Block(in.data(), in.size(), out.data(), 29), "a block longer than said");
    Check(!Lz4Block(in.data(), in.size() - 1, out.data(), 30), "a cut-off block");
    Bytes bad = {0x10, 'a', 9, 0, 0xf0}; // match before the start
    Check(!Lz4Block(bad.data(), bad.size(), out.data(), 30), "a match from before the start");
}

static void Put32(Bytes& b, size_t at, uint32_t v) { memcpy(&b[at], &v, 4); }
static void TestDat1(const std::string& dir) {
    // asset_archive/toc: 8 bytes, then a zlib stream of a DAT1 container: 5 sections; archive table (24-byte rows), 2000 asset
    // ids, 2000 records {spans, size, first}, 2000 spans {archive, offset}.
    const uint32_t kAssets = 2000;
    Bytes toc(16 + 12 * 4, 0);
    memcpy(toc.data(), "1TAD", 4);
    Bytes names(24 * 2, 0);
    memcpy(&names[8], "g00s000", 7);
    memcpy(&names[32], "g00s001", 7);
    Bytes ids(8 * kAssets, 7), recs(12 * kAssets, 0), spans(8 * kAssets, 0);
    // asset 0 sits in archive 1 at offset 0: a header, then the DAT1 container as an LZ4 block of literals only
    Bytes container(40, 0);
    memcpy(container.data(), "1TAD", 4);
    Put32(container, 8, 40);
    for (uint32_t i = 0; i < kAssets; ++i) {
        Put32(recs, 12 * i, 1);
        Put32(recs, 12 * i + 8, i);
        Put32(spans, 8 * i, 1);
    }
    Bytes block = {0xf0, (uint8_t)(40 - 15)};
    block.insert(block.end(), container.begin(), container.end());
    Bytes archive(36, 0);
    Put32(archive, 0, 0x1234);
    Put32(archive, 4, 40);
    archive.insert(archive.end(), block.begin(), block.end());
    // a second span: the container and 8 bytes of data after it
    Put32(spans, 8 * 1 + 4, (uint32_t)archive.size());
    Bytes two(36, 0);
    Put32(two, 0, 0x1235);
    Put32(two, 4, 40);
    Put32(two, 8, 8);
    Bytes both = container;
    both.insert(both.end(), {1, 2, 3, 4, 5, 6, 7, 8});
    two.insert(two.end(), {0xf0, (uint8_t)(48 - 15)});
    two.insert(two.end(), both.begin(), both.end());
    archive.insert(archive.end(), two.begin(), two.end());
    Put32(spans, 8 * 2 + 4, 9999); // past the end of its archive
    const Bytes* secs[] = {&names, &ids, &recs, &spans};
    Bytes body;
    for (int i = 0; i < 4; ++i) {
        Put32(toc, 16 + 12 * i, 0x100u + i);
        Put32(toc, 20 + 12 * i, (uint32_t)(toc.size() + body.size()));
        Put32(toc, 24 + 12 * i, (uint32_t)secs[i]->size());
        body.insert(body.end(), secs[i]->begin(), secs[i]->end());
    }
    Put32(toc, 12, 4);
    toc.insert(toc.end(), body.begin(), body.end());
    Put32(toc, 8, (uint32_t)toc.size());
    Bytes z(compressBound((uLong)toc.size()));
    uLongf zn = (uLongf)z.size();
    Check(compress(z.data(), &zn, toc.data(), (uLong)toc.size()) == Z_OK, "zlib");
    z.resize(zn);
    mkdir((dir + "/g").c_str(), 0755);
    mkdir((dir + "/g/asset_archive").c_str(), 0755);
    Bytes file = {0x77, 0x2f, 0x12, 0xaf, 0, 0, 0, 0};
    file.insert(file.end(), z.begin(), z.end());
    Save(dir + "/g/asset_archive/toc", file);
    Save(dir + "/g/asset_archive/g00s000", Bytes(100, 0));
    Save(dir + "/g/asset_archive/g00s001", archive);
    Dat1Archives a;
    Check(a.Open(dir + "/g") && a.AssetCount() == kAssets && a.Spans().size() == kAssets && a.Archives() == 2, "the table of contents");
    Bytes out;
    uint32_t kind = 0;
    Check(a.Read(a.Spans()[0], &out, &kind) && out == container && kind == 0x1234, "a span: the container");
    Check(a.Read(a.Spans()[1], &out, &kind) && out == both && kind == 0x1235, "a span with data after the container");
    Check(!a.Read(a.Spans()[2], &out, &kind), "a span in a file that is cut off");
    Check(!Dat1Archives().Open(dir + "/none"), "no archive");
    Save(dir + "/g/asset_archive/toc", Bytes(100, 3));
    Check(!Dat1Archives().Open(dir + "/g"), "a table that is no table");
}


// The fetch shader of two inputs a graphics library writes: 2 descriptor loads, a wait, 2 buffer_load_format (idxen), a
// wait, s_setpc_b64 s[0:1].
static const std::vector<uint32_t> kFetch = {0xC0840300u, 0xC0860304u, 0xBF8C007Fu, 0xE00C2000u, 0x80020400u,
                                             0xE0042000u, 0x80030800u, 0xBF8C0000u, 0xBE802000u};

// The translator's reading of a fetch shader (shader_recompiler/frontend/fetch_shader.cpp ParseFetchShaderAt), as an independent
// check of what a layout means: what it takes from the words, field for field.
struct Seen {
    uint32_t dest, nelem, sgpr_base, dword_offset, inst_offset, step, dfmt, nfmt;
    bool operator==(const Seen&) const = default;
};
static bool TranslatorReads(const std::vector<uint32_t>& code, int* voff, int* ioff, std::vector<Seen>* out) {
    struct Load { uint32_t off = 0, base = 0; };
    std::map<uint32_t, Load> loads;
    *voff = *ioff = -1;
    out->clear();
    for (size_t i = 0; i < code.size();) {
        const uint32_t w0 = code[i++];
        if ((w0 >> 23) == 0x17d) return ((w0 >> 8) & 255) == 0x20 && i == code.size(); // s_setpc_b64 ends it
        if ((w0 >> 27) == 0x18) loads[(w0 >> 15) & 127] = {w0 & 255, ((w0 >> 9) & 63) * 2}; // s_load_dwordx4
        else if ((w0 >> 31) == 0) { // v_add_i32
            if (((w0 >> 25) & 63) != 37) return false;
            if (((w0 >> 17) & 255) == 0) *voff = (int)(w0 & 511);
            else *ioff = (int)(w0 & 511);
        } else if ((w0 >> 26) == 0x38 || (w0 >> 26) == 0x3a) {
            const uint32_t w1 = code[i++];
            const bool typed = (w0 >> 26) == 0x3a;
            const Load l = loads[((w1 >> 16) & 31) * 4];
            out->push_back({(w1 >> 8) & 255, ((w0 >> (typed ? 16 : 18)) & (typed ? 7 : 127)) + 1, l.base, l.off, w0 & 0xfff, w1 & 255,
                            typed ? (w0 >> 19) & 15 : 0, typed ? (w0 >> 23) & 7 : 0});
        } else if ((w0 >> 23) != 0x17f) return false; // s_waitcnt
    }
    return false;
}

static FetchAttr Attr(uint8_t dest, uint8_t n, uint8_t off, uint8_t group, uint8_t step = 0, uint16_t inst = 0, uint8_t dfmt = 0, uint8_t nfmt = 0) {
    FetchAttr a;
    a.dest_vgpr = dest, a.num_elements = n, a.sgpr_base = 2, a.dword_offset = off, a.group = group, a.instance_step = step, a.inst_offset = inst;
    a.typed = dfmt != 0, a.dfmt = dfmt, a.nfmt = nfmt;
    return a;
}

// Writes the layout, reads the words with the translator's rules and with ParseFetchLayout, and checks both say the layout.
static void RoundTrip(const FetchLayout& l, const char* what) {
    const std::vector<uint32_t> w = GenerateFetch(l);
    std::vector<uint32_t> padded = w;
    for (uint32_t x : {0u, 0x12345678u, 0xBF810000u}) padded.push_back(x); // what follows the fetch shader is not part of it
    FetchLayout back;
    size_t used = 0;
    Check(!w.empty() && ParseFetchLayout(padded.data(), padded.size(), &back, &used) && used == w.size() && back == l, what);
    int voff, ioff;
    std::vector<Seen> seen, want;
    Check(TranslatorReads(w, &voff, &ioff, &seen) && voff == l.vertex_offset_sgpr && ioff == l.instance_offset_sgpr, what);
    for (const FetchAttr& a : l.attrs) want.push_back({a.dest_vgpr, a.num_elements, a.sgpr_base, a.dword_offset, a.inst_offset, a.instance_step, a.dfmt, a.nfmt});
    Check(seen == want, what);
}

static void TestFetchLayout() {
    // a fetch shader of two inputs a graphics library writes: 2 descriptor loads, a wait, 2 buffer_load_format (idxen), a
    // wait, s_setpc_b64 s[0:1]: the layout read out of the words writes them again
    std::vector<uint32_t> w = kFetch;
    w.push_back(0x12345678u);
    FetchLayout l;
    size_t used = 0;
    Check(ParseFetchLayout(w.data(), w.size(), &l, &used) && used == kFetch.size() && l.attrs.size() == 2, "a fetch shader read as a layout");
    Check(l.first_sgpr == 8 && l.vertex_offset_sgpr == -1 && l.instance_offset_sgpr == -1 && l.attrs[0].num_elements == 4 &&
              l.attrs[0].dest_vgpr == 4 && l.attrs[0].dword_offset == 0 && l.attrs[1].num_elements == 2 && l.attrs[1].dest_vgpr == 8 &&
              l.attrs[1].dword_offset == 4 && l.attrs[1].sgpr_base == 2 && l.attrs[0].group == 0 && l.attrs[1].group == 0,
          "the fields of the layout");
    Check(GenerateFetch(l) == kFetch, "the layout writes the same words");
    // the shapes both titles' fetch shaders have: vertex / instance offsets, one group, several groups, 1 to 5 attributes
    for (int voff : {-1, 10, 12}) {
        for (int ioff : {-1, 11, 13}) {
            for (int first : {8, 12, 16}) {
                for (const std::vector<std::vector<int>>& groups : {std::vector<std::vector<int>>{{4}}, {{4, 4, 2, 4}}, {{3, 3}, {4}}, {{4, 2}, {1}},
                                                                    {{2, 3, 1, 4, 4}}, {{1}, {1}, {1}}, {{4, 4}, {3, 1}}}) {
                    FetchLayout x;
                    x.vertex_offset_sgpr = (int8_t)voff, x.instance_offset_sgpr = (int8_t)ioff, x.first_sgpr = (uint8_t)first;
                    uint8_t dest = 4, off = 0, g = 0;
                    for (const auto& grp : groups) {
                        for (int n : grp) x.attrs.push_back(Attr(dest, (uint8_t)n, off, g)), dest += (uint8_t)n + (n & 1), off = (uint8_t)(off + 4 * (n % 3 + 1));
                        ++g;
                    }
                    RoundTrip(x, "a layout of the shapes in use");
                }
            }
        }
    }
    // every component count, step, typed format, instruction offset and table entry
    for (int n = 1; n <= 4; ++n)
        for (int step = 0; step <= 3; ++step)
            for (int typed = 0; typed < 2; ++typed)
                for (int inst : {0, 4, 12, 2048, 4095}) {
                    FetchLayout x;
                    x.first_sgpr = 12;
                    for (int off : {0, 4, 60, 252}) x.attrs.push_back(Attr(4, (uint8_t)n, (uint8_t)off, 0, (uint8_t)step, (uint16_t)inst, typed ? (uint8_t)(1 + n * 3) : 0, typed ? (uint8_t)(n + 1) : 0));
                    RoundTrip(x, "every count, step, format and offset");
                }
    for (int d = 1; d <= 15; ++d)
        for (int nf = 0; nf <= 7; ++nf) {
            FetchLayout x;
            x.first_sgpr = 8;
            x.attrs = {Attr(4, 4, 0, 0, 0, 0, (uint8_t)d, (uint8_t)nf), Attr(8, 3, 4, 0)};
            RoundTrip(x, "every data and number format");
        }
    // two attributes of one table entry (an interleaved vertex buffer) in different groups
    FetchLayout same;
    same.first_sgpr = 8;
    same.attrs = {Attr(4, 3, 0, 0, 0, 0), Attr(8, 2, 0, 1, 0, 12)};
    RoundTrip(same, "one table entry twice");
    // what is no fetch shader or no layout of this writer
    std::vector<uint32_t> end = kFetch;
    end.back() = 0xBF810000u; // s_endpgm: a program
    Check(!ParseFetchLayout(end.data(), end.size(), &l, &used), "a program is no fetch shader");
    std::vector<uint32_t> reserved = kFetch;
    reserved[3] |= 1u << 17; // a reserved bit of MUBUF
    Check(!ParseFetchLayout(reserved.data(), reserved.size(), &l, &used), "a reserved bit set");
    std::vector<uint32_t> offen = kFetch;
    offen[3] |= 1u << 12; // offen: not an index load
    Check(!ParseFetchLayout(offen.data(), offen.size(), &l, &used), "an offset load");
    std::vector<uint32_t> soffset = kFetch;
    soffset[4] ^= 1u << 24; // a different soffset
    Check(!ParseFetchLayout(soffset.data(), soffset.size(), &l, &used), "a scalar offset");
    std::vector<uint32_t> wait = kFetch;
    wait[2] = 0xBF8C0F7Fu; // another wait
    Check(!ParseFetchLayout(wait.data(), wait.size(), &l, &used), "another wait");
    const std::vector<uint32_t> no_load = {0xBF8C0000u, 0xBE802000u};
    Check(!ParseFetchLayout(no_load.data(), no_load.size(), &l, &used), "a return without loads");
    const std::vector<uint32_t> cut = {0xC0840300u, 0xBF8C007Fu};
    Check(!ParseFetchLayout(cut.data(), cut.size(), &l, &used), "no return");
    std::vector<uint32_t> more_loads = kFetch;
    more_loads.insert(more_loads.begin() + 2, 0xC0880308u); // a third descriptor load with no buffer load
    Check(!ParseFetchLayout(more_loads.data(), more_loads.size(), &l, &used), "a descriptor load nobody uses");
    std::vector<uint32_t> unknown = kFetch;
    unknown[3] = (unknown[3] & ~(127u << 18)) | (5u << 18); // buffer_load_dword is not a format load
    Check(!ParseFetchLayout(unknown.data(), unknown.size(), &l, &used), "a buffer load that is no format load");
    const std::vector<uint32_t> zeros(40, 0);
    Check(!ParseFetchLayout(zeros.data(), zeros.size(), &l, &used), "zeros");
    Check(GenerateFetch(FetchLayout{}).empty(), "no attributes: nothing written");
    // a list file carries layouts and nothing of instructions: no word of the shader is in the written list
    GuestList gl;
    Recipe rc;
    SpanRecipe sr;
    sr.addr = 0x1000, sr.len = (uint32_t)kFetch.size() * 4;
    Piece p;
    p.kind = 'L', p.len = sr.len, p.fetch = [&] { FetchLayout k; size_t u; ParseFetchLayout(kFetch.data(), kFetch.size(), &k, &u); return k; }();
    sr.pieces.push_back(p);
    rc.spans.push_back(sr);
    gl.recipes[ps4gnm_guest::Id{1, 2}] = rc;
    const Bytes file = WriteList(gl);
    Bytes raw(1 << 16);
    uLongf rn = raw.size();
    Check(file.size() > 16 && uncompress(raw.data(), &rn, file.data() + 16, file.size() - 16) == Z_OK, "the list unpacks");
    for (size_t i = 0; i + 4 <= rn; ++i)
        for (uint32_t word : {0xBF8C007Fu, 0xBE802000u, 0xBF8C0000u, kFetch[0], kFetch[3]}) Check(memcmp(&raw[i], &word, 4) != 0, "no fetch instruction in the list");
    uint32_t version;
    memcpy(&version, file.data() + 4, 4);
    Check(version == kListVersion && version == 2, "list format version 2");
    GuestList back;
    std::string why;
    Check(ReadList(file.data(), file.size(), &back, &why) && back.recipes.size() == 1 && back.recipes.begin()->second.spans[0].pieces[0].fetch.attrs.size() == 2,
          "the layout read back");
    // an older list (version 1: typed instructions) is refused with its reason
    Bytes old = file;
    const uint32_t one = 1;
    memcpy(old.data() + 4, &one, 4);
    why.clear();
    Check(!ReadList(old.data(), old.size(), &back, &why) && why.find("version 1") != std::string::npos, "an older list format is refused");
    // a layout that does not write the shader the piece says
    sr.len += 4, p.len += 4;
    GuestList liar;
    sr.pieces = {p};
    rc.spans = {sr};
    liar.recipes[ps4gnm_guest::Id{1, 2}] = rc;
    const Bytes lied = WriteList(liar);
    Check(!ReadList(lied.data(), lied.size(), &back, &why), "a layout of another length than its piece");
}

static ps4gnm_guest::Span SpanOf(uint64_t addr, const Bytes& b) { return {addr, b}; }

static void TestGuestList() {
    namespace pg = ps4gnm_guest;
    const Bytes f = ShaderFile(4);
    const std::vector<Program> p = FindPrograms(f.data(), f.size());
    Check(p.size() == 1, "the program");
    if (p.size() != 1) return;
    const size_t at = p[0].code, footer = f.size() - 28;
    const uint64_t code_addr = 0x100000;
    // the footer (the file's bytes), a descriptor table, zeros and a fetch shader after it
    Bytes desc = {0x00, 0x10, 0x00, 0x83, 0x10, 0x00, 0x10, 0x00, 0x00, 0x01, 0x00, 0x00, 0xac, 0xf2, 0x05, 0x20};
    Bytes fetch(kFetch.size() * 4);
    memcpy(fetch.data(), kFetch.data(), fetch.size());
    Bytes mixed(32, 0);
    mixed.insert(mixed.end(), fetch.begin(), fetch.end());
    const pg::Span footer_span = SpanOf(code_addr + (footer - at), Bytes(f.begin() + footer, f.end()));
    const pg::Span spans[] = {footer_span, SpanOf(0x200000, desc), SpanOf(0x300000, mixed)};
    std::string why;
    SpanRecipe r;
    Check(Classify(spans[0], code_addr, f.data(), f.size(), at, &r, &why) && r.pieces.size() == 1 && r.pieces[0].kind == 'F', "the footer: the file's bytes");
    Check(Classify(spans[1], code_addr, f.data(), f.size(), at, &r, &why) && r.pieces.size() == 1 && r.pieces[0].kind == 'S' &&
              r.pieces[0].bytes == desc, "a descriptor: state");
    Check(Classify(spans[2], code_addr, f.data(), f.size(), at, &r, &why) && r.pieces.size() == 2 && r.pieces[0].kind == 'Z' &&
              r.pieces[1].kind == 'L' && r.pieces[1].len == fetch.size(), "zeros and a fetch shader");
    pg::Span again;
    Check(Build(r, f.data(), f.size(), at, &again) && again.bytes == mixed && again.addr == 0x300000, "made again");
    // program code that is not the program's file is never state: zeros in the list
    Bytes heap = desc;
    heap.resize(heap.size() + 16, 0);
    heap.insert(heap.end(), f.begin(), f.end()); // a descriptor, a gap, then a neighbouring program in the shader heap
    why.clear();
    Check(Classify(SpanOf(0x400000, heap), code_addr, f.data(), f.size(), at, &r, &why) && !why.empty(), "another program's code");
    bool code_kept = false;
    for (const Piece& x : r.pieces) code_kept |= x.kind == 'S' && LooksLikeCode(x.bytes.data(), x.bytes.size());
    Check(!code_kept && Build(r, f.data(), f.size(), at, &again) && again.bytes == Bytes(heap.size(), 0),
          "a span with a neighbour's code is in the shader heap: all zeros");
    // a fragment of a neighbour without marks, in a span with a fetch shader: zeros as well
    Bytes frag = fetch;
    frag.resize(frag.size() + 16, 0);
    for (uint32_t v : {0x7E000280u, 0xC2400500u, 0x10020800u, 0xD2820001u}) Add32(frag, v);
    Check(Classify(SpanOf(0x600000, frag), code_addr, f.data(), f.size(), at, &r, &why) && r.pieces.size() == 2 && r.pieces[0].kind == 'L' &&
              r.pieces[1].kind == 'Z', "a fetch shader and a fragment of code after it");
    // words before a fetch shader that read as loads as well (a neighbour's data swept up by the 1 KiB read): zeros, the layout stays
    Bytes junk;
    for (uint32_t v : {0x00000002u, 0u, 0u, 0u}) Add32(junk, v);
    Bytes with_junk = junk;
    with_junk.insert(with_junk.end(), fetch.begin(), fetch.end());
    Check(Classify(SpanOf(0x700000, with_junk), code_addr, f.data(), f.size(), at, &r, &why) && r.pieces.size() == 2 && r.pieces[0].kind == 'Z' &&
              r.pieces[0].len == junk.size() && r.pieces[1].kind == 'L' && r.pieces[1].off == junk.size() && r.pieces[1].len == fetch.size(),
          "junk words before a fetch shader: zeros, then the layout");
    Bytes zeroed = with_junk; // the junk is zeros, the fetch shader the same words
    memset(zeroed.data(), 0, junk.size());
    Check(Build(r, f.data(), f.size(), at, &again) && again.bytes == zeroed, "made again: zeros and the fetch shader's words");
    // data that reads as loads and a return but holds no layout of this writer (floats): zeros, never state
    Bytes loadlike;
    for (uint32_t v : {0xC0840300u, 0x7E000280u, 0xBF8C007Fu, 0xBE802000u, 0x3f800000u, 0x3f000000u}) Add32(loadlike, v);
    Check(Classify(SpanOf(0x800000, loadlike), code_addr, f.data(), f.size(), at, &r, &why) && r.pieces.size() == 1 && r.pieces[0].kind == 'Z',
          "load-like data in the shader heap: zeros");
    // a span of constants that no word reads as loads stays state
    Bytes floats;
    for (uint32_t v : {0x3f800000u, 0x3f000000u, 0x40490fdbu, 0xbf800000u}) Add32(floats, v);
    Check(Classify(SpanOf(0x900000, floats), code_addr, f.data(), f.size(), at, &r, &why) && r.pieces.size() == 1 && r.pieces[0].kind == 'S' &&
              r.pieces[0].bytes == floats, "constants: state");
    Check(Classify(spans[1], code_addr, f.data(), f.size(), at, &r, &why) && r.pieces[0].kind == 'S', "a descriptor of its own stays");
    Bytes endpgm = desc;
    const uint32_t e = 0xBF810000u;
    memcpy(&endpgm[4], &e, 4);
    Check(Classify(SpanOf(0x500000, endpgm), code_addr, f.data(), f.size(), at, &r, &why) && r.pieces.size() == 1 && r.pieces[0].kind == 'Z',
          "s_endpgm in memory: zeros");

    // a list of one shader and its pipeline: written, read, and made again from the file
    pg::Shader s;
    s.code_hash[0] = p[0].hash;
    s.code_hash[1] = ProgramWordHash(f.data() + at, p[0].bytes);
    s.code_size = p[0].bytes;
    s.code_addr = code_addr;
    s.rt.hw_stage = GCN_HW_CS, s.rt.sw_stage = GCN_SW_COMPUTE;
    s.id = pg::ShaderId(s.code_hash, s.code_size, s.rt, 0, 0);
    GuestList l;
    Recipe rc;
    rc.code_len = s.code_size;
    rc.code_addr = code_addr;
    rc.ud[3] = 0x1234;
    for (const pg::Span& sp : {spans[0], spans[1], spans[2]}) {
        SpanRecipe x;
        Classify(sp, code_addr, f.data(), f.size(), at, &x, &why);
        rc.spans.push_back(x);
    }
    l.recipes[s.id] = rc;
    l.contents.shader_at[s.id] = 0;
    l.contents.shaders.push_back(s);
    pg::Pipeline k;
    k.kind = 'c', k.vs = s.id;
    k.rest = "12345678";
    k.id = pg::PipelineId(k.kind, k.vs, k.ps, k.rest.data(), k.rest.size());
    l.contents.pipeline_at[k.id] = 0;
    l.contents.pipelines.push_back(k);
    l.hints = {"shaders/a_shipping.csdr"};
    const Bytes file = WriteList(l);
    Check(file.size() > 16 && !memcmp(file.data(), "PGL1", 4), "a list file");
    for (size_t i = 0; i + 7 <= file.size(); ++i) Check(memcmp(&file[i], "OrbShdr", 7) != 0, "no program in the list");
    GuestList in;
    Check(ReadList(file.data(), file.size(), &in) && in.recipes.size() == 1 && in.contents.shaders.size() == 1 &&
              in.contents.pipelines.size() == 1 && in.hints == l.hints, "the list read back");
    Bytes broken = file;
    broken[20] ^= 0xff;
    GuestList bad;
    Check(!ReadList(broken.data(), broken.size(), &bad), "a damaged list");
    size_t made = 0, missing = 0;
    const auto find = [&](uint64_t hash, Located* loc) {
        if (hash != p[0].hash) return false;
        *loc = {f.data(), f.size(), at};
        return true;
    };
    pg::Contents c = Rehydrate(in, find, &made, &missing);
    Check(made == 1 && missing == 0 && c.shaders.size() == 1 && c.pipelines.size() == 1, "made again from the game file");
    if (c.shaders.size() == 1) {
        const std::vector<uint8_t>* code = c.Code(c.shaders[0]);
        Check(code && code->size() == p[0].bytes && !memcmp(code->data(), f.data() + at, code->size()), "its program");
        Check(c.shaders[0].code_addr == code_addr && c.shaders[0].ud[3] == 0x1234, "its address and user data");
        Check(c.shaders[0].reads.size() == 3 && c.shaders[0].reads[0].bytes == footer_span.bytes && c.shaders[0].reads[1].bytes == desc &&
                  c.shaders[0].reads[2].bytes == mixed, "the memory it read");
        // as a record file: the renderer's reader takes it
        const Bytes rec = pg::Serialize(c);
        pg::Contents r2;
        pg::Parse(rec.data(), rec.size(), &r2);
        Check(r2.shaders.size() == 1 && r2.code.size() == 1 && r2.shaders[0].reads.size() == 3 && r2.shaders[0].id == s.id, "a record");
    }
    c = Rehydrate(in, [](uint64_t, Located*) { return false; }, &made, &missing);
    Check(made == 0 && missing == 1 && c.shaders.empty() && c.pipelines.size() == 1, "a program not in the game files: left out");
    Bytes other_file = f;
    other_file[at + 8] ^= 1; // another program of the same key (another dump of the game): its word hash differs
    c = Rehydrate(in, [&](uint64_t, Located* loc) { *loc = {other_file.data(), other_file.size(), at}; return true; }, &made, &missing);
    Check(made == 0 && missing == 1, "another program under the key: left out");
}

// A record of the kernel of a_shipping.csdr (ShaderFile(4)) with its footer, a descriptor and zeros read.
static int MakeListRecord(const std::string& file) {
    namespace pg = ps4gnm_guest;
    const Bytes f = ShaderFile(4);
    const std::vector<Program> p = FindPrograms(f.data(), f.size());
    if (p.size() != 1) return 1;
    gcn_profile profile;
    gcn_profile_default_metal(&profile);
    const std::vector<gcn_runtime_info> rts = RuntimeInfos(Rules(), ParseHeader(f.data(), p[0].code), nullptr, "", profile);
    if (rts.empty()) return 1;
    pg::Shader s;
    s.code_hash[0] = p[0].hash;
    s.code_hash[1] = ProgramWordHash(f.data() + p[0].code, p[0].bytes);
    s.code_size = p[0].bytes;
    s.rt = rts[0];
    s.rt.hw_stage = GCN_HW_CS, s.rt.sw_stage = GCN_SW_COMPUTE;
    s.code_addr = 0x100000;
    AmdGpu::Buffer v = MakeBuffer("s64", 0);
    memcpy(s.ud, &v, sizeof(v));
    const size_t footer = f.size() - 28;
    Bytes foot(f.begin() + footer, f.end());
    foot.resize(64, 0); // the recompiler reads the footer in one piece of its own size: what follows it in memory is zero
    s.reads.push_back({s.code_addr + (footer - p[0].code), foot});
    Bytes desc(16);
    memcpy(desc.data(), &v, 16);
    desc.resize(48, 0);
    s.reads.push_back({0x200000, desc});
    s.id = pg::ShaderId(s.code_hash, s.code_size, s.rt, 0, 0);
    pg::Pipeline k;
    k.kind = 'c';
    k.vs = s.id;
    const uint64_t threads = 8;
    k.rest.assign((const char*)&threads, sizeof(threads));
    k.id = pg::PipelineId(k.kind, k.vs, k.ps, k.rest.data(), k.rest.size());
    pg::Recorder r;
    if (!r.Open(file, 1)) return 1;
    r.Add(s, f.data() + p[0].code, s.code_size);
    r.AddPipeline(k);
    r.Close();
    return 0;
}

static int SameRecords(const std::string& a, const std::string& b) {
    namespace pg = ps4gnm_guest;
    pg::Contents x, y;
    if (!pg::Load(a, &x) || !pg::Load(b, &y)) return fprintf(stderr, "cannot read\n"), 1;
    Check(x.shaders.size() == y.shaders.size() && x.pipelines.size() == y.pipelines.size() && x.code == y.code, "shaders, pipelines, programs");
    for (const pg::Shader& s : x.shaders) {
        const auto it = y.shader_at.find(s.id);
        Check(it != y.shader_at.end(), "the shader");
        if (it == y.shader_at.end()) continue;
        const pg::Shader& t = y.shaders[it->second];
        bool same = s.reads.size() == t.reads.size() && !memcmp(s.ud, t.ud, sizeof(s.ud)) && s.code_addr == t.code_addr;
        for (size_t i = 0; same && i < s.reads.size(); ++i) same = s.reads[i].addr == t.reads[i].addr && s.reads[i].bytes == t.reads[i].bytes;
        Check(same, "the memory it read");
    }
    return g_failed;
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
    if (mode == "listrec") return MakeListRecord(argv[2]);
    if (mode == "same") return SameRecords(argv[2], argv[3]);
    char dir[] = "/tmp/gnm-extract-test.XXXXXX";
    if (!mkdtemp(dir)) return 1;
    TestPsarc(dir);
    TestPrograms();
    TestPlainVertex();
    TestLz4();
    TestDat1(dir);
    TestFetchLayout();
    TestGuestList();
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
