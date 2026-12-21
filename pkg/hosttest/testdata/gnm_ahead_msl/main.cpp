// SPDX-License-Identifier: GPL-2.0-or-later
// ps4_gnm_ahead_msl.h: texts made ahead are filed by the translation's MSL and stage, taken once, only by the same
// MSL, bounded, and safe with read-ahead threads putting while the command processor takes.
#include "ps4_gnm_ahead_msl.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            return 1;                                                             \
        }                                                                         \
    } while (0)

using ps4gnm::AheadTexts;

static int Same() {
    AheadTexts t(4, 1000);
    const AheadTexts::Name a = AheadTexts::NameOf("kernel void main0() {}", 2), a_vs = AheadTexts::NameOf("kernel void main0() {}", 0);
    const AheadTexts::Name b = AheadTexts::NameOf("kernel void main0() { }", 2);
    CHECK(!(a == a_vs) && !(a == b) && a.len == 22);
    CHECK(AheadTexts::NameOf(nullptr, 1).len == 0);
    CHECK(!t.Wanted(AheadTexts::NameOf(nullptr, 1)));
    CHECK(t.Wanted(a));
    t.Put(a, "final a", 10);
    CHECK(!t.Wanted(a));
    std::string out;
    CHECK(!t.Take(a_vs, &out) && !t.Take(b, &out)); // another stage or text: nothing
    CHECK(t.Take(a, &out) && out == "final a");
    CHECK(!t.Take(a, &out)); // once
    CHECK(t.Wanted(a));
    // bounded: old texts go first, then all of them
    for (int i = 0; i < 4; ++i) t.Put(AheadTexts::NameOf(std::to_string(i).c_str(), 1), "x", 100);
    t.Put(AheadTexts::NameOf("new", 1), "y", 2000); // the four are 1900 ns old > keep 1000
    AheadTexts::Stats s = t.Get();
    CHECK(s.waiting == 1 && s.dropped == 4 && s.made == 6 && s.taken == 1);
    for (int i = 0; i < 3; ++i) t.Put(AheadTexts::NameOf(std::to_string(i).c_str(), 1), "x", 2001);
    t.Put(AheadTexts::NameOf("z", 1), "z", 2002); // full of young texts: all go
    s = t.Get();
    CHECK(s.waiting == 1 && s.dropped == 8);
    CHECK(t.Take(AheadTexts::NameOf("z", 1), &out) && out == "z");
    printf("PASS same\n");
    return 0;
}

static int Threads() {
    AheadTexts t(100000);
    std::vector<std::thread> put;
    for (int k = 0; k < 4; ++k)
        put.emplace_back([&t, k] {
            for (int i = 0; i < 2000; ++i) {
                const std::string m = "msl " + std::to_string(i);
                const AheadTexts::Name n = AheadTexts::NameOf(m.c_str(), (uint32_t)(k & 1));
                if (t.Wanted(n)) t.Put(n, "final " + m, (uint64_t)i);
            }
        });
    int taken = 0, wrong = 0;
    std::thread take([&] {
        std::string out;
        for (int round = 0; round < 50; ++round)
            for (int i = 0; i < 2000; ++i) {
                const std::string m = "msl " + std::to_string(i);
                if (t.Take(AheadTexts::NameOf(m.c_str(), (uint32_t)(i & 1)), &out)) {
                    taken++;
                    wrong += out != "final " + m;
                }
            }
    });
    for (auto& th : put) th.join();
    take.join();
    const AheadTexts::Stats s = t.Get();
    CHECK(wrong == 0);
    CHECK(s.taken == (uint64_t)taken && s.made == s.taken + s.waiting + s.dropped);
    printf("PASS threads\n");
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "same")) return Same();
    if (argc == 2 && !strcmp(argv[1], "threads")) return Threads();
    fprintf(stderr, "usage: same|threads\n");
    return 2;
}
