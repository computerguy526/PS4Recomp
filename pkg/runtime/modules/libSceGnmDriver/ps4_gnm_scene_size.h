// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - PS4_GNM_SCENE_SIZE=1 (diagnosis, default off): the sizes a game renders its scene at,
 * per present. Each render pass with a depth attachment at the display's aspect (16:9 within 2 %,
 * at least 320 wide) marks its size as seen; each present counts the sizes seen since the last
 * one. A game's dynamic resolution shows as the size its scene passes use in each frame (shadow
 * maps and other odd-shaped depth targets do not count; a full-size target the game keeps for
 * other passes shows beside it). The 300-present perf block prints the tally, most frequent first:
 *   [gnm-scene] frames with each 16:9 depth size over the last 300 presents: 1920x1080 x300, 1280x720 x290
 * Tested by tests/gnmdriver/scene_size_unit.cpp.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ps4gnm_scene {

// True when w x h is a scene-sized 16:9 target.
inline bool SceneShaped(uint32_t w, uint32_t h) {
    if (w < 320 || h == 0) return false;
    const uint64_t a = (uint64_t)w * 9, b = (uint64_t)h * 16; // equal at exactly 16:9
    const uint64_t d = a > b ? a - b : b - a;
    return d * 50 <= b; // within 2 %
}

struct Tally {
    static constexpr int kSizes = 8;
    std::atomic<uint64_t> size[kSizes] = {}; // packed (w << 32 | h) per slot, 0 = free
    std::atomic<uint32_t> seen{0};           // slots offered since the last present (bit per slot)
    std::atomic<uint32_t> other{0};          // offers of sizes past kSizes since the last present
    uint32_t count[kSizes] = {};             // presents that saw each slot (present thread only)
    uint32_t n_other = 0, none = 0;

    void Offer(uint32_t w, uint32_t h) {
        if (!SceneShaped(w, h)) return;
        const uint64_t v = (uint64_t)w << 32 | h;
        for (int i = 0; i < kSizes; ++i) {
            uint64_t cur = size[i].load(std::memory_order_relaxed);
            if (cur == 0 && size[i].compare_exchange_strong(cur, v, std::memory_order_relaxed)) cur = v;
            if (cur == v) {
                seen.fetch_or(1u << i, std::memory_order_relaxed);
                return;
            }
        }
        other.store(1, std::memory_order_relaxed);
    }
    // Called once per present.
    void Present() {
        const uint32_t s = seen.exchange(0, std::memory_order_relaxed);
        const bool o = other.exchange(0, std::memory_order_relaxed) != 0;
        for (int i = 0; i < kSizes; ++i)
            if (s >> i & 1) count[i]++;
        if (o) n_other++;
        if (!s && !o) none++;
    }
    // Writes the window's tally into buf (most frequent first) and starts a new window. Sizes stay
    // in their slots (a size not seen in a window is not listed).
    void Report(char* buf, size_t n, unsigned presents) {
        int idx[kSizes], k = 0;
        for (int i = 0; i < kSizes; ++i)
            if (count[i]) idx[k++] = i;
        for (int i = 1; i < k; ++i) // insertion sort by count, descending
            for (int j = i; j > 0 && count[idx[j]] > count[idx[j - 1]]; --j) {
                const int t = idx[j];
                idx[j] = idx[j - 1];
                idx[j - 1] = t;
            }
        size_t o = (size_t)snprintf(buf, n, "[gnm-scene] frames with each 16:9 depth size over the last %u presents:", presents);
        for (int i = 0; i < k && o < n; ++i) {
            const uint64_t v = size[idx[i]].load(std::memory_order_relaxed);
            o += (size_t)snprintf(buf + o, n - o, "%s %llux%llu x%u", i ? "," : "", (unsigned long long)(v >> 32),
                                  (unsigned long long)(v & 0xffffffffu), count[idx[i]]);
        }
        if (n_other && o < n) o += (size_t)snprintf(buf + o, n - o, "%s other sizes x%u", k ? "," : "", n_other);
        if (none && o < n) o += (size_t)snprintf(buf + o, n - o, "%s no scene pass x%u", k || n_other ? "," : "", none);
        memset(count, 0, sizeof count);
        n_other = none = 0;
    }
};

} // namespace ps4gnm_scene
