// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - lean barriers: threadgroup barriers of a compute text that order only threadgroup
// memory when nothing in the text writes device memory or textures before them.
//
// The recompiler gives every barrier of a compute shader mem_device | mem_threadgroup | mem_texture: the
// guest's s_barrier, and also the barriers SharedMemoryBarrierPass adds to order LDS between the SIMD groups
// of a wave64 workgroup (GCN runs them in lock step, Metal does not). The device and texture flags make each
// barrier wait for the threadgroup's device and texture accesses in flight (the Uncharted 4 CS that
// EmitLdsBarrier fixed: 7.3 -> 3.3 ms). They order nothing when the threadgroup wrote no device memory and no
// texture before the barrier: no write before it, no write it could make visible.
//
// The rule (LeanBarriersCheck), on the MSL text as SPIRV-Cross writes it (braces on their own lines):
//   - a kernel; no atomics anywhere; no device memory that is not const (buffers, casts, helper parameters;
//     SPIRV-Cross's spvUnsafeArray template, which only declares accessors, is skipped); no read_write texture;
//   - every texture write (".write(") is in the kernel, after the last barrier with device or texture flags,
//     and in no loop (a loop's back edge would bring a write before a barrier of a later iteration).
// Then LeanBarriers drops mem_device and mem_texture from every threadgroup_barrier (mem_threadgroup stays;
// a barrier with none left gets mem_none, still an execution barrier). simdgroup barriers are not touched.
//
// PS4_GNM_LEAN_BARRIERS=1: every compute text the rule passes; =<text hash>[,...]: only those (the hash of
// the text before the loop budget, as "loop budget exhausted (msl <hash> ...)" names it). Off by default.
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <unordered_set>
#include <vector>

