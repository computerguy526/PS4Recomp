// SPDX-License-Identifier: GPL-2.0-or-later
//
// PS4_GNM_GCN_AHEAD_MSL=1 (with PS4_GNM_GCN_AHEAD=1; off by default): final MSL texts made ahead. The read-ahead
// threads rebuild the cached translations of the programs a command buffer names before the command processor
// reaches their draws; with this word they also make each one's final text (FinalMsl: loop budgets, invariant
// positions, lean barriers; 0.1-0.5 ms a shader, about a third of a scene's first-frame shader time). The first
// draw then takes the text instead of making it.
//
// A text is filed under the translation's own MSL (64-bit hash, length, stage) and taken only by a shader whose
// MSL is the same, so it never goes to another shader. A text is taken once; texts not taken within keep_ns
// (default 8 s) go once more than `limit` wait. Thread-safe; header only (host test gnm_ahead_msl).
#pragma once
#include <stdint.h>
#include <string.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace ps4gnm {

class AheadTexts {
public:
    struct Stats {
        uint64_t made = 0, taken = 0, dropped = 0;
        size_t waiting = 0;
    };
    explicit AheadTexts(size_t limit = 1024, uint64_t keep_ns = 8'000'000'000ull) : limit_(limit), keep_ns_(keep_ns) {}

    // The name of a translation's MSL: FNV-1a 64 of the text, its length and stage.
    struct Name {
        uint64_t hash = 0;
        size_t len = 0;
        uint32_t hw = 0;
        bool operator==(const Name& o) const { return hash == o.hash && len == o.len && hw == o.hw; }
    };
    static Name NameOf(const char* msl, uint32_t hw) {
        Name n;
        n.hw = hw;
        if (!msl) return n;
        n.len = strlen(msl);
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < n.len; ++i) h = (h ^ (uint8_t)msl[i]) * 1099511628211ull;
        n.hash = h;
        return n;
    }

    // True if a text for `n` is wanted (none waiting): the caller makes it and calls Put.
    bool Wanted(const Name& n) {
        std::lock_guard<std::mutex> lk(mu_);
        return n.len && !map_.count(n);
    }
    void Put(const Name& n, std::string text, uint64_t now_ns) {
        if (!n.len) return;
        std::lock_guard<std::mutex> lk(mu_);
        if (map_.size() >= limit_) {
            for (auto it = map_.begin(); it != map_.end();) {
                if (now_ns - it->second.at_ns > keep_ns_) {
                    it = map_.erase(it);
                    stats_.dropped++;
                } else {
                    ++it;
                }
            }
            if (map_.size() >= limit_) {
                stats_.dropped += map_.size();
                map_.clear();
            }
        }
        if (map_.emplace(n, Entry{std::make_shared<const std::string>(std::move(text)), now_ns}).second) stats_.made++;
    }
    // The text made for `n` (moved out), or false.
    bool Take(const Name& n, std::string* out) {
        std::shared_ptr<const std::string> t;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = map_.find(n);
            if (it == map_.end()) return false;
            t = std::move(it->second.text);
            map_.erase(it);
            stats_.taken++;
        }
        *out = *t;
        return true;
    }
    Stats Get() {
        std::lock_guard<std::mutex> lk(mu_);
        Stats s = stats_;
        s.waiting = map_.size();
        return s;
    }

private:
    struct Hash {
        size_t operator()(const Name& n) const { return (size_t)(n.hash ^ (n.len * 0x9e3779b97f4a7c15ull) ^ n.hw); }
    };
    struct Entry {
        std::shared_ptr<const std::string> text;
        uint64_t at_ns = 0;
    };
    std::mutex mu_;
    std::unordered_map<Name, Entry, Hash> map_;
    Stats stats_;
    const size_t limit_;
    const uint64_t keep_ns_;
};

} // namespace ps4gnm
