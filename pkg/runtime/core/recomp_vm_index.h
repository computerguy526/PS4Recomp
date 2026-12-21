// SPDX-License-Identifier: GPL-2.0-or-later
// Address-sorted index over the guest VM extent list (GuestContext::vm_extents). Lookups of "the extent at
// or after an address" were linear walks of a list of thousands of pieces (some with a name search per
// piece) on every map, protect, query and free; with the index they are a binary search, and callers walk
// the list from there and stop at the end of their range. The list itself is kept in address order
// (recomp_vm_list_insert_sorted), so `next` from the found extent ascends.
// The index is guarded by vm_mutex like the list. Mutators keep it exact with recomp_vm_index_insert /
// recomp_vm_index_remove after the extent's addr and size are final; anything else that changes the list
// calls recomp_vm_index_invalidate and the next lookup rebuilds it (one list walk).
#pragma once
#include <stdlib.h>
#include <string.h>

#include "recomp_context.h"

// The index is a list of blocks (B+-tree leaves without the inner levels): each block holds up to
// RECOMP_VM_IDX_BLOCK extent pointers in address order, and the blocks are in address order. A flat array
// moved its whole tail on every insert and remove; titles that stream through sceKernelBatchMap keep tens
// of thousands of extents and split/merge some on every map and unmap, so that move was a few percent of
// their main thread (Spider-Man CUSA02299, pass 8). Now an insert or remove moves at most one block, and
// the block list itself moves only when a block splits or empties.
#define RECOMP_VM_IDX_BLOCK 256

typedef struct RecompVmIdxBlock {
    size_t n;
    GuestVMExtent *e[RECOMP_VM_IDX_BLOCK];
} RecompVmIdxBlock;

static inline void recomp_vm_index_free_blocks(GuestContext *proc) {
    for (size_t i = 0; i < proc->vm_index_n; i++) free(proc->vm_index[i]);
    proc->vm_index_n = 0;
}

static inline void recomp_vm_index_invalidate(GuestContext *proc) { proc->vm_index_valid = false; }

static inline int recomp_vm_index_cmp(const void *a, const void *b) {
    const GuestVMExtent *x = *(GuestVMExtent *const *)a, *y = *(GuestVMExtent *const *)b;
    return x->addr < y->addr ? -1 : x->addr > y->addr;
}

// Room for one more block pointer at the end of the block list.
static inline bool recomp_vm_index_grow(GuestContext *proc, size_t want) {
    if (want <= proc->vm_index_cap && proc->vm_index) return true;
    size_t cap = want + want / 2 + 16;
    RecompVmIdxBlock **v = (RecompVmIdxBlock **)realloc(proc->vm_index, cap * sizeof(*v));
    if (!v) return false;
    proc->vm_index = v;
    proc->vm_index_cap = cap;
    return true;
}

// Rebuilds the index from the list (sorting when the list is out of order); blocks are filled to 3/4.
// False when out of memory; the index stays invalid then and lookups fall back to the list head.
static inline bool recomp_vm_index_rebuild(GuestContext *proc) {
    recomp_vm_index_free_blocks(proc);
    size_t n = 0;
    bool sorted = true;
    for (const GuestVMExtent *e = proc->vm_extents, *p = NULL; e; p = e, e = e->next) {
        if (p && e->addr < p->addr) sorted = false;
        n++;
    }
    GuestVMExtent **all = (GuestVMExtent **)malloc((n ? n : 1) * sizeof(*all));
    if (!all) return false;
    size_t k = 0;
    for (GuestVMExtent *e = proc->vm_extents; e; e = e->next) all[k++] = e;
    if (!sorted) qsort(all, k, sizeof(*all), recomp_vm_index_cmp);
    const size_t fill = RECOMP_VM_IDX_BLOCK * 3 / 4;
    const size_t nb = (k + fill - 1) / fill;
    if (!recomp_vm_index_grow(proc, nb)) { free(all); return false; }
    for (size_t b = 0; b < nb; b++) {
        RecompVmIdxBlock *blk = (RecompVmIdxBlock *)malloc(sizeof(*blk));
        if (!blk) { proc->vm_index_n = b; recomp_vm_index_free_blocks(proc); free(all); return false; }
        const size_t from = b * fill, cnt = k - from < fill ? k - from : fill;
        memcpy(blk->e, all + from, cnt * sizeof(*all));
        blk->n = cnt;
        proc->vm_index[b] = blk;
    }
    proc->vm_index_n = nb;
    free(all);
    proc->vm_index_valid = true;
    return true;
}

// Number of extents in the index.
static inline size_t recomp_vm_index_count(const GuestContext *proc) {
    size_t n = 0;
    for (size_t b = 0; b < proc->vm_index_n; b++) n += proc->vm_index[b]->n;
    return n;
}

// First block whose last extent ends above addr (vm_index_n when none).
static inline size_t recomp_vm_index_block_lower(const GuestContext *proc, uint64_t addr) {
    size_t lo = 0, hi = proc->vm_index_n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const RecompVmIdxBlock *b = proc->vm_index[mid];
        const GuestVMExtent *e = b->e[b->n - 1];
        if (e->addr + e->size <= addr) lo = mid + 1; else hi = mid;
    }
    return lo;
}