namespace ps4gnm {

struct LeanBarrierWords {
    bool all = false;
    std::unordered_set<uint64_t> texts;
    bool On() const { return all || !texts.empty(); }
    bool Wants(uint64_t id) const { return all || texts.count(id) != 0; }
};

inline LeanBarrierWords ParseLeanBarriers(const char* s) {
    LeanBarrierWords w;
    if (!s || !*s || !strcmp(s, "0")) return w;
    if (!strcmp(s, "1") || !strcmp(s, "all")) {
        w.all = true;
        return w;
    }
    while (*s) {
        while (*s == ',' || *s == ' ') ++s;
        if (!*s) break;
        char* end = nullptr;
        const unsigned long long h = strtoull(s, &end, 16);
        if (end != s && (*end == ',' || *end == ' ' || *end == 0)) w.texts.insert((uint64_t)h);
        while (*end && *end != ',') ++end; // a malformed entry is skipped
        s = end;
    }
    return w;
}

namespace lean_detail {

inline std::vector<std::string> Lines(const std::string& s) {
    std::vector<std::string> out;
    for (size_t at = 0; at <= s.size();) {
        size_t end = s.find('\n', at);
        if (end == std::string::npos) end = s.size();
        out.push_back(s.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

inline std::string Code(const std::string& line) {
    const size_t p = line.find_first_not_of(" \t");
    return p == std::string::npos ? std::string() : line.substr(p);
}

inline bool StartsWith(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

inline bool IsIdent(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

// a "device" word not directly after "const "
inline bool HasWritableDevice(const std::string& line) {
    for (size_t at = 0; (at = line.find("device", at)) != std::string::npos; at += 6) {
        if (at > 0 && IsIdent(line[at - 1])) continue;
        if (at + 6 < line.size() && IsIdent(line[at + 6])) continue;
        if (at >= 6 && line.compare(at - 6, 6, "const ") == 0) continue;
        return true;
    }
    return false;
}

inline bool IsFlaggedBarrier(const std::string& line) {
    const size_t at = line.find("threadgroup_barrier(");
    if (at == std::string::npos) return false;
    const size_t end = line.find(')', at);
    const std::string args = line.substr(at, end == std::string::npos ? std::string::npos : end - at);
    return args.find("mem_device") != std::string::npos || args.find("mem_texture") != std::string::npos;
}

} // namespace lean_detail

// Whether the text passes the rule above; why: the first reason it does not.
inline bool LeanBarriersCheck(const std::string& msl, std::string* why = nullptr) {
    using namespace lean_detail;
    auto no = [&](const char* r) {
        if (why) *why = r;
        return false;
    };
    const std::vector<std::string> lines = Lines(msl);
    size_t kernel = lines.size();
    for (size_t i = 0; i < lines.size(); ++i)
        if (StartsWith(Code(lines[i]), "kernel ")) {
            kernel = i;
            break;
        }
    if (kernel == lines.size()) return no("not a kernel");
    // pass 1: writable memory, atomics, the last flagged barrier
    bool in_unsafe_array = false;
    size_t last_flagged = SIZE_MAX, any_barrier = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string c = Code(lines[i]);
        if (StartsWith(c, "struct spvUnsafeArray")) in_unsafe_array = true;
        if (in_unsafe_array) {
            if (StartsWith(c, "};")) in_unsafe_array = false;
            continue;
        }
        if (c.find("atomic") != std::string::npos) return no("atomics");
        if (c.find("access::read_write") != std::string::npos) return no("read_write texture");
        if (HasWritableDevice(c)) return no("writable device memory");
        if (c.find(".write(") != std::string::npos && i < kernel) return no("texture write outside the kernel");
        if (IsFlaggedBarrier(c)) last_flagged = i, ++any_barrier;
    }
    if (!any_barrier) return no("no barrier with device or texture flags");
    // pass 2: texture writes after the last flagged barrier, in no loop
    std::vector<int> loop_depths; // brace depth inside each open loop body
    int depth = 0;
    bool loop_next = false;
    for (size_t i = kernel; i < lines.size(); ++i) {
        const std::string c = Code(lines[i]);
        if (c == "{") {
            ++depth;
            if (loop_next) loop_depths.push_back(depth), loop_next = false;
            continue;
        }
        if (StartsWith(c, "}")) {
            if (!loop_depths.empty() && loop_depths.back() == depth) loop_depths.pop_back();
            --depth;
            continue;
        }
        if (StartsWith(c, "for (") || StartsWith(c, "while (") || c == "do") {
            loop_next = true;
            if (c.find('{') != std::string::npos) return no("loop with its brace on the same line");
            continue;
        }
        if (c.find(".write(") != std::string::npos) {
            if (last_flagged != SIZE_MAX && i < last_flagged) return no("texture write before a barrier");
            if (!loop_depths.empty()) return no("texture write in a loop");
        }
    }
    return true;
}

// The text with mem_device / mem_texture dropped from its threadgroup barriers (no check: LeanBarriersCheck
// first). n: barriers changed.
inline std::string LeanBarriers(const std::string& msl, uint32_t* n = nullptr) {
    std::string out;
    out.reserve(msl.size());
    uint32_t changed = 0;
    size_t at = 0;
    const std::string tag = "threadgroup_barrier(";
    for (size_t p; (p = msl.find(tag, at)) != std::string::npos;) {
        const size_t end = msl.find(')', p);
        if (end == std::string::npos) break;
        const std::string args = msl.substr(p + tag.size(), end - p - tag.size());
        out.append(msl, at, p - at);
        if (args.find("mem_device") != std::string::npos || args.find("mem_texture") != std::string::npos) {
            out += tag;
            out += args.find("mem_threadgroup") != std::string::npos ? "mem_flags::mem_threadgroup" : "mem_flags::mem_none";
            out += ')';
            ++changed;
        } else {
            out.append(msl, p, end + 1 - p);
        }
        at = end + 1;
    }
    out.append(msl, at, std::string::npos);
    if (n) *n = changed;
    return out;
}

} // namespace ps4gnm
