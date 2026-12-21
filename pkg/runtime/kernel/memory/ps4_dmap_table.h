// SPDX-License-Identifier: GPL-2.0-or-later
// Guest direct-memory mappings (guest virtual range -> physical offset), kept address-sorted and
// non-overlapping in blocks of up to PS4_DMAP_BLOCK entries (B+-tree leaves without inner levels). It replaces
// an unsorted linked list that every unmap and every lookup walked from the head: a title that streams
// textures through sceKernelBatchMap keeps tens of thousands of mappings, and its main thread spent ~16 % of
// its time in that walk (Spider-Man CUSA02299, `sample`, pass 8). A flat sorted array was tried first: the
// walk became a memmove of the array tail on every map and unmap, still ~10 % of the main thread. Now
// lookup is two binary searches and an insert or remove moves at most one block (<= 3 KiB); the block list
// itself moves only when a block splits or empties.
//
// Entries never overlap. Adding a mapping over an existing one (mach_vm_remap with VM_FLAGS_OVERWRITE
// replaces the host pages, so the old mapping is gone) clips the old entry first; the list kept both, and
// the older one could later be "unmapped" again by a release of its physical range although that guest
// range now held other memory. `clipped` counts such overlaps.
// Not thread-safe: the caller holds g_direct_mutex.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PS4_DMAP_BLOCK 128

typedef struct Ps4Dmap {
    uint64_t vaddr;
    uint64_t size;
    uint64_t phys;
} Ps4Dmap;

typedef struct Ps4DmapBlock {
    size_t n;
    Ps4Dmap v[PS4_DMAP_BLOCK];
} Ps4DmapBlock;

typedef struct Ps4DmapTable {
    Ps4DmapBlock **b; // blocks in address order, none empty
    size_t nb, cap;   // blocks, room in b
    size_t n;         // entries in all blocks
    uint64_t clipped; // adds that overlapped an existing entry
} Ps4DmapTable;

static inline uint64_t ps4_dmap_end(const Ps4Dmap *m) { return m->vaddr + m->size; }

// First block whose last entry ends above addr (nb when none).
static inline size_t ps4_dmap_block_lower(const Ps4DmapTable *t, uint64_t addr) {
    size_t lo = 0, hi = t->nb;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const Ps4DmapBlock *b = t->b[mid];
        if (ps4_dmap_end(&b->v[b->n - 1]) <= addr) lo = mid + 1; else hi = mid;
    }
    return lo;
}

// First entry of block b whose end is above addr (b->n when none).
static inline size_t ps4_dmap_pos_lower(const Ps4DmapBlock *b, uint64_t addr) {
    size_t lo = 0, hi = b->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ps4_dmap_end(&b->v[mid]) <= addr) lo = mid + 1; else hi = mid;
    }
    return lo;
}

static inline bool ps4_dmap_grow(Ps4DmapTable *t) {
    if (t->nb < t->cap) return true;
    size_t cap = t->cap * 2 + 16;
    Ps4DmapBlock **v = (Ps4DmapBlock **)realloc(t->b, cap * sizeof(*v));
    if (!v) return false;
    t->b = v;
    t->cap = cap;
    return true;
}

// Inserts m at position pos of block bi (bi == nb: a new last block). Splits a full block in halves.
static inline bool ps4_dmap_insert_at(Ps4DmapTable *t, size_t bi, size_t pos, Ps4Dmap m) {
    if (bi == t->nb) {
        if (bi > 0 && t->b[bi - 1]->n < PS4_DMAP_BLOCK) {
            bi--;
            pos = t->b[bi]->n;
        } else {
            Ps4DmapBlock *nb = (Ps4DmapBlock *)malloc(sizeof(*nb));
            if (!nb || !ps4_dmap_grow(t)) { free(nb); return false; }
            nb->n = 0;
            t->b[t->nb++] = nb;
            pos = 0;
        }
    }
    Ps4DmapBlock *b = t->b[bi];
    if (b->n == PS4_DMAP_BLOCK) {
        Ps4DmapBlock *nb = (Ps4DmapBlock *)malloc(sizeof(*nb));
        if (!nb || !ps4_dmap_grow(t)) { free(nb); return false; }
        const size_t half = PS4_DMAP_BLOCK / 2;
        memcpy(nb->v, b->v + half, (b->n - half) * sizeof(b->v[0]));
        nb->n = b->n - half;
        b->n = half;
        memmove(&t->b[bi + 2], &t->b[bi + 1], (t->nb - bi - 1) * sizeof(*t->b));
        t->b[bi + 1] = nb;
        t->nb++;
        if (pos > half) { b = nb; pos -= half; }
    }
    memmove(&b->v[pos + 1], &b->v[pos], (b->n - pos) * sizeof(b->v[0]));
    b->v[pos] = m;
    b->n++;
    t->n++;
    return true;
}

