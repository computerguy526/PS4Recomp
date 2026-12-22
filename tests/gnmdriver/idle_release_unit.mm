// sm8gb4: PS4_GNM_TEMPLATE_LAZY / PS4_GNM_PSO_IDLE_S decisions (ps4_gnm_idle_release.h) and the preparation's
// grouping of closed-archive pipelines by file (ps4_gnm_pipeline_archive.h). Pure logic, no GPU.
#include "ps4_gnm_idle_release.h"
#include "ps4_gnm_pipeline_archive.h"
#include <cstdio>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static const uint64_t S = 1000000000ull;

int main() {
    using ps4gnm_idle::BucketUnloadable;
    // loading, files left, entries, users, last, now, idle, ahead, pending
    CHECK(BucketUnloadable(false, 0, 5, 0, 10 * S, 100 * S, 30 * S, false, 0));
    CHECK(!BucketUnloadable(false, 0, 5, 0, 80 * S, 100 * S, 30 * S, false, 0)); // used 20 s ago
    CHECK(!BucketUnloadable(false, 0, 5, 0, 10 * S, 100 * S, 0, false, 0));      // word off
    CHECK(!BucketUnloadable(true, 0, 5, 0, 10 * S, 100 * S, 30 * S, false, 0));  // loading
    CHECK(!BucketUnloadable(false, 3, 5, 0, 10 * S, 100 * S, 30 * S, false, 0)); // files still to load
    CHECK(!BucketUnloadable(false, 0, 0, 0, 10 * S, 100 * S, 30 * S, false, 0)); // nothing loaded
    CHECK(!BucketUnloadable(false, 0, 5, 1, 10 * S, 100 * S, 30 * S, false, 0)); // a lookup holds entries[0]
    CHECK(!BucketUnloadable(false, 0, 5, 0, 10 * S, 100 * S, 30 * S, true, 0));  // read-ahead indexes entries
    CHECK(!BucketUnloadable(false, 0, 5, 0, 10 * S, 100 * S, 30 * S, false, 2)); // stores not written yet
    CHECK(!BucketUnloadable(false, 0, 5, 0, 101 * S, 100 * S, 30 * S, false, 0)); // stamped after now

    using ps4gnm_idle::PrebuiltPurgeDue;
    CHECK(!PrebuiltPurgeDue(false, 0, 100 * S, 30 * S));       // play not started
    CHECK(!PrebuiltPurgeDue(false, 80 * S, 100 * S, 30 * S));  // too early
    CHECK(PrebuiltPurgeDue(false, 60 * S, 100 * S, 30 * S));
    CHECK(!PrebuiltPurgeDue(true, 60 * S, 100 * S, 30 * S));   // once
    CHECK(!PrebuiltPurgeDue(false, 60 * S, 100 * S, 0));       // off

    // keys 0..7 in files: 3, -1, 1, 3, -1, 1, 2, 3
    const int file_of[8] = {3, -1, 1, 3, -1, 1, 2, 3};
    std::vector<size_t> rest;
    auto g = ps4gnm_pso_archive::GroupByClosedFile(8, [&](size_t i) { return file_of[i]; }, &rest);
    CHECK(g.size() == 3);
    CHECK(g[0].first == 1 && g[0].second == (std::vector<size_t>{2, 5}));
    CHECK(g[1].first == 2 && g[1].second == (std::vector<size_t>{6}));
    CHECK(g[2].first == 3 && g[2].second == (std::vector<size_t>{0, 3, 7}));
    CHECK(rest == (std::vector<size_t>{1, 4}));
    auto none = ps4gnm_pso_archive::GroupByClosedFile(3, [](size_t) { return -1; }, &rest);
    CHECK(none.empty() && rest.size() == 5);

    if (fails) { fprintf(stderr, "idle_release_unit: %d failure(s)\n", fails); return 1; }
    printf("idle_release_unit: OK\n");
    return 0;
}
