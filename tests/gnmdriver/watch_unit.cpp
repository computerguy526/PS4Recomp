// Host test of the binding change log PS4_GNM_WATCH (pkg/runtime/modules/libSceGnmDriver/ps4_gnm_watch.h): the
// address list parse, matching, and that a description is reported only when it changes per (address, role).
#include "ps4_gnm_watch.h"

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

using namespace ps4gnm_watch;

static int g_fail = 0, g_checks = 0;
#define CHECK(x)                                                   \
    do {                                                           \
        g_checks++;                                                \
        if (!(x)) {                                                \
            g_fail++;                                              \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);   \
        }                                                          \
    } while (0)

struct M4 {
    int v[4];
    int operator[](int i) const { return v[i]; }
};

int main() {
    // parse: hex with and without 0x, spaces, empty and bad items skipped, zero dropped
    auto a = ParseList("0x10ad34e000,1084220000, 0x1084a18000,,zz,0");
    CHECK(a.size() == 3);
    CHECK(a.size() == 3 && a[0] == 0x10ad34e000ull && a[1] == 0x1084220000ull && a[2] == 0x1084a18000ull);
    CHECK(ParseList(nullptr).empty());
    CHECK(ParseList("").empty());
    CHECK(ParseList(",,,").empty());
    auto c = ParseList("0x10ad34e000:0x1084220000;1084a18000 0x1086180000");
    CHECK(c.size() == 4 && c[0] == 0x10ad34e000ull && c[3] == 0x1086180000ull);

    Watch w;
    CHECK(!w.On());
    CHECK(!w.Matches(0x10ad34e000ull));
    w.Set(a);
    CHECK(w.On());
    CHECK(w.Matches(0x1084220000ull));
    CHECK(!w.Matches(0x1084220100ull));

    // change log: first sight reports, repeats do not, a flip and the flip back both report
    CHECK(w.Changed(1, "CS img5", "path volume"));
    CHECK(!w.Changed(1, "CS img5", "path volume"));
    CHECK(!w.Changed(1, "CS img5", "path volume"));
    CHECK(w.Changed(1, "CS img5", "path sampled"));
    CHECK(w.Changed(1, "CS img5", "path volume"));
    CHECK(w.Repeats() == 2);
    // another role or another address keeps its own last description
    CHECK(w.Changed(1, "PS img0", "path volume"));
    CHECK(w.Changed(2, "CS img5", "path volume"));
    CHECK(!w.Changed(2, "CS img5", "path volume"));

    // from several threads: each (address, role) reports its first description exactly once
    Watch t;
    t.Set({1});
    std::atomic<int> reported{0};
    std::vector<std::thread> th;
    for (int k = 0; k < 8; ++k)
        th.emplace_back([&] {
            for (int i = 0; i < 1000; ++i)
                if (t.Changed(1, "role" + std::to_string(i % 10), "same")) reported++;
        });
    for (auto& x : th) x.join();
    CHECK(reported.load() == 10);

    CHECK(SwizzleDigits(M4{{4, 5, 6, 7}}) == "4567");
    CHECK(SwizzleDigits(M4{{6, 5, 4, 7}}) == "6547");
    CHECK(SwizzleDigits(M4{{0, 1, 4, 7}}) == "0147");

    printf("watch_unit: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
