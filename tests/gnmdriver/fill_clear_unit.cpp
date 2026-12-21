// Host test of PS4_GNM_FILL_CLEAR's bookkeeping (pkg/runtime/modules/libSceGnmDriver/ps4_gnm_fill_clear.h):
// which buffer writes leave a surface known to hold one repeated dword, and which fill-kernel runs store one dword
// over all of their destination. Synthetic values; no Metal.
#include <assert.h>
#include <stdio.h>

#include "ps4_gnm_fill_clear.h"

using namespace ps4gnm;

int main() {
    // FillTrack
    FillTrack t;
    assert(!t.Known());
    const uint32_t zero = 0, one = 1;
    t.Note(&zero);
    assert(t.Known() && t.value == 0);
    t.Note(&zero); // several fills of the same value (two halves of a surface)
    assert(t.Known() && t.value == 0);
    t.Note(&one); // another value over part of it
    assert(!t.Known());
    t.Note(&zero); // once mixed, stays mixed until the GPU writes it
    assert(!t.Known());
    t.Reset();
    t.Note(&one);
    assert(t.Known() && t.value == 1);
    t.Note(nullptr); // a store of unknown contents
    assert(!t.Known());
    t.Reset();
    t.Unknown(); // marked by a path that knows nothing of the contents
    t.Note(&zero);
    assert(!t.Known());

    // UniformFillValue: 1080p RGBA8 (0x7e9000 bytes = 32400 groups of 64 dwords)
    const uint64_t bytes = 0x7e9000;
    const uint32_t groups = 32400, n = (uint32_t)(bytes / 4);
    uint32_t v = 99;
    const uint32_t src0[1] = {0};
    assert(UniformFillValue(n, 1, n, groups, bytes, src0, 1, &v) && v == 0);
    const uint32_t srcx[1] = {0xff00ff00u};
    assert(UniformFillValue(n, 1, n, groups, bytes, srcx, 1, &v) && v == 0xff00ff00u);
    // a pattern of equal words is one dword; of different ones is not
    const uint32_t same4[4] = {7, 7, 7, 7}, diff4[4] = {7, 7, 8, 7};
    assert(UniformFillValue(n, 4, n, groups, bytes, same4, 4, &v) && v == 7);
    assert(!UniformFillValue(n, 4, n, groups, bytes, diff4, 4, &v));
    // pattern words past the source read 0
    assert(!UniformFillValue(n, 4, n, groups, bytes, same4, 2, &v));
    assert(UniformFillValue(n, 4, n, groups, bytes, src0, 1, &v) && v == 0);
    // not all of the destination: count, user data or threads short of it
    assert(!UniformFillValue(n - 1, 1, n, groups, bytes, src0, 1, &v));
    assert(!UniformFillValue(n, 1, n - 64, groups, bytes, src0, 1, &v));
    assert(!UniformFillValue(n, 1, n, groups - 1, bytes, src0, 1, &v));
    // more threads and a larger count than the destination: still exactly all of it
    assert(UniformFillValue(n + 1000, 1, n + 1000, groups + 10, bytes, src0, 1, &v) && v == 0);
    // zero modulus, an over-long pattern, an empty destination
    assert(!UniformFillValue(n, 0, n, groups, bytes, src0, 1, &v));
    assert(!UniformFillValue(n, 65, n, groups, bytes, src0, 1, &v));
    assert(!UniformFillValue(0, 1, 0, groups, 0, src0, 1, &v));
    // UniformFillValueMask: thread i stores src[i & c1]
    assert(UniformFillValueMask(n, 0, n, groups, bytes, src0, 1, &v) && v == 0); // mask 0: src[0] everywhere
    assert(UniformFillValueMask(n, 0, n, groups, bytes, srcx, 1, &v) && v == 0xff00ff00u);
    assert(UniformFillValueMask(n, 3, n, groups, bytes, same4, 4, &v) && v == 7);
    assert(!UniformFillValueMask(n, 3, n, groups, bytes, diff4, 4, &v));
    const uint32_t sub[4] = {5, 9, 5, 9}; // mask 2 reaches indices 0 and 2 only
    assert(UniformFillValueMask(n, 2, n, groups, bytes, sub, 4, &v) && v == 5);
    assert(!UniformFillValueMask(n, 1, n, groups, bytes, sub, 4, &v));
    assert(!UniformFillValueMask(n, 3, n, groups, bytes, same4, 2, &v)); // indices past the source read 0
    assert(!UniformFillValueMask(n - 1, 0, n, groups, bytes, src0, 1, &v)); // not all of it
    assert(!UniformFillValueMask(n, 0, n, groups - 1, bytes, src0, 1, &v));
    assert(!UniformFillValueMask(n, 64, n, groups, bytes, src0, 1, &v));
    printf("fill_clear_unit: OK\n");
    return 0;
}
