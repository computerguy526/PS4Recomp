// SPDX-License-Identifier: GPL-2.0-or-later
// gnm-extract: the GCN programs in a shader file's bytes, whatever the engine packs around them: the code
// ends in the "OrbShdr" footer and follows a GNM shader header ("Shdr").
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "gcn_recompiler.h"

namespace gnm_extract {

inline uint64_t Fnv(const void* d, size_t n, uint64_t h = 1469598103934665603ull) {
    const uint8_t* p = (const uint8_t*)d;
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

inline uint32_t U32(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

struct Program {
    size_t code = 0;    // offset in the file
    uint32_t bytes = 0; // of code
    uint64_t hash = 0;  // of the code and the footer's hash
};

inline std::vector<Program> FindPrograms(const uint8_t* d, size_t n) {
    std::vector<Program> out;
    for (size_t p = 0; p + 28 <= n; ++p) {
        if (d[p] != 'O' || memcmp(d + p, "OrbShdr", 7)) continue;
        const uint32_t len = U32(d + p + 8) >> 8;
        // the first instruction, s_mov_b32 vcc_hi, <k>, says where the footer is: (k + 1) * 8 bytes on
        for (size_t q = p; q >= 4 && len >= 8;) {
            q -= 4;
            if (U32(d + q) != 0xBEEB03FFu || q + (uint64_t)(U32(d + q + 4) + 1ull) * 8 != p) continue;
            if (q + len <= n) out.push_back({q, len, Fnv(d + p + 16, 8, Fnv(d + q, len))});
            break;
        }
    }
    return out;
}

// The register state the GNM header of the program at `code` gives it, as a Liverpool register file.
struct Header {
    bool ok = false;
    gcn_hw_stage hw = GCN_HW_CS;
    gcn_sw_stage sw = GCN_SW_COMPUTE;
    std::vector<uint32_t> regs;
    std::vector<std::pair<uint8_t, uint8_t>> exports; // vertex: semantic, parameter
    std::vector<uint16_t> inputs;                     // pixel: semantic and flags
};

inline Header ParseHeader(const uint8_t* d, size_t code) {
    Header h;
    size_t s = code;
    for (;; --s) {
        if (s + 52 <= code && !memcmp(d + s, "Shdr", 4) && !(s >= 3 && !memcmp(d + s - 3, "Orb", 3))) break;
        if (!s || code - s > 4096) return h;
    }
    const uint8_t *p = d + s, *r = p + 24;
    const uint32_t slots = U32(p + 16) >> 24; // input usage slots, one dword each
    h.regs.assign(0x10000, 0);
    std::vector<uint32_t>& R = h.regs;
    R[0xA204] = 1u << 19; // PA_CL_CLIP_CNTL: depth 0..1
    const auto inside = [&](const uint8_t* q, size_t k) { return q + k <= d + code; };
    if (p[8] == 1) {
        h.hw = GCN_HW_VS, h.sw = GCN_SW_VERTEX;
        R[0x2C4A] = U32(r + 8), R[0x2C4B] = U32(r + 12);   // SPI_SHADER_PGM_RSRC1/2_VS
        R[0xA1B1] = U32(r + 16), R[0xA1C3] = U32(r + 20), R[0xA207] = U32(r + 24);
        const uint8_t* q = r + 32 + slots * 4 + r[28] * 4u;
        for (uint32_t i = 0; i < r[29] && inside(q + 2 * i, 2); ++i) h.exports.push_back({q[2 * i], (uint8_t)(q[2 * i + 1] & 31)});
    } else if (p[8] == 2) {
        h.hw = GCN_HW_PS, h.sw = GCN_SW_FRAGMENT;
        R[0x2C0A] = U32(r + 8), R[0x2C0B] = U32(r + 12);
        R[0xA1C4] = U32(r + 16), R[0xA1C5] = U32(r + 20), R[0xA1B3] = U32(r + 24), R[0xA1B4] = U32(r + 28);
        R[0xA1B6] = U32(r + 32), R[0xA1B8] = U32(r + 36), R[0xA203] = U32(r + 40), R[0xA08F] = U32(r + 44);
        const uint8_t* q = r + 52 + slots * 4;
        for (uint32_t i = 0; i < r[48] && inside(q + 2 * i, 2); ++i) h.inputs.push_back((uint16_t)(q[2 * i] | q[2 * i + 1] << 8));
    } else if (p[8] == 4) {
        R[0x2E12] = U32(r + 8), R[0x2E13] = U32(r + 12);
        for (int i = 0; i < 3; ++i) R[0x2E07 + i] = U32(r + 16 + 4 * i);
    } else {
        return h; // hull, domain, geometry: not prepared
    }
    h.ok = true;
    return h;
}

inline uint64_t ThreadsPerGroup(const Header& h) {
    uint64_t n = 1;
    for (int i = 0; i < 3; ++i) n *= std::max<uint32_t>(1, h.regs[0x2E07 + i] & 0xffff);
    return n;
}

// Structured buffers' strides are in their descriptors, which are not in the file; but the code reads a
// record's fields at fixed offsets. For every descriptor loaded from a path (see translate.h), the
// highest byte an indexed access reaches: a linear scan that follows scalar loads and moves.
inline std::map<std::string, uint32_t> RecordBytes(const uint8_t* code, size_t bytes) {
    static const uint8_t kSize[32] = {4, 8, 12, 16, 4, 8, 12, 16, 1, 1, 2, 2, 4, 8, 16, 12, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 2, 0, 4, 8, 16, 12};
    std::map<uint32_t, std::string> reg{{0, "u0"}}; // scalar register -> where the pointer or descriptor in it was read
    std::map<std::string, uint32_t> out;
    const size_t n = bytes / 4;
    const auto w = [&](size_t i) { return i < n ? U32(code + i * 4) : 0u; };
    for (size_t i = 0; i < n;) {
        const uint32_t x = w(i), y = w(i + 1), top = x >> 26;
        size_t len = 1;
        if (!(x >> 31)) { // VOP1/2/C
            const uint32_t op = x >> 25;
            if ((x & 0x1ff) == 255 || op == 0x20 || op == 0x21) len = 2;
        } else if (x >> 30 == 2) { // scalar
            if (x >> 23 == 0x17d) len += (x & 0xff) == 255;
            else if (x >> 23 == 0x17f) {}
            else if (x >> 28 == 0xb && x >> 23 != 0x17e) len += ((x >> 23) & 31) == 21;
            else len += (x & 0xff) == 255 || ((x >> 8) & 0xff) == 255;
            if (x >> 23 != 0x17f && x >> 23 != 0x17e) {
                const uint32_t sd = (x >> 16) & 0x7f, op = (x >> 8) & 0xff, s0 = x & 0xff;
                const auto from = reg.find(s0);
                const std::string v = x >> 23 == 0x17d && (op == 3 || op == 4) && s0 < 104 && from != reg.end() ? from->second : "";
                reg.erase(sd);
                if (!v.empty()) reg[sd] = v; // s_mov
            }
        } else if (x >> 27 == 0x18) { // s_load / s_buffer_load
            const uint32_t op = (x >> 22) & 31, sd = (x >> 15) & 0x7f, imm = (x >> 8) & 1, off = x & 0xff;
            len += !imm && off == 255;
            if (op < 5) {
                const auto base = reg.find(((x >> 9) & 0x3f) * 2);
                const std::string p = base == reg.end() || (!imm && off != 255) ? "" : base->second;
                for (uint32_t k = sd; k < sd + (1u << op); ++k) reg.erase(k);
                char at[16];
                for (uint32_t k = 0; !p.empty() && k < (1u << op); k += 2) {
                    snprintf(at, sizeof(at), ">%x", (imm ? off * 4 : y) + 4 * k);
                    reg[sd + k] = p + at;
                }
            }
        } else if (top == 0x34 || top == 0x36 || top == 0x37 || top == 0x38 || top == 0x3a || top == 0x3c || top == 0x3e) {
            len = 2;
            const auto v = reg.find(((y >> 16) & 31) * 4);
            const uint32_t op = (x >> 18) & 0x7f, size = op < 32 ? kSize[op] : op >= 48 ? 4 : 0;
            if (top == 0x38 && ((x >> 13) & 1) && v != reg.end() && size) { // MUBUF, idxen
                uint32_t& m = out[v->second];
                m = std::max(m, (x & 0xfff) + size);
            }
        }
        i += len;
    }
    return out;
}

} // namespace gnm_extract
