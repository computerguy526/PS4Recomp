// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - PS4_GNM_WATCH=<addr>[,<addr>...] (diagnosis, default off): a change log of how the
 * renderer binds the guest surfaces at those addresses. Every image binding (sampled or storage)
 * and every colour target whose address is in the list is described by one line of text (format,
 * T# dst_sel, CB comp_swap, the Metal texture it got, its pixel format and swizzle, the lookup path
 * that found it); a line is printed only when the description of that (address, role) differs
 * from the last one printed, with the present index:
 *   [gnm-watch] p2786 CS 0x1100dc9400 img5 sampled 0x10ad34e000: fmt 9/0 sel 4567 view 6547 -> tex 0x6000... 90 3D swz rgba path volume
 * So a surface that is bound one way in most frames and another way in a few shows as a flip
 * between two lines at the presents where it happens, without a trace of every draw. An address in
 * the list that is a shader's code address watches every image that shader binds, and the first
 * 128 bytes of each buffer it reads (guest memory at the binding, logged when they change).
 * Tested by tests/gnmdriver/watch_unit.cpp.
 */
#pragma once

#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps4gnm_watch {

// "0x10ad34e000,0x1084220000" (hex with or without 0x, decimal not supported: guest addresses are
// written in hex everywhere in the logs; ',' ':' ';' or ' ' between them, so a list fits in a queue
// line whose commas separate words). Bad items are skipped.
inline std::vector<uint64_t> ParseList(const char* s) {
    std::vector<uint64_t> out;
    if (!s) return out;
    while (*s) {
        const auto sep = [](char c) { return c == ',' || c == ':' || c == ';' || c == ' '; };
        while (sep(*s)) ++s;
        if (!*s) break;
        char* end = nullptr;
        const uint64_t v = strtoull(s, &end, 16);
        if (end == s) { // not a number: skip to the next separator
            while (*s && !sep(*s)) ++s;
            continue;
        }
        if (v) out.push_back(v);
        s = end;
        while (*s && !sep(*s)) ++s;
    }
    return out;
}

class Watch {
public:
    void Set(std::vector<uint64_t> a) { addrs_ = std::move(a); }
    bool On() const { return !addrs_.empty(); }
    bool Matches(uint64_t addr) const {
        for (uint64_t a : addrs_)
            if (a == addr) return true;
        return false;
    }
    // True when `desc` differs from the last description noted for (addr, role): the caller prints.
    bool Changed(uint64_t addr, const std::string& role, const std::string& desc) {
        std::lock_guard<std::mutex> lk(mu_);
        std::string& last = last_[std::to_string(addr) + "|" + role];
        if (last == desc) {
            ++repeats_;
            return false;
        }
        last = desc;
        return true;
    }
    uint64_t Repeats() const { return repeats_; }

private:
    std::vector<uint64_t> addrs_;
    std::mutex mu_;
    std::unordered_map<std::string, std::string> last_;
    uint64_t repeats_ = 0;
};

// The four CompSwizzle values as digits (0 = zero, 1 = one, 4..7 = R G B A), e.g. "4567".
template <class M> inline std::string SwizzleDigits(const M& m) {
    std::string s(4, '?');
    for (int i = 0; i < 4; ++i) s[i] = (char)('0' + ((int)m[i] & 7));
    return s;
}

} // namespace ps4gnm_watch
