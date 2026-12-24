// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - PS4_GNM_SCENE_SIZE=1 (diagnosis, default off): the size the game renders its scene
 * at, per present. Each render pass with a depth attachment at the display's aspect (16:9 within
 * 2 %, at least 320 wide) offers its size; a present takes the largest offered since the last
 * one, so a game's dynamic resolution shows as its chosen size per frame (shadow maps and other
 * square or odd-shaped depth targets do not count). The 300-present perf block prints the tally:
 *   [gnm-scene] render size over the last 300 presents: 1280x720 x290, 1920x1080 x10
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
    std::atomic<uint64_t> frame{0}; // (w << 32 | h) of the largest offer since the last present
    uint64_t size[kSizes] = {};     // packed sizes seen in this window (present thread only)
    uint32_t count[kSizes] = {};
    uint32_t none = 0, other = 0;   // presents with no offer; sizes past kSizes

    void Offer(uint32_t w, uint32_t h) {
        if (!SceneShaped(w, h)) return;
        const uint64_t v = (uint64_t)w << 32 | h;
        uint64_t cur = frame.load(std::memory_order_relaxed);
        while ((cur >> 32) * (cur & 0xffffffffu) < (uint64_t)w * h &&
               !frame.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
        }
    }
    // Called once per present.
    void Present() {
        const uint64_t v = frame.exchange(0, std::memory_order_relaxed);
        if (!v) {
            none++;
            return;
        }
        for (int i = 0; i < kSizes; ++i) {
            if (size[i] == v || size[i] == 0) {
                size[i] = v;
                count[i]++;
                return;
            }
        }
        other++;
    }
    // Writes the window's tally into buf (most frequent first) and starts a new window.
    void Report(char* buf, size_t n, unsigned presents) {
        int idx[kSizes], k = 0;
        for (int i = 0; i < kSizes; ++i)
            if (size[i]) idx[k++] = i;
        for (int i = 1; i < k; ++i) // insertion sort by count, descending
            for (int j = i; j > 0 && count[idx[j]] > count[idx[j - 1]]; --j) {
                const int t = idx[j];
                idx[j] = idx[j - 1];
                idx[j - 1] = t;
            }
        size_t o = (size_t)snprintf(buf, n, "[gnm-scene] render size over the last %u presents:", presents);
        for (int i = 0; i < k && o < n; ++i)
            o += (size_t)snprintf(buf + o, n - o, "%s %llux%llu x%u", i ? "," : "", (unsigned long long)(size[idx[i]] >> 32),
                                  (unsigned long long)(size[idx[i]] & 0xffffffffu), count[idx[i]]);
        if (other && o < n) o += (size_t)snprintf(buf + o, n - o, ", other sizes x%u", other);
        if (none && o < n) o += (size_t)snprintf(buf + o, n - o, "%s no scene pass x%u", k || other ? "," : "", none);
        memset(size, 0, sizeof size);
        memset(count, 0, sizeof count);
        none = other = 0;
    }
};

} // namespace ps4gnm_scene