// Removes entries [pos, pos+k) of block bi; drops the block when it empties.
static inline void ps4_dmap_remove_at(Ps4DmapTable *t, size_t bi, size_t pos, size_t k) {
    Ps4DmapBlock *b = t->b[bi];
    memmove(&b->v[pos], &b->v[pos + k], (b->n - pos - k) * sizeof(b->v[0]));
    b->n -= k;
    t->n -= k;
    if (b->n == 0) {
        free(b);
        memmove(&t->b[bi], &t->b[bi + 1], (t->nb - bi - 1) * sizeof(*t->b));
        t->nb--;
    }
}

// Removes guest [addr, addr+size) from the table. Each overlapped piece is reported to cb (ascending
// address) before the entry is trimmed, split or dropped. False only when memory for a split is
// unavailable (the entry being split is then unchanged; cb has run for the earlier pieces).
static inline bool ps4_dmap_unmap(Ps4DmapTable *t, uint64_t addr, uint64_t size,
                                  void (*cb)(void *arg, uint64_t start, uint64_t end), void *arg) {
    const uint64_t end = addr + size;
    size_t bi = ps4_dmap_block_lower(t, addr);
    size_t i = bi < t->nb ? ps4_dmap_pos_lower(t->b[bi], addr) : 0;
    while (bi < t->nb) {
        Ps4DmapBlock *b = t->b[bi];
        if (i >= b->n) { bi++; i = 0; continue; }
        Ps4Dmap *m = &b->v[i];
        if (m->vaddr >= end) break;
        const uint64_t mend = ps4_dmap_end(m);
        const uint64_t ostart = m->vaddr > addr ? m->vaddr : addr;
        const uint64_t oend = mend < end ? mend : end;
        if (ostart > m->vaddr && oend < mend) { // the range is inside the entry: split it in two
            const Ps4Dmap tail = {oend, mend - oend, m->phys + (oend - m->vaddr)};
            const uint64_t head = ostart - m->vaddr;
            if (!ps4_dmap_insert_at(t, bi, i + 1, tail)) return false;
            // the insert may have split the block and moved the head entry: find it again (the first
            // entry that ends above ostart - 1; it still ends at mend)
            const size_t hb = ps4_dmap_block_lower(t, ostart - 1);
            t->b[hb]->v[ps4_dmap_pos_lower(t->b[hb], ostart - 1)].size = head;
            if (cb) cb(arg, ostart, oend);
            return true; // nothing after it can overlap (entries are disjoint)
        }
        if (cb) cb(arg, ostart, oend);
        if (ostart > m->vaddr) { // keep the head
            m->size = ostart - m->vaddr;
            i++;
        } else if (oend < mend) { // keep the tail
            m->phys += oend - m->vaddr;
            m->size = mend - oend;
            m->vaddr = oend;
            i++;
        } else { // whole entry: drop it and any further whole entries of this block in one move
            size_t j = i + 1;
            while (j < b->n && ps4_dmap_end(&b->v[j]) <= end) {
                if (cb) cb(arg, b->v[j].vaddr, ps4_dmap_end(&b->v[j]));
                j++;
            }
            const size_t nb_before = t->nb;
            ps4_dmap_remove_at(t, bi, i, j - i);
            if (t->nb < nb_before) i = 0; // block bi went away: bi now names the next block
        }
    }
    return true;
}

// Adds guest [vaddr, vaddr+size) -> phys. An overlapped part of an existing entry is removed first
// (counted in clipped). False when out of memory (nothing added).
static inline bool ps4_dmap_add(Ps4DmapTable *t, uint64_t vaddr, uint64_t size, uint64_t phys) {
    if (size == 0) return true;
    size_t bi = ps4_dmap_block_lower(t, vaddr);
    size_t pos = bi < t->nb ? ps4_dmap_pos_lower(t->b[bi], vaddr) : 0;
    if (bi < t->nb && t->b[bi]->v[pos].vaddr < vaddr + size) {
        t->clipped++;
        if (!ps4_dmap_unmap(t, vaddr, size, NULL, NULL)) return false;
        bi = ps4_dmap_block_lower(t, vaddr);
        pos = bi < t->nb ? ps4_dmap_pos_lower(t->b[bi], vaddr) : 0;
    }
    const Ps4Dmap m = {vaddr, size, phys};
    return ps4_dmap_insert_at(t, bi, pos, m);
}

// The entry holding addr, or NULL.
static inline const Ps4Dmap *ps4_dmap_find(const Ps4DmapTable *t, uint64_t addr) {
    const size_t bi = ps4_dmap_block_lower(t, addr);
    if (bi >= t->nb) return NULL;
    const Ps4DmapBlock *b = t->b[bi];
    const Ps4Dmap *m = &b->v[ps4_dmap_pos_lower(b, addr)];
    return m->vaddr <= addr ? m : NULL;
}

// Calls fn for every entry in address order (fn returns false to stop).
static inline void ps4_dmap_each(const Ps4DmapTable *t, bool (*fn)(void *arg, const Ps4Dmap *m), void *arg) {
    for (size_t bi = 0; bi < t->nb; bi++)
        for (size_t i = 0; i < t->b[bi]->n; i++)
            if (!fn(arg, &t->b[bi]->v[i])) return;
}
