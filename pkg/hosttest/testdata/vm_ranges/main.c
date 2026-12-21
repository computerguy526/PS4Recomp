#include <stdio.h>
#include <stdlib.h>

#include "recomp_vm_ranges.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void) {
    bool sorted;
    // touching pieces merge, gaps stay
    RecompVmRange a[] = {{0x1000, 0x1000}, {0x2000, 0x2000}, {0x4000, 0x1000}, {0x6000, 0x1000}, {0x7000, 0x1000}, {0x9000, 0x1000}};
    size_t n = recomp_vm_merge_ranges(a, 6, &sorted);
    CHECK(sorted && n == 3);
    CHECK(a[0].addr == 0x1000 && a[0].size == 0x4000);
    CHECK(a[1].addr == 0x6000 && a[1].size == 0x2000);
    CHECK(a[2].addr == 0x9000 && a[2].size == 0x1000);
    // not ascending: untouched, caller keeps the list
    RecompVmRange b[] = {{0x3000, 0x1000}, {0x1000, 0x1000}};
    n = recomp_vm_merge_ranges(b, 2, &sorted);
    CHECK(!sorted && n == 0 && b[0].addr == 0x3000 && b[1].addr == 0x1000);
    // overlapping: not sorted either
    RecompVmRange c[] = {{0x1000, 0x2000}, {0x2000, 0x1000}};
    recomp_vm_merge_ranges(c, 2, &sorted);
    CHECK(!sorted);
    // empty and single
    CHECK(recomp_vm_merge_ranges(a, 0, &sorted) == 0 && sorted);
    RecompVmRange d[] = {{0x5000, 0x10}};
    CHECK(recomp_vm_merge_ranges(d, 1, &sorted) == 1 && sorted && d[0].size == 0x10);
    // containment cursor over ascending queries (ranges a: [0x1000,0x5000) [0x6000,0x8000) [0x9000,0xa000))
    size_t j = 0;
    CHECK(recomp_vm_range_contains(a, 3, &j, 0x1000, 0x1000));
    CHECK(recomp_vm_range_contains(a, 3, &j, 0x4000, 0x1000));
    CHECK(!recomp_vm_range_contains(a, 3, &j, 0x5000, 0x1000)); // in the gap
    CHECK(!recomp_vm_range_contains(a, 3, &j, 0x7000, 0x2000)); // sticks out of [0x6000,0x8000)
    CHECK(recomp_vm_range_contains(a, 3, &j, 0x7000, 0x1000));
    CHECK(!recomp_vm_range_contains(a, 3, &j, 0x8000, 0x1000)); // gap
    CHECK(recomp_vm_range_contains(a, 3, &j, 0x9000, 0x1000));
    CHECK(!recomp_vm_range_contains(a, 3, &j, 0xa000, 0x1000)); // past the end
    // many touching pieces collapse to one range (the case that stalled)
    enum { N = 20000 };
    RecompVmRange *big = malloc(N * sizeof *big);
    for (size_t i = 0; i < N; i++) big[i] = (RecompVmRange){0x100000 + i * 0x4000, 0x4000};
    CHECK(recomp_vm_merge_ranges(big, N, &sorted) == 1 && sorted && big[0].size == (uint64_t)N * 0x4000);
    free(big);
    printf("PASS vm_ranges\n");
    return 0;
}
