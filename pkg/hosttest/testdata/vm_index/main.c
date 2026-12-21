#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "recomp_vm_index.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static GuestVMExtent *mk(uint64_t a, uint64_t s, bool fr) {
    GuestVMExtent *e = calloc(1, sizeof(*e));
    e->addr = a; e->size = s; e->is_free = fr;
    return e;
}
static void append(GuestContext *c, GuestVMExtent *e) {  // the legacy init order: appended at the tail
    GuestVMExtent **pp = &c->vm_extents;
    while (*pp) { e->prev = *pp; pp = &(*pp)->next; }
    *pp = e;
}
// brute-force "first extent with end > addr" over the list
static GuestVMExtent *brute(GuestContext *c, uint64_t addr) {
    GuestVMExtent *best = NULL;
    for (GuestVMExtent *e = c->vm_extents; e; e = e->next)
        if (e->addr + e->size > addr && (!best || e->addr < best->addr)) best = e;
    return best;
}
// blocks: none empty, none over the block size, extents ascending and disjoint across all blocks, and
// the index holds exactly the list's extents
static void check_blocks(GuestContext *c) {
    const GuestVMExtent *prev = NULL;
    size_t n = 0, listn = 0;
    for (size_t b = 0; b < c->vm_index_n; b++) {
        CHECK(c->vm_index[b]->n > 0 && c->vm_index[b]->n <= RECOMP_VM_IDX_BLOCK);
        for (size_t i = 0; i < c->vm_index[b]->n; i++, n++) {
            const GuestVMExtent *e = c->vm_index[b]->e[i];
            if (prev) CHECK(prev->addr + prev->size <= e->addr);
            prev = e;
        }
    }
    for (GuestVMExtent *e = c->vm_extents; e; e = e->next) listn++;
    CHECK(n == listn && n == recomp_vm_index_count(c));
}
static void check_all(GuestContext *c) {
    for (uint64_t a = 0; a < 0x30000; a += 0x700) CHECK(recomp_vm_extent_lower(c, a) == brute(c, a));
    for (uint64_t a = 0x1000000000ULL; a < 0x1000040000ULL; a += 0x9000) CHECK(recomp_vm_extent_lower(c, a) == brute(c, a));
    // sorted index and sorted list agree
    check_blocks(c);
}

