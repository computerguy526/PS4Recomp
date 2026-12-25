// Host test of ComputeHazards (pkg/runtime/modules/libSceGnmDriver/ps4_gnm_compute_hazard.h): which dispatches of a
// concurrent compute encoder need a barrier before them. Build and run: tools/compute_hazard_unit.sh.
#include <cstdio>
#include <cstdlib>

#include "ps4_gnm_compute_hazard.h"
#include "ps4_gnm_hazard_pool.h"

#include <random>
#include <string>

using ps4gnm::ComputeAccess;
using ps4gnm::ComputeHazard;
using ps4gnm::ComputeHazards;
using List = std::vector<ComputeAccess>;
using Rule = ComputeHazards::Rule;

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                                     \
        }                                                                \
    } while (0)

// buffers: read, written, read and written (an atomic); images: sampled, stored
static ComputeAccess R(uint64_t lo, uint64_t n) { return {lo, lo + n, 1, true, false, false}; }
static ComputeAccess W(uint64_t lo, uint64_t n) { return {lo, lo + n, 2, false, true, false}; }
static ComputeAccess RW(uint64_t lo, uint64_t n) { return {lo, lo + n, 3, true, true, false}; }
static ComputeAccess Sampled(uint64_t lo, uint64_t n) { return {lo, lo + n, 4, true, false, true}; }
static ComputeAccess Stored(uint64_t lo, uint64_t n) { return {lo, lo + n, 5, false, true, true}; }
// a write-only buffer access of pool row `row`
static ComputeAccess P(uint64_t lo, uint64_t n, uint32_t row = 1) {
    ComputeAccess a = W(lo, n);
    a.pool = row;
    return a;
}

// Encodes a dispatch as the renderer does; whether it got a barrier.
static bool Dispatch(ComputeHazards& h, const List& now, Rule rule = Rule::Data) {
    const bool b = h.Judge(now, rule).NeedsBarrier();
    if (b) h.Barrier();
    h.Add(now);
    return b;
}
static ComputeHazard After(const List& first, const List& then, Rule rule = Rule::Data) {
    ComputeHazards h;
    Dispatch(h, first, rule);
    return h.Judge(then, rule).hazard;
}

