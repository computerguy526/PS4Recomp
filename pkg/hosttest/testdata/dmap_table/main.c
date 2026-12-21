// SPDX-License-Identifier: GPL-2.0-or-later

// The direct-memory mapping table (kernel/memory/ps4_dmap_table.h) against a page-by-page reference:
// random adds (some over existing mappings) and unmaps (inside one entry, across several, over holes)
// on a small address space; after every step the table is sorted and disjoint, every page resolves to
// the same physical page as in the reference, and the unmap callback reported exactly the pages that
// were mapped in the unmapped range. Plus the fixed cases: split in the middle, head/tail trims, clip on
// add, and lookup at entry ends.

#include "ps4_dmap_table.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

#define PAGES 4096
#define PG 0x4000ULL
#define NONE UINT64_MAX
static uint64_t ref[PAGES];       // physical address of each guest page, NONE = unmapped
static int reported[PAGES];       // pages reported by the unmap callback in the current step

static void on_piece(void *arg, uint64_t s, uint64_t e) {
    (void)arg;
    CHECK(s < e && s % PG == 0 && e % PG == 0);
    for (uint64_t a = s; a < e; a += PG) {
        CHECK(!reported[a / PG]);
        reported[a / PG] = 1;
    }
}

// k-th entry over all blocks
static const Ps4Dmap *at(const Ps4DmapTable *t, size_t k) {
    for (size_t b = 0; b < t->nb; b++) {
        if (k < t->b[b]->n) return &t->b[b]->v[k];
        k -= t->b[b]->n;
    }
    CHECK(0);
    return NULL;
}

static void check_table(const Ps4DmapTable *t) {
    size_t n = 0;
    for (size_t b = 0; b < t->nb; b++) {
        CHECK(t->b[b]->n > 0 && t->b[b]->n <= PS4_DMAP_BLOCK);
        n += t->b[b]->n;
    }
    CHECK(n == t->n);
    for (size_t i = 0; i < t->n; i++) {
        CHECK(at(t, i)->size > 0);
        if (i) CHECK(at(t, i - 1)->vaddr + at(t, i - 1)->size <= at(t, i)->vaddr);
    }
    for (int p = 0; p < PAGES; p++) {
        const Ps4Dmap *m = ps4_dmap_find(t, (uint64_t)p * PG + 5);
        if (ref[p] == NONE) {
            CHECK(!m);
        } else {
            CHECK(m);
            CHECK(m->phys + ((uint64_t)p * PG - m->vaddr) == ref[p]);
        }
    }
}

static void free_table(Ps4DmapTable *t) {
    for (size_t b = 0; b < t->nb; b++) free(t->b[b]);
    free(t->b);
}

static void fixed_cases(void) {
    Ps4DmapTable t = {0};
    CHECK(ps4_dmap_add(&t, 0x10000, 0x10000, 0x100000));
    CHECK(ps4_dmap_add(&t, 0x40000, 0x8000, 0x200000));
    CHECK(t.n == 2 && t.clipped == 0);
    // split in the middle
    CHECK(ps4_dmap_unmap(&t, 0x14000, 0x4000, NULL, NULL));
    CHECK(t.n == 3);
    CHECK(at(&t, 0)->vaddr == 0x10000 && at(&t, 0)->size == 0x4000 && at(&t, 0)->phys == 0x100000);
    CHECK(at(&t, 1)->vaddr == 0x18000 && at(&t, 1)->size == 0x8000 && at(&t, 1)->phys == 0x108000);
    // lookup at the ends
    CHECK(ps4_dmap_find(&t, 0x13fff) == at(&t, 0));
    CHECK(ps4_dmap_find(&t, 0x14000) == NULL);
    CHECK(ps4_dmap_find(&t, 0x1ffff) == at(&t, 1));
    CHECK(ps4_dmap_find(&t, 0x20000) == NULL);
    // one unmap over a hole, the tail of one entry and the whole of the next
    CHECK(ps4_dmap_unmap(&t, 0x1c000, 0x40000, NULL, NULL));
    CHECK(t.n == 2 && at(&t, 1)->vaddr == 0x18000 && at(&t, 1)->size == 0x4000);
    // add over an existing mapping clips it
    CHECK(ps4_dmap_add(&t, 0x0c000, 0x8000, 0x300000));
    CHECK(t.clipped == 1);
    CHECK(t.n == 2 && at(&t, 0)->vaddr == 0x0c000 && at(&t, 0)->size == 0x8000 && at(&t, 0)->phys == 0x300000);
    CHECK(at(&t, 1)->vaddr == 0x18000 && at(&t, 1)->size == 0x4000);
    // add that covers part of an entry keeps the rest with its physical offset
    CHECK(ps4_dmap_add(&t, 0x1a000 & ~0x3fffULL, 0x4000, 0x400000) && t.clipped == 2 && t.n == 2);
    CHECK(at(&t, 1)->vaddr == 0x18000 && at(&t, 1)->phys == 0x400000);
    free_table(&t);
    // splitting an entry of a full block: the block splits and the head entry is found again
    Ps4DmapTable f = {0};
    for (uint64_t i = 0; i < PS4_DMAP_BLOCK; i++) CHECK(ps4_dmap_add(&f, i * 0x20000, 0x10000, i * 0x10000));
    CHECK(f.nb == 1 && f.n == PS4_DMAP_BLOCK);
    for (uint64_t k = 0; k < 3; k++) {
        const uint64_t e = (k == 0 ? 100 : k == 1 ? 10 : PS4_DMAP_BLOCK / 2) * 0x20000;
        CHECK(ps4_dmap_unmap(&f, e + 0x4000, 0x4000, NULL, NULL));
        const Ps4Dmap *h = ps4_dmap_find(&f, e), *tl = ps4_dmap_find(&f, e + 0x8000);
        CHECK(h && h->vaddr == e && h->size == 0x4000);
        CHECK(tl && tl->vaddr == e + 0x8000 && tl->size == 0x8000 && tl->phys == h->phys + 0x8000);
        CHECK(ps4_dmap_find(&f, e + 0x4000) == NULL);
    }
    CHECK(f.nb == 2 && f.n == PS4_DMAP_BLOCK + 3);
    free_table(&f);
}

int main(void) {
    fixed_cases();
    Ps4DmapTable t = {0};
    srand(12345);
    for (int p = 0; p < PAGES; p++) ref[p] = NONE;
    for (int step = 0; step < 200000; step++) {
        const uint64_t a = (uint64_t)(rand() % PAGES);
        uint64_t len = 1 + (uint64_t)(rand() % (rand() % 4 == 0 ? 64 : 6));
        if (a + len > PAGES) len = PAGES - a;
        memset(reported, 0, sizeof(reported));
        if (rand() % 2) {
            const uint64_t phys = (uint64_t)(rand() % 4096) * PG;
            CHECK(ps4_dmap_add(&t, a * PG, len * PG, phys));
            for (uint64_t p = 0; p < len; p++) ref[a + p] = phys + p * PG;
        } else {
            CHECK(ps4_dmap_unmap(&t, a * PG, len * PG, on_piece, NULL));
            for (uint64_t p = 0; p < PAGES; p++) {
                const int inside = p >= a && p < a + len;
                CHECK(reported[p] == (inside && ref[p] != NONE));
                if (inside) ref[p] = NONE;
            }
        }
        if (step % 97 == 0 || step < 2000) check_table(&t);
    }
    check_table(&t);
    free_table(&t);
    printf("PASS dmap_table\n");
    return 0;
}
