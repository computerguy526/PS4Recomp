// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - GPU time per encoder on Metal 4 (PS4_GNM_PASS_TIMES=1, diagnostics), mitigated sampling:
// one frame every PS4_GNM_PASS_TIMES_EVERY_S seconds (default and minimum 4) gets a GPU timestamp before
// and after each of its encoders, at most PS4_GNM_PASS_TIMES_MAX sampled frames a run (default and
// maximum 40), in the backend's one timestamp heap (kTimestampSlots, made once). The sampled frame's
// times are read at the next sample (long completed) and printed as "[gnm-pass]" lines, the most
// expensive label first. PS4_GNM_PASS_TIMES_FROM_S: no sample before that many seconds after the first frame. With PS4_GNM_LABELS=1 every render pass is named after its targets and every
// dispatch is an encoder of its own named after its shader. Not with PS4_GNM_TESS_TIMES (same heap).
// Pure bookkeeping: the backend passes the timestamp writes and the read in (unit-tested without a GPU).
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ps4gnm {

class PassTimes {
public:
    static constexpr double kMinEveryS = 4.0;
    static constexpr uint32_t kMaxSamples = 40;

    struct Config {
        bool on = false;
        double every_s = kMinEveryS;
        uint32_t max_samples = kMaxSamples;
        double from_s = 0;
    };
    // From the settings (nullptr = unset); the limits are clamped to the mitigated ones.
    static Config Parse(const char* on, const char* every_s, const char* max_samples, const char* tess_times,
                        const char* from_s = nullptr) {
        Config c;
        if (from_s && *from_s) c.from_s = std::max(0.0, atof(from_s));
        c.on = on && *on && strcmp(on, "0") != 0 && !(tess_times && *tess_times && strcmp(tess_times, "0") != 0);
        if (every_s && *every_s) c.every_s = std::max(kMinEveryS, atof(every_s));
        if (max_samples && *max_samples) {
            const long v = atol(max_samples);
            c.max_samples = v <= 0 ? kMaxSamples : std::min<uint32_t>((uint32_t)v, kMaxSamples);
        }
        return c;
    }

    struct Line {
        std::string label;
        double ms;
        uint32_t n;
    };
    struct Report {
        uint32_t sample = 0;   // 1-based
        uint64_t frame = 0;    // frames ended before the sampled one
        double t_ms = 0;       // host time when the sampled frame started (the caller's clock)
        double busy_ms = 0;    // the sum of the lines
        double span_ms = 0;    // first start to last end
        uint32_t encoders = 0; // timed
        uint32_t missed = 0;   // no room in the heap
        uint32_t unread = 0;   // a timestamp not written (0) or out of order
        std::vector<Line> lines; // most expensive first
    };

    PassTimes(Config c, uint32_t slots) : cfg_(c), slots_(slots) {}
    bool On() const { return cfg_.on && slots_ >= 2; }
    bool Sampling() const { return sampling_; }
    uint32_t Samples() const { return samples_; }

    // Encoder opened: the slot of its start timestamp, ~0u = not timed. write(slot) writes one.
    uint32_t Start(const std::function<bool(uint32_t)>& write) {
        if (!sampling_) return ~0u;
        if (used_ + 2 > slots_) {
            missed_++;
            return ~0u;
        }
        const uint32_t i = used_;
        if (!write(i)) return ~0u;
        used_ += 2;
        return i;
    }
    // Encoder about to end (its label as it is now).
    void End(uint32_t first, const char* label, const std::function<bool(uint32_t)>& write) {
        if (first == ~0u || !sampling_) return;
        if (write(first + 1)) segs_.push_back(Seg{first, label ? label : "?"});
    }

    // At the end of each frame. now_s: seconds on any steady clock; t_ms: the time to report.
    // read(first, n, ns): the heap's slots as ns (0 = not written). Returns the report of the frame
    // sampled before, if one is read now.
    bool Frame(double now_s, double t_ms, const std::function<bool(uint32_t, uint32_t, uint64_t*)>& read, Report* out) {
        if (!On()) return false;
        if (!frames_++) next_s_ = now_s + cfg_.from_s;
        if (sampling_) { // the sampled frame ended; read at the next sample
            sampling_ = false;
            pending_ = true;
        }
        if (now_s < next_s_) return false;
        bool got = false;
        if (pending_) {
            got = Read(read, out);
            pending_ = false;
        }
        segs_.clear();
        used_ = missed_ = 0;
        if (samples_ < cfg_.max_samples) {
            next_s_ = now_s + cfg_.every_s;
            sampling_ = true;
            samples_++;
            cur_frame_ = frames_;
            cur_t_ms_ = t_ms;
        } else {
            next_s_ = 1e300; // done for this run
        }
        return got;
    }

    static void Print(const Report& r, FILE* f, size_t max_lines = 40, double min_ms = 0.02) {
        fprintf(f, "[gnm-pass] sample %u frame %llu t %.0f ms: busy %.3f ms, span %.3f ms, %u encoders, %u missed, %u unread\n",
                r.sample, (unsigned long long)r.frame, r.t_ms, r.busy_ms, r.span_ms, r.encoders, r.missed, r.unread);
        for (size_t i = 0; i < r.lines.size() && i < max_lines && r.lines[i].ms >= min_ms; ++i)
            fprintf(f, "[gnm-pass] s%u %8.3f ms x%u %s\n", r.sample, r.lines[i].ms, r.lines[i].n, r.lines[i].label.c_str());
    }

private:
    struct Seg {
        uint32_t first;
        std::string label;
    };
    bool Read(const std::function<bool(uint32_t, uint32_t, uint64_t*)>& read, Report* out) {
        Report r;
        r.sample = samples_;
        r.frame = cur_frame_;
        r.t_ms = cur_t_ms_;
        r.missed = missed_;
        if (used_ && segs_.size()) {
            std::vector<uint64_t> ns(used_);
            if (!read(0, used_, ns.data())) return false;
            // spans, then the time anything ran split between the spans active at each moment
            std::vector<std::pair<uint64_t, int>> ev;
            uint64_t lo = ~0ull, hi = 0;
            for (size_t i = 0; i < segs_.size(); ++i) {
                const uint64_t a = ns[segs_[i].first], b = ns[segs_[i].first + 1];
                if (!a || !b || b < a) {
                    r.unread++;
                    continue;
                }
                r.encoders++;
                lo = std::min(lo, a), hi = std::max(hi, b);
                if (b == a) continue;
                ev.push_back({a, (int)i + 1});
                ev.push_back({b, -(int)i - 1});
            }
            std::sort(ev.begin(), ev.end());
            std::vector<double> share(segs_.size());
            std::vector<int> active;
            uint64_t last = 0;
            for (const auto& [t, e] : ev) {
                for (int a : active) share[a] += (double)(t - last) / active.size();
                last = t;
                if (e > 0) active.push_back(e - 1);
                else active.erase(std::find(active.begin(), active.end(), -e - 1));
            }
            std::map<std::string, std::pair<double, uint32_t>> by;
            for (size_t i = 0; i < segs_.size(); ++i) {
                auto& s = by[segs_[i].label];
                s.first += share[i] / 1e6;
                s.second++;
            }
            for (const auto& [l, s] : by) {
                r.lines.push_back(Line{l, s.first, s.second});
                r.busy_ms += s.first;
            }
            std::sort(r.lines.begin(), r.lines.end(), [](const Line& a, const Line& b) { return a.ms > b.ms; });
            if (hi > lo) r.span_ms = (hi - lo) / 1e6;
        }
        *out = std::move(r);
        return true;
    }

    Config cfg_;
    uint32_t slots_;
    bool sampling_ = false, pending_ = false;
    double next_s_ = 0;
    uint32_t samples_ = 0, used_ = 0, missed_ = 0;
    uint64_t frames_ = 0, cur_frame_ = 0;
    double cur_t_ms_ = 0;
    std::vector<Seg> segs_;
};

} // namespace ps4gnm