int main(void) {
    GuestContext *c = calloc(1, sizeof(*c));
    // main_stack after the pool extent (what the runtime used to build): lookups must still be right
    append(c, mk(0x10000, 0x10000, true));          // heap
    append(c, mk(0x1000000000ULL, 0x40000, true));  // pool
    append(c, mk(0x20000, 0x8000, false));          // main_stack, appended last
    GuestVMExtent *st = c->vm_extents->next->next;
    CHECK(recomp_vm_extent_at(c, 0x20010) == st);
    CHECK(recomp_vm_extent_at(c, 0x28000) == NULL);
    CHECK(recomp_vm_extent_lower(c, 0x28000) == c->vm_extents->next);  // next above is the pool
    CHECK(recomp_vm_extent_at(c, 0x1000000100ULL) == c->vm_extents->next);
    CHECK(recomp_vm_extent_at(c, 0x5000) == NULL && recomp_vm_extent_lower(c, 0x5000) == c->vm_extents);
    CHECK(recomp_vm_extent_lower(c, 0x2000000000ULL) == NULL);
    check_all(c);

    // sorted list insertion puts the stack between heap and pool
    GuestContext *d = calloc(1, sizeof(*d));
    recomp_vm_list_insert_sorted(d, mk(0x1000000000ULL, 0x40000, true));
    recomp_vm_list_insert_sorted(d, mk(0x10000, 0x10000, true));
    recomp_vm_list_insert_sorted(d, mk(0x20000, 0x8000, false));
    CHECK(d->vm_extents->addr == 0x10000 && d->vm_extents->next->addr == 0x20000 &&
          d->vm_extents->next->next->addr == 0x1000000000ULL && d->vm_extents->next->next->prev == d->vm_extents->next);
    CHECK(d->vm_extents->prev == NULL);

    // incremental insert/remove stays equal to brute force over a random split/merge sequence
    GuestContext *r = calloc(1, sizeof(*r));
    append(r, mk(0x1000, 0x2000000, true));
    CHECK(recomp_vm_extent_at(r, 0x1000) == r->vm_extents);  // builds the index
    srand(7);
    for (int it = 0; it < 60000; it++) {
        GuestVMExtent *e = r->vm_extents;
        int skip = rand() % 1200;
        while (skip-- > 0 && e->next) e = e->next;
        if (rand() % 3 && e->size >= 0x2000) {  // split e at a page inside it
            uint64_t at = e->addr + 0x1000 * (1 + rand() % (e->size / 0x1000 - 1));
            GuestVMExtent *t = mk(at, e->addr + e->size - at, !e->is_free);
            t->prev = e; t->next = e->next;
            if (e->next) e->next->prev = t;
            e->size = at - e->addr;
            e->next = t;
            recomp_vm_index_insert(r, t);
        } else if (e->next) {  // merge e with its successor
            GuestVMExtent *n = e->next;
            e->size += n->size;
            e->next = n->next;
            if (n->next) n->next->prev = e;
            recomp_vm_index_remove(r, n);
            free(n);
        }
        if (it % 97 == 0) {
            for (uint64_t a = 0; a < 0x2010000; a += 0x11100) CHECK(recomp_vm_extent_lower(r, a) == brute(r, a));
            CHECK(r->vm_index_valid);
            check_blocks(r);
        }
    }
    // an invalidated index rebuilds on the next lookup
    recomp_vm_index_invalidate(r);
    CHECK(!r->vm_index_valid);
    for (uint64_t a = 0; a < 0x30000; a += 0x1100) CHECK(recomp_vm_extent_lower(r, a) == brute(r, a));
    CHECK(r->vm_index_valid);
    // rough cost of one lookup over 6000 extents: the old list walk (with the name test) vs the index
    GuestContext *b = calloc(1, sizeof(*b));
    for (int i = 0; i < 6000; i++) { GuestVMExtent *e = mk(0x100000 + (uint64_t)i * 0x4000, 0x4000, i % 3 == 0); append(b, e); }
    struct timespec t0, t1;
    volatile uint64_t sink = 0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < 2000; i++) { uint64_t a = 0x100000 + (uint64_t)((i * 2654435761u) % 6000) * 0x4000;
        for (GuestVMExtent *e = b->vm_extents; e; e = e->next) if (a >= e->addr && a < e->addr + e->size && !(e->is_free || e->name[0])) { sink += e->addr; break; } }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double lin = ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / 2000;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < 2000; i++) { uint64_t a = 0x100000 + (uint64_t)((i * 2654435761u) % 6000) * 0x4000; sink += recomp_vm_extent_at(b, a)->addr; }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double idx = ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / 2000;
    // incremental insert/remove cost at 60000 extents (one block moves, not the whole index)
    GuestContext *m = calloc(1, sizeof(*m));
    for (int i = 0; i < 60000; i++) append(m, mk(0x100000 + (uint64_t)i * 0x8000, 0x4000, false));
    CHECK(recomp_vm_extent_at(m, 0x100000) != NULL);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < 20000; i++) {
        GuestVMExtent *e = recomp_vm_extent_at(m, 0x100000 + (uint64_t)((i * 7919u) % 60000) * 0x8000);
        GuestVMExtent *t = mk(e->addr + 0x4000, 0x2000, true);
        t->prev = e; t->next = e->next; if (e->next) e->next->prev = t; e->next = t;
        recomp_vm_index_insert(m, t);
        recomp_vm_index_remove(m, t);
        e->next = t->next; if (t->next) t->next->prev = e;
        free(t);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    CHECK(m->vm_index_valid);
    check_blocks(m);
    printf("insert+remove at 60000 extents: %.0f ns\n", ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec)) / 20000);
    printf("lookup over 6000 extents: list walk %.0f ns, index %.0f ns\n", lin, idx);
    printf("PASS vm_index\n");
    return 0;
}