// First extent whose end is above addr (the one holding addr, or the next one above it); NULL when none.
// Without a usable index it returns the list head, so a caller's walk stays correct (just slow).
static inline GuestVMExtent *recomp_vm_extent_lower(GuestContext *proc, uint64_t addr) {
    if (!proc->vm_index_valid && !recomp_vm_index_rebuild(proc)) return proc->vm_extents;
    const size_t bi = recomp_vm_index_block_lower(proc, addr);
    if (bi >= proc->vm_index_n) return NULL;
    const RecompVmIdxBlock *b = proc->vm_index[bi];
    size_t lo = 0, hi = b->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const GuestVMExtent *e = b->e[mid];
        if (e->addr + e->size <= addr) lo = mid + 1; else hi = mid;
    }
    return b->e[lo]; // lo < n: the block's last extent ends above addr
}

// The extent that holds addr, or NULL.
static inline GuestVMExtent *recomp_vm_extent_at(GuestContext *proc, uint64_t addr) {
    GuestVMExtent *e = recomp_vm_extent_lower(proc, addr);
    return e && e->addr <= addr && addr < e->addr + e->size ? e : NULL;
}

// Block that holds (or would hold) an extent starting at addr: the first whose last extent starts at or
// above addr, else the last block.
static inline size_t recomp_vm_index_block_for(const GuestContext *proc, uint64_t addr) {
    size_t lo = 0, hi = proc->vm_index_n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const RecompVmIdxBlock *b = proc->vm_index[mid];
        if (b->e[b->n - 1]->addr < addr) lo = mid + 1; else hi = mid;
    }
    return lo < proc->vm_index_n ? lo : proc->vm_index_n - 1;
}

static inline size_t recomp_vm_index_pos_in(const RecompVmIdxBlock *b, uint64_t addr) {
    size_t lo = 0, hi = b->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (b->e[mid]->addr < addr) lo = mid + 1; else hi = mid;
    }
    return lo;
}

// Adds e (addr and size final, already linked in the list). No-op while the index is invalid.
static inline void recomp_vm_index_insert(GuestContext *proc, GuestVMExtent *e) {
    if (!proc->vm_index_valid) return;
    if (proc->vm_index_n == 0) { proc->vm_index_valid = false; return; } // rebuilt on the next lookup
    const size_t bi = recomp_vm_index_block_for(proc, e->addr);
    RecompVmIdxBlock *b = proc->vm_index[bi];
    size_t pos = recomp_vm_index_pos_in(b, e->addr);
    if (b->n == RECOMP_VM_IDX_BLOCK) { // split the full block in two halves
        RecompVmIdxBlock *nb = (RecompVmIdxBlock *)malloc(sizeof(*nb));
        if (!nb || !recomp_vm_index_grow(proc, proc->vm_index_n + 1)) { free(nb); proc->vm_index_valid = false; return; }
        const size_t half = RECOMP_VM_IDX_BLOCK / 2;
        memcpy(nb->e, b->e + half, (b->n - half) * sizeof(b->e[0]));
        nb->n = b->n - half;
        b->n = half;
        memmove(&proc->vm_index[bi + 2], &proc->vm_index[bi + 1], (proc->vm_index_n - bi - 1) * sizeof(*proc->vm_index));
        proc->vm_index[bi + 1] = nb;
        proc->vm_index_n++;
        if (pos > half) { b = nb; pos -= half; }
    }
    memmove(&b->e[pos + 1], &b->e[pos], (b->n - pos) * sizeof(b->e[0]));
    b->e[pos] = e;
    b->n++;
}

// Drops e (before it is freed). Its addr must still be the one it was indexed under.
static inline void recomp_vm_index_remove(GuestContext *proc, GuestVMExtent *e) {
    if (!proc->vm_index_valid) return;
    if (proc->vm_index_n == 0) { proc->vm_index_valid = false; return; }
    const size_t bi = recomp_vm_index_block_for(proc, e->addr);
    RecompVmIdxBlock *b = proc->vm_index[bi];
    const size_t pos = recomp_vm_index_pos_in(b, e->addr);
    if (pos >= b->n || b->e[pos] != e) { proc->vm_index_valid = false; return; }
    memmove(&b->e[pos], &b->e[pos + 1], (b->n - pos - 1) * sizeof(b->e[0]));
    if (--b->n == 0) {
        free(b);
        memmove(&proc->vm_index[bi], &proc->vm_index[bi + 1], (proc->vm_index_n - bi - 1) * sizeof(*proc->vm_index));
        proc->vm_index_n--;
    }
}

// Links e into the list at its address position (the list stays ascending), without touching the index.
static inline void recomp_vm_list_insert_sorted(GuestContext *proc, GuestVMExtent *e) {
    GuestVMExtent *prev = NULL, *cur = proc->vm_extents;
    while (cur && cur->addr < e->addr) { prev = cur; cur = cur->next; }
    e->prev = prev;
    e->next = cur;
    if (cur) cur->prev = e;
    if (prev) prev->next = e; else proc->vm_extents = e;
}