int main() {
    // each order of two buffer accesses, under both rules: only two plain writes differ
    for (Rule rule : {Rule::Data, Rule::All}) {
        CHECK(After({W(0x1000, 0x100)}, {R(0x1080, 0x10)}, rule) == ComputeHazard::ReadAfterWrite);
        CHECK(After({R(0x1000, 0x100)}, {W(0x1000, 4)}, rule) == ComputeHazard::WriteAfterRead);
        CHECK(After({R(0x1000, 0x100)}, {R(0x1000, 0x100)}, rule) == ComputeHazard::None);
        CHECK(After({RW(0x1000, 4)}, {RW(0x1000, 4)}, rule) == ComputeHazard::ReadAfterWrite); // atomics
        CHECK(After({W(0x1000, 4)}, {RW(0x1000, 4)}, rule) == ComputeHazard::ReadAfterWrite);
        CHECK(After({RW(0x1000, 4)}, {W(0x1000, 4)}, rule) == ComputeHazard::WriteAfterRead);
    }
    CHECK(After({W(0x1000, 0x100)}, {W(0x10ff, 1)}, Rule::All) == ComputeHazard::WriteAfterWrite);
    CHECK(After({W(0x1000, 0x100)}, {W(0x10ff, 1)}, Rule::Data) == ComputeHazard::None);

    // images: stored then sampled (a mip chain, an image used as a buffer too), and stored twice
    CHECK(After({Stored(0x1000, 0x100)}, {Sampled(0x1000, 0x100)}) == ComputeHazard::ReadAfterWrite);
    CHECK(After({Stored(0x1000, 0x100)}, {R(0x1000, 4)}) == ComputeHazard::ReadAfterWrite);
    CHECK(After({W(0x1000, 0x100)}, {Sampled(0x1000, 4)}) == ComputeHazard::ReadAfterWrite);
    CHECK(After({Stored(0x1000, 0x100)}, {Stored(0x1000, 0x100)}) == ComputeHazard::WriteAfterWrite);
    CHECK(After({W(0x1000, 0x100)}, {Stored(0x1000, 0x100)}) == ComputeHazard::WriteAfterWrite);

    { // a read after write is named even when another overlap comes first
        ComputeHazards h;
        Dispatch(h, {W(0x1000, 0x10), W(0x2000, 0x10)});
        const auto v = h.Judge({W(0x1000, 0x10), R(0x2000, 0x10)}, Rule::All);
        CHECK(v.hazard == ComputeHazard::ReadAfterWrite && v.is.lo == 0x2000);
    }
    { // ranges that only touch do not overlap, on either side
        ComputeHazards h;
        Dispatch(h, {W(0x1000, 0x100)});
        CHECK(!h.Judge({R(0x1100, 0x100)}).NeedsBarrier());
        CHECK(!h.Judge({R(0xf00, 0x100)}).NeedsBarrier());
        CHECK(h.Judge({R(0xf00, 0x101)}).NeedsBarrier());
        CHECK(h.Judge({R(0, 0x100000)}).NeedsBarrier()); // and one around it does
    }
    { // any access of the dispatch counts, and every dispatch since the last barrier
        ComputeHazards h;
        CHECK(!Dispatch(h, {R(0x9000, 0x10), W(0x1000, 0x10)}));
        CHECK(!Dispatch(h, {W(0x2000, 0x10)}));
        CHECK(!Dispatch(h, {W(0x3000, 0x10)}));
        CHECK(Dispatch(h, {R(0x5000, 0x10), R(0x9000, 0x10), R(0x1000, 0x10)}));
    }
    { // a barrier orders what came before it; the dispatch that got it counts for later ones
        ComputeHazards h;
        Dispatch(h, {W(0x1000, 0x10)});
        CHECK(Dispatch(h, {R(0x1000, 0x10), W(0x2000, 0x10)}));
        CHECK(!h.Judge({R(0x1000, 0x10)}).NeedsBarrier());
        CHECK(Dispatch(h, {R(0x2000, 0x10)}));
        h.Barrier(); // the guest's own, or another encoder
        CHECK(h.Size() == 0 && !h.Judge({W(0x2000, 0x10)}, Rule::All).NeedsBarrier());
    }
    { // one dispatch that reads and writes a range does not conflict with itself
        ComputeHazards h;
        CHECK(!h.Judge({R(0x1000, 0x10), W(0x1000, 0x10)}, Rule::All).NeedsBarrier());
    }
    { // many dispatches that write one pool: no barrier under Data, one each under All
        ComputeHazards d, a;
        int nd = 0, na = 0;
        for (int i = 0; i < 100; ++i) {
            nd += Dispatch(d, {R(0x100000 + (uint64_t)i * 0x100, 0x100), W(0x1000, 0x1000)}, Rule::Data);
            na += Dispatch(a, {R(0x100000 + (uint64_t)i * 0x100, 0x100), W(0x1000, 0x1000)}, Rule::All);
        }
        CHECK(nd == 0 && na == 99);
    }
    { // a long list ends in a barrier without an overlap
        ComputeHazards h;
        for (uint64_t i = 0; i <= ComputeHazards::kMax; ++i) CHECK(!Dispatch(h, {R(i * 0x100, 0x10)}));
        const auto v = h.Judge({R(0x900000, 0x10)});
        CHECK(v.full && v.hazard == ComputeHazard::None && v.NeedsBarrier());
    }
    // ---- pool rows (PS4_GNM_HAZARD_POOL)
    for (Rule rule : {Rule::Data, Rule::All}) {
        CHECK(After({P(0x1000, 0x100)}, {P(0x1000, 0x100)}, rule) == ComputeHazard::None); // two pool writers
        CHECK(After({P(0x1000, 0x100, 1)}, {P(0x1080, 0x100, 2)}, rule) == ComputeHazard::None); // two rows, one pool
        CHECK(After({P(0x1000, 0x100)}, {R(0x1000, 4)}, rule) == ComputeHazard::ReadAfterWrite);  // a reader
        CHECK(After({R(0x1000, 0x100)}, {P(0x1000, 4)}, rule) == ComputeHazard::WriteAfterRead);
        CHECK(After({P(0x1000, 0x100)}, {RW(0x1000, 4)}, rule) == ComputeHazard::ReadAfterWrite);
        CHECK(After({P(0x1000, 0x100)}, {Sampled(0x1000, 4)}, rule) == ComputeHazard::ReadAfterWrite);
    }
    CHECK(After({P(0x1000, 0x100)}, {W(0x1000, 0x100)}, Rule::All) == ComputeHazard::WriteAfterWrite); // unlisted writer
    CHECK(After({W(0x1000, 0x100)}, {P(0x1000, 0x100)}, Rule::All) == ComputeHazard::WriteAfterWrite);
    { // an image is never pooled, even marked
        ComputeAccess s1 = Stored(0x1000, 0x100), s2 = Stored(0x1000, 0x100);
        s1.pool = s2.pool = 1;
        CHECK(After({s1}, {s2}, Rule::All) == ComputeHazard::WriteAfterWrite);
        CHECK(After({P(0x1000, 0x100)}, {s2}, Rule::All) == ComputeHazard::WriteAfterWrite);
    }
    { // a marked access that also reads is not a pool write
        ComputeAccess a = RW(0x1000, 0x100);
        a.pool = 1;
        CHECK(After({P(0x1000, 0x100)}, {a}, Rule::All) == ComputeHazard::ReadAfterWrite);
    }
    { // the culling pattern: 100 one-group dispatches each reading its own input and writing the pool: no barrier
        ComputeHazards h;
        h.SetMerge(true);
        int n = 0;
        uint32_t pooled = 0;
        for (int i = 0; i < 100; ++i) {
            const List now{R(0x100000 + (uint64_t)i * 0x100, 0x100), P(0x1000, 0x1000)};
            const auto v = h.Judge(now, Rule::All);
            pooled += v.pooled;
            if (v.NeedsBarrier()) h.Barrier(), n++;
            h.Add(now);
        }
        CHECK(n == 0 && pooled == 99);
        CHECK(h.Size() == 101); // 100 inputs and the pool once (merged)
        // a reader of the pool after them gets its barrier
        CHECK(h.Judge({R(0x1800, 4)}, Rule::All).hazard == ComputeHazard::ReadAfterWrite);
    }
    { // merging keeps every verdict: 30,000 random dispatches against an unmerged twin
        std::mt19937_64 rng(12345);
        for (Rule rule : {Rule::Data, Rule::All}) {
            ComputeHazards plain, merged;
            merged.SetMerge(true);
            for (int i = 0; i < 30000; ++i) {
                List now;
                const int k = 1 + (int)(rng() % 3);
                for (int j = 0; j < k; ++j) {
                    const uint64_t lo = 0x1000 + (rng() % 16) * 0x40, n = 0x40 * (1 + rng() % 3);
                    switch (rng() % 6) {
                    case 0: now.push_back(R(lo, n)); break;
                    case 1: now.push_back(W(lo, n)); break;
                    case 2: now.push_back(RW(lo, n)); break;
                    case 3: now.push_back(P(lo, n, 1 + (uint32_t)(rng() % 2))); break;
                    case 4: now.push_back(Stored(lo, n)); break;
                    default: now.push_back(Sampled(lo, n)); break;
                    }
                }
                const auto a = plain.Judge(now, rule), b = merged.Judge(now, rule);
                CHECK(a.hazard == b.hazard);
                // the plain list ends in a long-list barrier; the merged one never grows that long here
                CHECK(!b.full);
                if (a.hazard != ComputeHazard::None || a.full || rng() % 50 == 0) plain.Barrier(), merged.Barrier();
                plain.Add(now);
                merged.Add(now);
            }
        }
    }

    // ---- row parser
    {
        std::vector<ps4gnm_hazard_pool::Row> rows;
        CHECK(ps4gnm_hazard_pool::ParseRows(nullptr, &rows) && rows.empty());
        CHECK(ps4gnm_hazard_pool::ParseRows("", &rows) && rows.empty());
        CHECK(ps4gnm_hazard_pool::ParseRows("0d9b9b0df84cd0ba:3", &rows) && rows.size() == 1 && rows[0].msl == 0x0d9b9b0df84cd0baull &&
              rows[0].slot == 3);
        CHECK(ps4gnm_hazard_pool::ParseRows("1:0,ABCDEF:63,1:0", &rows) && rows.size() == 2 && rows[1].msl == 0xabcdef &&
              rows[1].slot == 63);
        CHECK(ps4gnm_hazard_pool::Find(rows, 0xabcdef, 63) == 2 && ps4gnm_hazard_pool::Find(rows, 0xabcdef, 62) == 0 &&
              ps4gnm_hazard_pool::Find(rows, 1, 0) == 1);
        const char* bad[] = {"1", ":3", "1:", "1:64", "1:100", "x:1", "1:a", "1:2,", ",1:2", "1:2,,3:4", "11111111111111111:1",
                             "1:-1", "-1:1", "1: 2", " 1:2", "0x1:2", "1:2:3", "1:+2"};
        for (const char* b : bad) {
            rows = {{9, 9}};
            if (ps4gnm_hazard_pool::ParseRows(b, &rows) || !rows.empty()) {
                fprintf(stderr, "FAIL: bad row form accepted: '%s'\n", b);
                exit(1);
            }
        }
    }
    printf("[compute-hazard] all passed\n");
    return 0;
}
