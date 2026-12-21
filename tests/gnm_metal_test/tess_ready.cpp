// SPDX-License-Identifier: GPL-2.0-or-later
// ps4_gnm_tess_ready.h: the preparation's tessellation set translations serve play's sets with the
// same inputs in full; a hash collision with other inputs is no hit; twins are kept once; thread-safe.
#include "ps4_gnm_tess_ready.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {
struct FakeJob {
    std::string inputs;
    uint64_t key; // set by the test (collisions on purpose)
    static std::atomic<int> alive;
    FakeJob(std::string i, uint64_t k) : inputs(std::move(i)), key(k) { ++alive; }
    ~FakeJob() { --alive; }
};
std::atomic<int> FakeJob::alive{0};
struct Ops {
    static uint64_t Key(const FakeJob* j) { return j->key; }
    static bool Same(const FakeJob* a, const FakeJob* b) { return a->inputs == b->inputs; }
    static size_t Bytes(const FakeJob* j) { return j->inputs.size(); }
    static void Free(FakeJob* j) { delete j; }
};
int fails = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "[FAIL] %s\n", what);
        ++fails;
    }
}
} // namespace

int main() {
    {
        ps4gnm_tess_ready::Store<FakeJob, Ops> s;
        Check(s.Put(new FakeJob("ls1hs1ds1", 7)), "first set kept");
        Check(!s.Put(new FakeJob("ls1hs1ds1", 7)), "twin of a kept set is not kept twice");
        Check(s.Put(new FakeJob("ls2hs2ds2", 7)), "other inputs with the same key are kept beside");
        Check(s.Size() == 2 && s.Twins() == 1 && s.Bytes() == 18, "size, twins, bytes");
        FakeJob probe1("ls1hs1ds1", 7), probe2("ls2hs2ds2", 7), other("ls3hs3ds3", 7), nokey("ls1hs1ds1", 8);
        FakeJob* a = s.Find(&probe1);
        FakeJob* b = s.Find(&probe2);
        Check(a && a->inputs == "ls1hs1ds1", "play's set takes the prepared translation with the same inputs");
        Check(b && b->inputs == "ls2hs2ds2" && a != b, "the colliding set takes its own");
        Check(!s.Find(&other), "same key, other inputs: no hit (translated in play)");
        Check(!s.Find(&nokey), "other key: no hit");
        Check(!s.Find(nullptr) && !s.Put(nullptr), "null");
        Check(s.Find(&probe1) == a, "a kept job serves again (stays in the store)");
        Check(s.Hits() == 3 && s.Misses() == 2, "hit/miss counts");
        // concurrent puts and finds (prepare threads, encoder thread)
        std::vector<std::thread> th;
        for (int t = 0; t < 4; ++t)
            th.emplace_back([&s, t] {
                for (int i = 0; i < 200; ++i) {
                    s.Put(new FakeJob("set" + std::to_string(i), (uint64_t)(i % 13)));
                    FakeJob p("set" + std::to_string((i + t) % 200), (uint64_t)(((i + t) % 200) % 13));
                    s.Find(&p);
                }
            });
        for (auto& x : th) x.join();
        Check(s.Size() == 202, "concurrent puts keep each set once");
        Check(s.Twins() == 1 + 600, "concurrent twins freed");
    }
    Check(FakeJob::alive == 0, "the store frees what it kept");
    if (fails) return 1;
    std::printf("tess_ready: PASS\n");
    return 0;
}
