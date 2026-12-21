// SPDX-License-Identifier: GPL-2.0-or-later
// PassTimes (PS4_GNM_PASS_TIMES): the mitigated sampling limits, the sampling cadence, and the per-label
// GPU times from synthetic timestamps (no GPU).
#include "ps4_gnm_pass_times.h"

#include <cmath>

using namespace ps4gnm;

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    // settings: off unless set, limits clamped to one frame per 4 s and 40 frames a run, never with TESS_TIMES
    CHECK(!PassTimes::Parse(nullptr, nullptr, nullptr, nullptr).on);
    CHECK(!PassTimes::Parse("0", nullptr, nullptr, nullptr).on);
    CHECK(!PassTimes::Parse("1", nullptr, nullptr, "1").on);
    CHECK(PassTimes::Parse("1", nullptr, nullptr, "0").on);
    PassTimes::Config c = PassTimes::Parse("1", "1", "100", nullptr, "30");
    CHECK(c.on && c.every_s == 4.0 && c.max_samples == 40 && c.from_s == 30.0);
    c = PassTimes::Parse("1", "10", "5", nullptr);
    CHECK(c.every_s == 10.0 && c.max_samples == 5 && c.from_s == 0);
    CHECK(PassTimes::Parse("1", nullptr, "-3", nullptr).max_samples == 40);
    CHECK(!PassTimes(PassTimes::Parse("1", nullptr, nullptr, nullptr), 1).On()); // no room for a pair

    // cadence: 30 fps for 300 s, from 10 s: 40 samples at least 4 s apart, each read at the next due frame
    {
        PassTimes p(PassTimes::Parse("1", nullptr, nullptr, nullptr, "10"), 64);
        int reports = 0, writes = 0, sampled_frames = 0;
        double last_start = -100, first_start = -1;
        auto write = [&](uint32_t) { writes++; return true; };
        auto read = [&](uint32_t, uint32_t n, uint64_t* ns) {
            for (uint32_t i = 0; i < n; ++i) ns[i] = 1000000ull * (i + 1);
            return true;
        };
        for (int f = 0; f < 9000; ++f) {
            const double t = f / 30.0;
            PassTimes::Report r;
            if (p.Frame(t, t * 1e3, read, &r)) {
                reports++;
                CHECK(r.encoders == 1 && r.missed == 0 && r.lines.size() == 1 && r.lines[0].label == "pass");
                CHECK(std::fabs(r.busy_ms - 1.0) < 1e-9);
            }
            if (p.Sampling()) {
                sampled_frames++;
                if (t - last_start > 1.0) { // a new sample
                    CHECK(t - last_start >= 4.0 - 1e-9);
                    if (first_start < 0) first_start = t;
                    last_start = t;
                }
                const uint32_t s = p.Start(write);
                CHECK(s != ~0u);
                p.End(s, "pass", write);
            } else {
                CHECK(p.Start(write) == ~0u); // nothing written outside a sampled frame
            }
        }
        CHECK(p.Samples() == 40 && sampled_frames == 40 && reports == 40 && writes == 80);
        CHECK(first_start >= 10.0 && first_start < 10.1);
    }

    // per-label times: serial and overlapping encoders, a repeated label, an unwritten slot, no room
    {
        PassTimes p(PassTimes::Parse("1", nullptr, nullptr, nullptr), 8); // 4 encoders
        std::vector<uint64_t> heap(8, 0);
        // starts/ends in ns: A 0-1 ms, B 1-3 ms, B 3-4 ms (overlaps C 3.5-4.5 ms)... no room for a 5th
        const uint64_t ms = 1000000;
        const uint64_t at[8] = {1, 1 * ms + 1, 1 * ms + 1, 3 * ms + 1, 3 * ms + 1, 4 * ms + 1, 3500000 + 1, 4500000 + 1};
        auto write = [&](uint32_t i) { heap[i] = at[i]; return true; };
        auto read = [&](uint32_t first, uint32_t n, uint64_t* ns) {
            for (uint32_t i = 0; i < n; ++i) ns[i] = heap[first + i];
            return true;
        };
        PassTimes::Report r;
        CHECK(!p.Frame(0, 0, read, &r)); // frame 1 ends: sampling starts
        CHECK(p.Sampling());
        const char* labels[4] = {"A", "B", "B", "C"};
        for (int k = 0; k < 4; ++k) {
            const uint32_t s = p.Start(write);
            CHECK(s == 2u * k);
            p.End(s, labels[k], write);
        }
        CHECK(p.Start(write) == ~0u); // no room: missed
        CHECK(!p.Frame(1, 1000, read, &r)); // the sampled frame ended, read at the next sample
        CHECK(p.Frame(4, 4000, read, &r));
        CHECK(r.sample == 1 && r.frame == 1 && r.t_ms == 0 && r.encoders == 4 && r.missed == 1 && r.unread == 0);
        CHECK(r.lines.size() == 3 && r.lines[0].label == "B" && r.lines[0].n == 2);
        // B: 2 ms + 0.5 ms alone + 0.5 ms shared with C; C: 0.25 + 0.5; A: 1
        CHECK(std::fabs(r.lines[0].ms - 2.75) < 1e-6);
        CHECK(r.lines[1].label == "A" && std::fabs(r.lines[1].ms - 1.0) < 1e-6);
        CHECK(r.lines[2].label == "C" && std::fabs(r.lines[2].ms - 0.75) < 1e-6);
        CHECK(std::fabs(r.busy_ms - 4.5) < 1e-6 && std::fabs(r.span_ms - 4.5) < 1e-6);
        PassTimes::Print(r, stdout);

        // sample 2: one encoder whose end was never written (0) is unread, not a time
        const uint32_t s = p.Start(write);
        p.End(s, "D", [&](uint32_t i) { heap[i] = 0; return true; });
        CHECK(!p.Frame(5, 5000, read, &r));
        CHECK(p.Frame(8, 8000, read, &r));
        CHECK(r.sample == 2 && r.encoders == 0 && r.unread == 1 && r.lines.size() == 1 && r.lines[0].ms == 0);
    }
    printf("pass times: ok\n");
    return 0;
}
