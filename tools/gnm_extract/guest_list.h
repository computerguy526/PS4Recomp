// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * gnm-extract: a title's shader list that can be shared, and the record (ps4_gnm_guest_record.h) a player's machine
 * makes of it from its own game files.
 *
 * A record (<title cache>/guest.rec) names every shader and pipeline play met, and holds what translating them
 * again needs: the program bytes and the guest memory the translation read. Program bytes are the game's, so a
 * record is never shared. The list keeps everything of a record but those bytes:
 *
 *   - the shader, variant, pipeline and first-use records without programs and memory (Serialize lists_only);
 *   - per shader, how to make each piece of memory its translation read again (a Recipe):
 *       'F' bytes of the program's own file, at an offset from the program (its footer, the end of its code)
 *       'Z' zeros
 *       'L' a fetch shader (generated at run time by the game's graphics library, not stored in any game file) as the
 *           plain vertex layout it was made from (FetchLayout: per attribute buffer table entry, components, offset,
 *           step, formats, destination VGPR); no instructions are listed, GenerateFetch writes the shader again
 *       'S' resource state: buffer, texture and sampler descriptors (formats, sizes, guest addresses)
 *     A piece that looks like program code ("OrbShdr"/"Shdr" marks, s_endpgm, s_setpc) is
 *     never state: it is zeros in the list (a neighbouring program a fixed-size read swept up); the list's maker
 *     keeps only shaders that translate to the same text that way.
 *   - hints: which game files hold the programs (a path, or an archive and offset), so that the first start reads
 *     those first.
 *
 * Rehydrate: the programs are found in the player's game files by the hash the renderer keys them with
 * (code_hash[0]: FNV of the code and the footer's hash, as gcn_file.h FindPrograms), checked with code_hash[1]
 * (WordHash), and the record is written as the renderer would have: the game's preparation before the first frame
 * then translates and builds everything of it, behind the progress card.
 *
 * No game bytes in here and nothing decrypted: the player's own extracted dump is read.
 */
#pragma once

#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "ps4_gnm_guest_record.h"

namespace gnm_extract {

// ps4_gnm_shader_cache.mm WordHash: Key::code_hash[1].
inline uint64_t ProgramWordHash(const uint8_t* p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0xBF58476D1CE4E5B9ull;
        h ^= h >> 31;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 0x94D049BB133111EBull;
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBull;
    return h ^ (h >> 31);
}

// ---- fetch shaders as vertex layouts ----
// A fetch shader is generated at run time by the graphics library from the draw's vertex input description; it is in no game
// file. The list keeps that description as plain data per attribute (which entry of the vertex buffer table, how many
// components, the instruction offset, the instance step, the typed-load formats, the destination VGPR) and no instructions:
// on the player's machine GenerateFetch writes the fetch shader again, word for word, in the form the translator reads
// (shader_recompiler/frontend/fetch_shader.cpp). A span whose words are not exactly what GenerateFetch writes from the layout
// read out of them is no fetch shader here (ParseFetchLayout is strict: it regenerates and compares).
struct FetchAttr {
    uint8_t dest_vgpr = 0;     // first VGPR of the attribute's components
    uint8_t num_elements = 1;  // components, 1..4
    uint8_t sgpr_base = 0;     // user SGPR pair holding the pointer to the vertex buffer table
    uint8_t dword_offset = 0;  // the attribute's V# in that table, in dwords
    uint8_t instance_step = 0; // 0 vertex rate; 1, 2 step rate registers; 3 per instance
    uint8_t group = 0;         // the descriptors of one group are loaded together before their attributes are
    uint8_t typed = 0;         // 1: the format comes from the instruction (dfmt, nfmt), 0: from the V#
    uint8_t dfmt = 0, nfmt = 0;
    uint16_t inst_offset = 0;  // byte offset added to the buffer address (12 bits)
    bool operator==(const FetchAttr&) const = default;
};
struct FetchLayout {
    int8_t vertex_offset_sgpr = -1;   // SGPR added to the vertex index, -1 none
    int8_t instance_offset_sgpr = -1; // SGPR added to the instance index, -1 none
    uint8_t first_sgpr = 0;           // the first SGPR quad the descriptors are loaded into
    std::vector<FetchAttr> attrs;
    bool operator==(const FetchLayout&) const = default;
};
constexpr size_t kFetchMaxAttrs = 64;

// The words of the fetch shader of a layout (empty: the layout cannot be written).
inline std::vector<uint32_t> GenerateFetch(const FetchLayout& l) {
    std::vector<uint32_t> w;
    if (l.attrs.empty() || l.attrs.size() > kFetchMaxAttrs) return {};
    for (const FetchAttr& a : l.attrs)
        if (a.num_elements < 1 || a.num_elements > 4 || a.sgpr_base > 126 || a.inst_offset > 4095 || a.dfmt > 15 || a.nfmt > 7) return {};
    const auto vadd = [](uint32_t v, uint32_t sgpr) { return (37u << 25) | (v << 17) | (v << 9) | sgpr; }; // v_add_i32 v, s, v
    if (l.vertex_offset_sgpr >= 0) w.push_back(vadd(0, (uint32_t)l.vertex_offset_sgpr));
    if (l.instance_offset_sgpr >= 0) w.push_back(vadd(3, (uint32_t)l.instance_offset_sgpr));
    for (size_t i = 0; i < l.attrs.size();) {
        size_t e = i;
        while (e < l.attrs.size() && l.attrs[e].group == l.attrs[i].group) ++e;
        for (size_t k = i; k < e; ++k) { // s_load_dwordx4 sdst, s[base:+1], offset
            const FetchAttr& a = l.attrs[k];
            w.push_back(0xC0000000u | (2u << 22) | ((l.first_sgpr + 4u * (uint32_t)(k - i)) << 15) | ((a.sgpr_base / 2u) << 9) | (1u << 8) | a.dword_offset);
        }
        w.push_back(0xBF8C007Fu); // s_waitcnt lgkmcnt(0)
        for (size_t k = i; k < e; ++k) { // buffer_load_format / tbuffer_load_format, index addressing
            const FetchAttr& a = l.attrs[k];
            const uint32_t srsrc = (l.first_sgpr + 4u * (uint32_t)(k - i)) / 4u, op = a.num_elements - 1u;
            const uint32_t w1 = a.instance_step | ((uint32_t)a.dest_vgpr << 8) | (srsrc << 16) | (128u << 24);
            if (a.typed) w.push_back(0xE8000000u | a.inst_offset | (1u << 13) | (op << 16) | ((uint32_t)a.dfmt << 19) | ((uint32_t)a.nfmt << 23));
            else w.push_back(0xE0000000u | a.inst_offset | (1u << 13) | (op << 18));
            w.push_back(w1);
        }
        i = e;
    }
    w.push_back(0xBF8C0000u); // s_waitcnt 0
    w.push_back(0xBE802000u); // s_setpc_b64 s[0:1]
    return w;
}

// The layout of the fetch shader at words[0..n) and how many words it takes, or false. Strict: the words must be exactly
// what GenerateFetch writes from the layout found.
inline bool ParseFetchLayout(const uint32_t* words, size_t n, FetchLayout* out, size_t* used) {
    FetchLayout l;
    size_t i = 0;
    const auto vadd = [&](uint32_t v, int8_t* sgpr) {
        if (i < n && (words[i] >> 25) == 37u && ((words[i] >> 17) & 255) == v && ((words[i] >> 9) & 255) == v && (words[i] & 511) < 16) {
            *sgpr = (int8_t)(words[i] & 511);
            ++i;
        }
    };
    vadd(0, &l.vertex_offset_sgpr);
    vadd(3, &l.instance_offset_sgpr);
    bool first = true;
    for (uint32_t group = 0; i < n && (words[i] & 0xFFC00000u) == (0xC0000000u | (2u << 22)); ++group) {
        std::map<uint32_t, std::pair<uint32_t, uint32_t>> quads; // sdst -> (sbase, dword offset)
        for (; i < n && (words[i] & 0xFFC00000u) == (0xC0000000u | (2u << 22)); ++i) {
            const uint32_t sdst = (words[i] >> 15) & 127;
            if (first) l.first_sgpr = (uint8_t)sdst, first = false;
            quads[sdst] = {((words[i] >> 9) & 63) * 2, words[i] & 255};
        }
        if (i >= n || words[i] != 0xBF8C007Fu) return false;
        ++i;
        size_t loads = 0;
        while (i + 2 <= n && ((words[i] >> 26) == 0x38 || (words[i] >> 26) == 0x3a)) {
            const bool typed = (words[i] >> 26) == 0x3a;
            const uint32_t w0 = words[i], w1 = words[i + 1];
            const auto q = quads.find(((w1 >> 16) & 31) * 4);
            if (q == quads.end() || l.attrs.size() >= kFetchMaxAttrs) return false;
            FetchAttr a;
            a.dest_vgpr = (w1 >> 8) & 255;
            const uint32_t op = (w0 >> (typed ? 16 : 18)) & (typed ? 7 : 127);
            if (op > 3) return false; // buffer_load_format_x .. _xyzw only
            a.num_elements = (uint8_t)(op + 1);
            a.sgpr_base = (uint8_t)q->second.first;
            a.dword_offset = (uint8_t)q->second.second;
            a.instance_step = w1 & 255;
            a.group = (uint8_t)group;
            a.typed = typed;
            a.dfmt = typed ? (w0 >> 19) & 15 : 0;
            a.nfmt = typed ? (w0 >> 23) & 7 : 0;
            a.inst_offset = w0 & 4095;
            l.attrs.push_back(a);
            ++loads, i += 2;
        }
        if (!loads || loads != quads.size()) return false;
    }
    if (i + 2 > n || l.attrs.empty()) return false;
    i += 2; // the closing wait and s_setpc_b64 are part of what GenerateFetch writes and is compared below
    const std::vector<uint32_t> back = GenerateFetch(l);
    if (back.size() != i || memcmp(back.data(), words, i * 4)) return false;
    *out = std::move(l);
    *used = i;
    return true;
}

// ---- the list maker's recognizer of shader heap memory (never written to a list) ----
// A span the translator read at a fetch shader's address lies in the game's shader heap; its words are fetch-shader-like
// instructions (with a layout this writer makes, or something near it) or a neighbour's data and code. The maker takes
// such a span for heap memory: whatever of it is not the program's file or a layout is zeros in the list. The recognizer
// reads a word run as the loads of a fetch shader and says how long it is; it keeps nothing of what it read.
struct Field {
    uint8_t shift, width;
};
struct Format {
    uint8_t kind, dwords;
    uint32_t fixed_mask, fixed_value; // of the first dword
    std::vector<Field> fields;        // over all dwords: dword = shift / 32
};
inline const std::vector<Format>& LooseFormats() {
    static const std::vector<Format> f = {
        // 1 SMRD s_load_*: op 26:22, sdst 21:15, sbase 14:9, imm 8, offset 7:0
        {1, 1, 0xF8000000u, 0xC0000000u, {{22, 5}, {15, 7}, {9, 6}, {8, 1}, {0, 8}}},
        // 2 MUBUF buffer_load_format_*: offset 11:0, offen 12, idxen 13, glc 14, addr64 15, lds 16, op 24:18; vaddr, vdata, srsrc, slc, tfe, soffset
        {2, 2, 0xFC020000u | (1u << 25), 0xE0000000u, {{0, 12}, {12, 1}, {13, 1}, {14, 1}, {15, 1}, {16, 1}, {18, 7}, {32, 8}, {40, 8}, {48, 5}, {54, 1}, {55, 1}, {56, 8}}},
        // 3 MTBUF tbuffer_load_format_*: offset, offen, idxen, glc, addr64, op 18:16, dfmt 22:19, nfmt 25:23; dword 2 as MUBUF
        {3, 2, 0xFC000000u, 0xE8000000u, {{0, 12}, {12, 1}, {13, 1}, {14, 1}, {15, 1}, {16, 3}, {19, 4}, {23, 3}, {32, 8}, {40, 8}, {48, 5}, {54, 1}, {55, 1}, {56, 8}}},
        // 4 SOPP (s_waitcnt, s_nop): op 22:16, simm16
        {4, 1, 0xFF800000u, 0xBF800000u, {{16, 7}, {0, 16}}},
        // 5 SOP1 (s_setpc_b64, s_mov): sdst 22:16, op 15:8, ssrc0 7:0
        {5, 1, 0xFF800000u, 0xBE800000u, {{16, 7}, {8, 8}, {0, 8}}},
        // 6 VOP1 (v_mov, conversions): vdst 24:17, op 16:9, src0 8:0
        {6, 1, 0xFE000000u, 0x7E000000u, {{17, 8}, {9, 8}, {0, 9}}},
        // 7 VOP2 (index arithmetic for instancing): op 30:25, vdst 24:17, vsrc1 16:9, src0 8:0
        {7, 1, 0x80000000u, 0x00000000u, {{25, 6}, {17, 8}, {9, 8}, {0, 9}}},
    };
    return f;
}
struct LooseOp {
    uint8_t kind = 0;
    std::vector<uint32_t> fields;
    bool has_literal = false;
    uint32_t literal = 0;
};
inline bool LooseHasLiteral(const Format& f, const std::vector<uint32_t>& v) {
    switch (f.kind) {
    case 1: return v[3] == 0 && v[4] == 255; // SMRD offset in a literal
    case 5: return v[2] == 255;
    case 6: return v[2] == 255;
    case 7: return v[3] == 255 || v[0] == 0x20 || v[0] == 0x21; // v_madmk / v_madak carry one
    default: return false;
    }
}
inline void EncodeLoose(const LooseOp& op, std::vector<uint32_t>* out) {
    for (const Format& f : LooseFormats()) {
        if (f.kind != op.kind || op.fields.size() != f.fields.size()) continue;
        uint32_t w[2] = {f.fixed_value, 0};
        for (size_t i = 0; i < f.fields.size(); ++i) {
            const Field& x = f.fields[i];
            w[x.shift / 32] |= (op.fields[i] & ((1u << x.width) - 1)) << (x.shift % 32);
        }
        for (int d = 0; d < f.dwords; ++d) out->push_back(w[d]);
        if (op.has_literal) out->push_back(op.literal);
        return;
    }
}
// The run of loads at words[0..n) up to and with s_setpc_b64, or false. *used: words it takes.
inline bool DecodeLoose(const uint32_t* words, size_t n, std::vector<LooseOp>* ops, size_t* used) {
    ops->clear();
    size_t i = 0, loads = 0;
    while (i < n && ops->size() < 256) {
        const Format* fit = nullptr;
        for (const Format& f : LooseFormats())
            if ((words[i] & f.fixed_mask) == f.fixed_value && i + f.dwords <= n) {
                fit = &f;
                break;
            }
        if (!fit) return false;
        LooseOp op;
        op.kind = fit->kind;
        for (const Field& x : fit->fields) op.fields.push_back((words[i + x.shift / 32] >> (x.shift % 32)) & ((1u << x.width) - 1));
        op.has_literal = LooseHasLiteral(*fit, op.fields);
        const size_t len = fit->dwords + (op.has_literal ? 1 : 0);
        if (i + len > n) return false;
        if (op.has_literal) op.literal = words[i + fit->dwords];
        // every bit must come back: reserved bits set mean another instruction
        std::vector<uint32_t> back;
        EncodeLoose(op, &back);
        if (back.size() != len || memcmp(back.data(), words + i, len * 4)) return false;
        if (op.kind == 4 && op.fields[0] == 1) return false; // s_endpgm: a program, not a fetch shader
        loads += op.kind == 1 || op.kind == 2 || op.kind == 3;
        ops->push_back(op);
        i += len;
        if (op.kind == 5 && op.fields[1] == 0x20) { // s_setpc_b64: the return
            *used = i;
            return loads > 0;
        }
    }
    return false;
}

// ---- recipes ----
struct Piece {
    char kind = 'S';
    uint32_t off = 0, len = 0; // in the span
    int64_t rel = 0;           // 'F': the file's bytes from program start + rel
    std::vector<uint8_t> bytes; // 'S'
    FetchLayout fetch; // 'L'
};
struct SpanRecipe {
    uint64_t addr = 0;
    uint32_t len = 0;
    std::vector<Piece> pieces;
};
struct Recipe {
    uint32_t code_len = 0; // bytes of program the record kept
    uint64_t code_addr = 0; // where the program was, and the user data registers (a lists-only record has neither)
    uint32_t ud[16] = {};
    std::vector<SpanRecipe> spans;
};

// Looks like program code: then it is no state.
inline bool LooksLikeCode(const uint8_t* p, size_t n) {
    for (size_t i = 0; i + 4 <= n; ++i)
        if (!memcmp(p + i, "Shdr", 4) || (i + 7 <= n && !memcmp(p + i, "OrbShdr", 7))) return true;
    for (size_t i = 0; i + 4 <= n; i += 4) {
        uint32_t w;
        memcpy(&w, p + i, 4);
        // s_endpgm, s_setpc_b64, s_swappc_b64, and s_mov_b32 vcc_hi, <literal>: the first instruction of every GNM program
        if (w == 0xBF810000u || (w & 0xFFFFFF00u) == 0xBE802000u || (w & 0xFFFFFF00u) == 0xBE802100u || w == 0xBEEB03FFu) return true;
    }
    return false;
}

// How to make the span again. file: the bytes of the program's file, program at `at`. why: set when code that is not the
// program's own was left out (zeros). False: never at present (kept for callers that check).
inline bool Classify(const ps4gnm_guest::Span& s, uint64_t code_addr, const uint8_t* file, size_t file_size, size_t at,
                     SpanRecipe* r, std::string* why) {
    r->addr = s.addr;
    r->len = (uint32_t)s.bytes.size();
    r->pieces.clear();
    const uint8_t* b = s.bytes.data();
    const size_t n = s.bytes.size();
    const int64_t rel0 = (int64_t)(s.addr - code_addr);
    const auto file_at = [&](size_t i) -> int64_t { return (int64_t)at + rel0 + (int64_t)i; };
    size_t i = 0;
    bool heap_code = false;
    size_t used_layout = 0;
    while (i < n) {
        size_t z = i;
        while (z < n && !b[z]) ++z;
        size_t f = i;
        while (f < n && file_at(f) >= 0 && file_at(f) < (int64_t)file_size && file[file_at(f)] == b[f]) ++f;
        // runs end on a dword boundary (a fetch shader after zeros starts with a zero byte), unless at the span's end
        if (z < n) z -= (z - i) % 4 && z - (z - i) % 4 > i ? (z - i) % 4 : 0;
        if (f < n) f -= (f - i) % 4 && f - (f - i) % 4 > i ? (f - i) % 4 : 0;
        if (std::max(z, f) - i >= 8 || (std::max(z, f) == n && std::max(z, f) > i)) {
            Piece p;
            if (f > z) p.kind = 'F', p.len = (uint32_t)(f - i), p.rel = rel0 + (int64_t)i;
            else p.kind = 'Z', p.len = (uint32_t)(z - i);
            p.off = (uint32_t)i;
            r->pieces.push_back(std::move(p));
            i += r->pieces.back().len;
            continue;
        }
        if (i % 4 == 0 && n - i >= 8) {
            std::vector<uint32_t> w((n - i) / 4);
            memcpy(w.data(), b + i, w.size() * 4);
            FetchLayout lay;
            size_t used = 0;
            if (ParseFetchLayout(w.data(), w.size(), &lay, &used)) {
                Piece p;
                p.kind = 'L', p.off = (uint32_t)i, p.len = (uint32_t)(used * 4), p.fetch = std::move(lay);
                r->pieces.push_back(std::move(p));
                i += used * 4;
                continue;
            }
            std::vector<LooseOp> ops;
            if (DecodeLoose(w.data(), w.size(), &ops, &used)) {
                // instructions of the shader heap that are no layout of this writer (words before a fetch shader that look
                // like loads as well): zeros, up to the layout inside them if there is one
                size_t j = 0;
                while (j < used && !ParseFetchLayout(w.data() + j, used - j, &lay, &used_layout)) ++j;
                heap_code = true;
                Piece z;
                z.kind = 'Z', z.off = (uint32_t)i, z.len = (uint32_t)(j * 4);
                if (z.len) r->pieces.push_back(std::move(z));
                if (j < used) {
                    Piece p;
                    p.kind = 'L', p.off = (uint32_t)(i + j * 4), p.len = (uint32_t)(used_layout * 4), p.fetch = std::move(lay);
                    r->pieces.push_back(std::move(p));
                    i += (j + used_layout) * 4;
                } else i += used * 4;
                continue;
            }
        }
        const size_t step = std::min<size_t>(4 - i % 4, n - i);
        if (r->pieces.empty() || r->pieces.back().kind != 'S') {
            Piece p;
            p.kind = 'S', p.off = (uint32_t)i;
            r->pieces.push_back(std::move(p));
        }
        Piece& p = r->pieces.back();
        p.bytes.insert(p.bytes.end(), b + i, b + i + step);
        p.len += (uint32_t)step;
        i += step;
    }
    // Code that is not the program's own (a neighbour in the game's shader heap that a fixed-size read swept up) is never
    // shared: it is zeros in the list. The translation needs no more than the program, its fetch shader and its resources;
    // the maker of a list checks that by translating every listed shader both ways (main.cpp --make-guest-list).
    // A span with a fetch shader or with code in it lies in the game's shader heap, where nothing is resource state: every
    // byte of it that is not the program's file or the fetch shader is zeros (a fragment of a neighbour has no mark).
    bool heap = heap_code;
    for (const Piece& p : r->pieces) heap |= p.kind == 'L' || (p.kind == 'S' && LooksLikeCode(p.bytes.data(), p.bytes.size()));
    for (Piece& p : r->pieces)
        if (heap && p.kind == 'S') {
            if (why && LooksLikeCode(p.bytes.data(), p.bytes.size())) *why = "code in guest memory that is not in the program's file: zeros";
            p.kind = 'Z';
            p.bytes.clear();
        }
    // neighbours: Z pieces in a row become one
    std::vector<Piece> joined;
    for (Piece& p : r->pieces) {
        if (!joined.empty() && p.kind == 'Z' && joined.back().kind == 'Z') joined.back().len += p.len;
        else joined.push_back(std::move(p));
    }
    r->pieces = std::move(joined);
    return true;
}

// The span's bytes again, or false.
inline bool Build(const SpanRecipe& r, const uint8_t* file, size_t file_size, size_t at, ps4gnm_guest::Span* out) {
    out->addr = r.addr;
    out->bytes.assign(r.len, 0);
    for (const Piece& p : r.pieces) {
        if ((uint64_t)p.off + p.len > r.len) return false;
        uint8_t* d = out->bytes.data() + p.off;
        switch (p.kind) {
        case 'Z': break;
        case 'S':
            if (p.bytes.size() != p.len) return false;
            memcpy(d, p.bytes.data(), p.len);
            break;
        case 'F': {
            const int64_t from = (int64_t)at + p.rel;
            if (from < 0 || from + (int64_t)p.len > (int64_t)file_size) return false;
            memcpy(d, file + from, p.len);
            break;
        }
        case 'L': {
            const std::vector<uint32_t> w = GenerateFetch(p.fetch);
            if (w.empty() || w.size() * 4 != p.len) return false;
            memcpy(d, w.data(), p.len);
            break;
        }
        default: return false;
        }
    }
    return true;
}

// ---- the list file ----
// Version 1 kept the fetch shaders as typed instructions; version 2 keeps vertex layouts (FetchLayout) and refuses version 1.
constexpr uint32_t kListVersion = 2;
// "PGL1", u32 version, u64 bytes unpacked, then zlib: u64 n + the lists-only record; u32 recipes {Id, Recipe: program bytes,
// address, user data, spans}; u32 hints.
struct GuestList {
    ps4gnm_guest::Contents contents; // no programs, no memory
    std::map<ps4gnm_guest::Id, Recipe> recipes;
    std::vector<std::string> hints;
};

namespace list_io {
struct Out {
    std::vector<uint8_t> b;
    void Raw(const void* p, size_t n) { b.insert(b.end(), (const uint8_t*)p, (const uint8_t*)p + n); }
    template <class T> void Pod(const T& v) { Raw(&v, sizeof(v)); }
};
struct In {
    const uint8_t *p, *end;
    bool ok = true;
    void Raw(void* d, size_t n) {
        if (!ok || (size_t)(end - p) < n) {
            ok = false;
            memset(d, 0, n);
            return;
        }
        memcpy(d, p, n);
        p += n;
    }
    template <class T> T Pod() {
        T v;
        Raw(&v, sizeof(v));
        return v;
    }
    size_t Count(size_t each) {
        const uint32_t n = Pod<uint32_t>();
        if (n > (size_t)(end - p) / std::max<size_t>(each, 1)) ok = false;
        return ok ? n : 0;
    }
};
} // namespace list_io

inline std::vector<uint8_t> WriteList(const GuestList& l) {
    list_io::Out o;
    const std::vector<uint8_t> rec = ps4gnm_guest::Serialize(l.contents, true);
    o.Pod((uint64_t)rec.size());
    o.Raw(rec.data(), rec.size());
    o.Pod((uint32_t)l.recipes.size());
    for (const auto& [id, r] : l.recipes) {
        o.Pod(id);
        o.Pod(r.code_len);
        o.Pod(r.code_addr);
        o.Raw(r.ud, sizeof(r.ud));
        o.Pod((uint32_t)r.spans.size());
        for (const SpanRecipe& s : r.spans) {
            o.Pod(s.addr);
            o.Pod(s.len);
            o.Pod((uint32_t)s.pieces.size());
            for (const Piece& p : s.pieces) {
                o.Pod((uint8_t)p.kind);
                o.Pod(p.off);
                o.Pod(p.len);
                if (p.kind == 'F') o.Pod(p.rel);
                if (p.kind == 'S') o.Raw(p.bytes.data(), p.bytes.size());
                if (p.kind == 'L') {
                    o.Pod(p.fetch.vertex_offset_sgpr);
                    o.Pod(p.fetch.instance_offset_sgpr);
                    o.Pod(p.fetch.first_sgpr);
                    o.Pod((uint8_t)p.fetch.attrs.size());
                    for (const FetchAttr& a : p.fetch.attrs) {
                        o.Pod(a.dest_vgpr), o.Pod(a.num_elements), o.Pod(a.sgpr_base), o.Pod(a.dword_offset);
                        o.Pod(a.instance_step), o.Pod(a.group), o.Pod(a.typed), o.Pod(a.dfmt), o.Pod(a.nfmt), o.Pod(a.inst_offset);
                    }
                }
            }
        }
    }
    o.Pod((uint32_t)l.hints.size());
    for (const std::string& h : l.hints) {
        o.Pod((uint32_t)h.size());
        o.Raw(h.data(), h.size());
    }
    uLongf zn = compressBound(o.b.size());
    std::vector<uint8_t> out(16 + zn);
    memcpy(out.data(), "PGL1", 4);
    const uint32_t version = kListVersion;
    const uint64_t raw = o.b.size();
    memcpy(out.data() + 4, &version, 4);
    memcpy(out.data() + 8, &raw, 8);
    if (compress2(out.data() + 16, &zn, o.b.data(), o.b.size(), 9) != Z_OK) return {};
    out.resize(16 + zn);
    return out;
}

// *why: what is wrong when false (a list of another format version is refused, never half read)
inline bool ReadList(const uint8_t* data, size_t n, GuestList* l, std::string* why = nullptr) {
    std::string unused;
    std::string& w = why ? *why : unused;
    if (n < 16 || memcmp(data, "PGL1", 4)) return w = "not a shader list", false;
    uint32_t version;
    uint64_t raw;
    memcpy(&version, data + 4, 4);
    memcpy(&raw, data + 8, 8);
    if (version != kListVersion)
        return w = "list format version " + std::to_string(version) + ", this build reads version " + std::to_string(kListVersion), false;
    if (raw > (1ull << 31)) return w = "damaged list", false;
    std::vector<uint8_t> b(raw);
    uLongf got = raw;
    if (uncompress(b.data(), &got, data + 16, n - 16) != Z_OK || got != raw) return false;
    list_io::In in{b.data(), b.data() + b.size()};
    const uint64_t rn = in.Pod<uint64_t>();
    if (!in.ok || rn > (uint64_t)(in.end - in.p)) return false;
    *l = GuestList{};
    ps4gnm_guest::Parse(in.p, rn, &l->contents);
    in.p += rn;
    for (size_t k = in.Count(16); k-- && in.ok;) {
        const ps4gnm_guest::Id id = in.Pod<ps4gnm_guest::Id>();
        Recipe r;
        r.code_len = in.Pod<uint32_t>();
        r.code_addr = in.Pod<uint64_t>();
        in.Raw(r.ud, sizeof(r.ud));
        for (size_t s = in.Count(16); s-- && in.ok;) {
            SpanRecipe sr;
            sr.addr = in.Pod<uint64_t>();
            sr.len = in.Pod<uint32_t>();
            for (size_t q = in.Count(9); q-- && in.ok;) {
                Piece p;
                p.kind = (char)in.Pod<uint8_t>();
                p.off = in.Pod<uint32_t>();
                p.len = in.Pod<uint32_t>();
                if (p.kind == 'F') p.rel = in.Pod<int64_t>();
                if (p.kind == 'S') {
                    if (p.len > (size_t)(in.end - in.p)) return false;
                    p.bytes.assign(in.p, in.p + p.len);
                    in.p += p.len;
                }
                if (p.kind == 'L') {
                    p.fetch.vertex_offset_sgpr = in.Pod<int8_t>();
                    p.fetch.instance_offset_sgpr = in.Pod<int8_t>();
                    p.fetch.first_sgpr = in.Pod<uint8_t>();
                    for (size_t n = in.Pod<uint8_t>(); n-- && in.ok;) {
                        FetchAttr a;
                        a.dest_vgpr = in.Pod<uint8_t>(), a.num_elements = in.Pod<uint8_t>(), a.sgpr_base = in.Pod<uint8_t>();
                        a.dword_offset = in.Pod<uint8_t>(), a.instance_step = in.Pod<uint8_t>(), a.group = in.Pod<uint8_t>();
                        a.typed = in.Pod<uint8_t>(), a.dfmt = in.Pod<uint8_t>(), a.nfmt = in.Pod<uint8_t>(), a.inst_offset = in.Pod<uint16_t>();
                        p.fetch.attrs.push_back(a);
                    }
                    if (GenerateFetch(p.fetch).size() * 4 != p.len) return false; // a layout that does not make its shader
                }
                sr.pieces.push_back(std::move(p));
            }
            r.spans.push_back(std::move(sr));
        }
        l->recipes[id] = std::move(r);
    }
    for (size_t k = in.Count(4); k-- && in.ok;) {
        const uint32_t m = in.Pod<uint32_t>();
        if (m > (size_t)(in.end - in.p)) return false;
        l->hints.emplace_back((const char*)in.p, m);
        in.p += m;
    }
    return in.ok;
}

// Where a program is in the game files the extractor read.
struct Located {
    const uint8_t* file = nullptr;
    size_t size = 0, at = 0;
};

// The record of everything of the list whose programs `find` locates. Shaders it cannot make are left out (play
// records them as before); pipelines, variants and uses stay. *made / *missing: shaders made / left out.
template <class Find>
ps4gnm_guest::Contents Rehydrate(const GuestList& l, Find&& find, size_t* made, size_t* missing) {
    ps4gnm_guest::Contents c;
    *made = *missing = 0;
    for (const ps4gnm_guest::Shader& s0 : l.contents.shaders) {
        const auto r = l.recipes.find(s0.id);
        Located loc;
        if (r == l.recipes.end() || !find(s0.code_hash[0], &loc) || loc.at + r->second.code_len > loc.size ||
            r->second.code_len < s0.code_size ||
            ProgramWordHash(loc.file + loc.at, s0.code_size) != s0.code_hash[1]) {
            ++*missing;
            continue;
        }
        ps4gnm_guest::Shader s = s0;
        s.reads.clear();
        s.code_addr = r->second.code_addr;
        memcpy(s.ud, r->second.ud, sizeof(s.ud));
        bool ok = true;
        for (const SpanRecipe& sr : r->second.spans) {
            ps4gnm_guest::Span sp;
            if (!(ok = Build(sr, loc.file, loc.size, loc.at, &sp))) break;
            s.reads.push_back(std::move(sp));
        }
        if (!ok) {
            ++*missing;
            continue;
        }
        const ps4gnm_guest::Id prog{s.code_hash[0], s.code_hash[1]};
        c.code.try_emplace(prog, std::vector<uint8_t>(loc.file + loc.at, loc.file + loc.at + r->second.code_len));
        c.shader_at[s.id] = c.shaders.size();
        c.shaders.push_back(std::move(s));
        ++*made;
    }
    c.variants = l.contents.variants;
    c.variant_at = l.contents.variant_at;
    c.pipelines = l.contents.pipelines;
    c.pipeline_at = l.contents.pipeline_at;
    c.uses = l.contents.uses;
    return c;
}

} // namespace gnm_extract
