// SPDX-License-Identifier: GPL-2.0-or-later
//
// PS4Recomp - threads-per-threadgroup hint of guest compute pipelines (PS4_GNM_CS_THREADS).
//
// A guest kernel's compute pipeline is built with maxTotalThreadsPerThreadgroup = its GCN workgroup (64 for most).
// That small limit lets the Metal compiler give every thread as many registers as it likes. On GPUs without
// Dynamic Caching (Apple7/Apple8: M1, M2) a register-heavy kernel then runs at low occupancy: Spider-Man's
// deferred lighting kernel took 13 ms on an M2 (1.6-2.1 ms on an M4 Pro) and 10.7 ms with the pipeline built for
// 512 threads (box8gpu 12-24). The hint builds a pipeline for max(workgroup, n) threads instead: the same code and
// the same results (the dispatch still uses the workgroup), only the compiler's register budget changes (it may
// spill; that costs time, never correctness).
//
// PS4_GNM_CS_THREADS: "<n>" for every guest kernel, "<msl hash>:<n>[,...]" (16 hex digits, the kernel's MSL
// hash as the pipeline key names it) per kernel, or both ("768,0d9b9b0df84cd0ba:512"; a kernel's own entry wins).
// n: 1..1024; a value below the workgroup leaves that pipeline as it was.
// PS4_GNM_CS_THREADS_GPU: auto (default: only GPUs of family Apple7 without Apple9, i.e. M1/M2; M3 and later have
// Dynamic Caching and need no hint), all (any GPU, for tests), off.
//
// The pipeline key in pipelines.rec stays {MSL hash, workgroup} (lists are shared across machines). The hash under
// which the pipeline archive holds a hinted pipeline also takes the threads (ArchiveThreads in
// ps4_gnm_pipeline_state.h), so an archive of unhinted pipelines does not count as having it and the preparation
// before play builds the hinted one (0 live compiles).
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <utility>
#include <vector>

namespace ps4gnm_cs_threads {

struct Rule {
    uint64_t all = 0;                                   // every kernel (0: none)
    std::vector<std::pair<uint64_t, uint64_t>> kernels; // {msl hash, n}
    bool Empty() const { return all == 0 && kernels.empty(); }
};

// False (and *out empty) if the text is not a rule as above.
inline bool ParseRule(const char* text, Rule* out) {
    *out = Rule{};
    if (!text || !*text) return true;
    Rule r;
    const char* p = text;
    while (*p) {
        const char* start = p;
        while (*p && *p != ',' && *p != ':') ++p;
        const std::string first(start, p);
        if (first.empty()) return false;
        char* end = nullptr;
        if (*p == ':') {
            if (first.size() > 16) return false;
            const uint64_t h = strtoull(first.c_str(), &end, 16);
            if (*end) return false;
            const char* ns = ++p;
            while (*p && *p != ',') ++p;
            const std::string num(ns, p);
            if (num.empty()) return false;
            const unsigned long long n = strtoull(num.c_str(), &end, 10);
            if (*end || n < 1 || n > 1024) return false;
            r.kernels.push_back({h, (uint64_t)n});
        } else {
            const unsigned long long n = strtoull(first.c_str(), &end, 10);
            if (*end || n < 1 || n > 1024) return false;
            r.all = n;
        }
        if (*p == ',') {
            ++p;
            if (!*p) return false;
        }
    }
    *out = std::move(r);
    return true;
}

enum class Gpu { kAuto, kAll, kOff };

inline bool ParseGpu(const char* text, Gpu* out) {
    const std::string s = text ? text : "";
    if (s.empty() || s == "auto") *out = Gpu::kAuto;
    else if (s == "all" || s == "1") *out = Gpu::kAll;
    else if (s == "off" || s == "0") *out = Gpu::kOff;
    else return false;
    return true;
}

// Whether the hint applies on this GPU: apple7 = supportsFamily(MTLGPUFamilyApple7) (M1 and later),
// apple9 = supportsFamily(MTLGPUFamilyApple9) (M3 and later: Dynamic Caching).
inline bool GpuWants(Gpu g, bool apple7, bool apple9) {
    switch (g) {
    case Gpu::kAll: return true;
    case Gpu::kOff: return false;
    case Gpu::kAuto: return apple7 && !apple9;
    }
    return false;
}

// The threads a kernel's pipeline is built for: its workgroup unless the rule asks for more (at most 1024).
inline uint64_t Threads(const Rule& r, bool active, uint64_t msl_hash, uint64_t wg) {
    if (!active || r.Empty() || wg == 0 || wg > 1024) return wg;
    uint64_t n = r.all;
    for (const auto& k : r.kernels)
        if (k.first == msl_hash) n = k.second;
    return n > wg ? (n > 1024 ? 1024 : n) : wg;
}

struct Config {
    Rule rule;
    bool active = false;
};

// The process's configuration (Configure; inactive until then: tools that never configure build as before).
inline Config& Current() {
    static Config c;
    return c;
}

inline uint64_t Threads(uint64_t msl_hash, uint64_t wg) {
    const Config& c = Current();
    return Threads(c.rule, c.active, msl_hash, wg);
}

// Sets Current() from the two texts (the environment's) and the GPU family; one log line when a rule is given.
// Returns whether the hint is active.
inline bool Configure(const char* rule_text, const char* gpu_text, bool apple7, bool apple9, const char* gpu_name) {
    Config c;
    Gpu g = Gpu::kAuto;
    const bool rule_ok = ParseRule(rule_text, &c.rule), gpu_ok = ParseGpu(gpu_text, &g);
    if (!rule_ok) fprintf(stderr, "[gnm-cs-threads] PS4_GNM_CS_THREADS=%s is not <n> or <msl hash>:<n>[,...]: ignored\n", rule_text);
    if (!gpu_ok) fprintf(stderr, "[gnm-cs-threads] PS4_GNM_CS_THREADS_GPU=%s is not auto|all|off: auto\n", gpu_text);
    c.active = rule_ok && !c.rule.Empty() && GpuWants(g, apple7, apple9);
    if (rule_ok && !c.rule.Empty())
        fprintf(stderr, "[gnm-cs-threads] hint %s, GPU %s (%s): every kernel %llu, %zu kernel rule(s)\n",
                c.active ? "on" : "off", gpu_name ? gpu_name : "GPU",
                g == Gpu::kAuto ? (apple9 ? "auto: Dynamic Caching, no hint needed" : apple7 ? "auto: M1/M2 family" : "auto: not an Apple GPU")
                                : g == Gpu::kAll ? "all GPUs" : "off",
                (unsigned long long)c.rule.all, c.rule.kernels.size());
    Current() = std::move(c);
    return Current().active;
}

} // namespace ps4gnm_cs_threads
