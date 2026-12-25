// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - PS4_GNM_RES_TRIM=N (Metal 4, default off): allocations of the guest-memory and texture
// residency sets that no work used for N frames leave their set while the renderer still holds them
// (GnmResidency::Trim), and go back in at their next use (GnmResidency::Touch, from every bind, use,
// draw, copy and attachment of the backend), before the commit of the command buffer that uses them.
//
// Why: on 8 GB Macs (box8, M2) the macOS GPU driver's wired-memory collector runs at every command
// buffer once the process passes its wired budget, finds nothing it may free (every allocation sits
// in a queue-attached residency set) and logs "IOGPUCommandDescriptor::prepare ... FAILED To Free";
// each command buffer then starts ~24 ms late with the GPU idle (research spm8g, fableslow8). Taking
// idle allocations out of the sets gives the collector pages it may unwire.
//
// This header: the word's parser and the encoder thread's touch cache (no Metal), host-tested by
// tests/gnmdriver/restrim_unit.mm.
#ifndef PS4_GNM_RESTRIM_H
#define PS4_GNM_RESTRIM_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace ps4gnm {

// PS4_GNM_RES_TRIM: unset, "" or "0": off (0); "2".."36000": idle frames before a trim. false: not a
// number in range (the caller stops with a FATAL line: a word that silently does nothing is worse).
// 1 is refused: an allocation used every other frame would leave and come back every frame.
inline bool ParseResTrim(const char* s, uint32_t* frames) {
    *frames = 0;
    if (!s || !*s) return true;
    char* end = nullptr;
    const long v = strtol(s, &end, 10);
    if (!end || *end || end == s) return false;
    if (v == 0) return true;
    if (v < 2 || v > 36000) return false;
    *frames = (uint32_t)v;
    return true;
}

// The encoder thread's filter in front of GnmResidency::Touch (a map lookup under a mutex): an
// allocation already touched for the open seq is not touched again. Direct-mapped by pointer; an
// entry counts only for its seq and the cache's generation, which Invalidate bumps whenever a trim
// is scheduled (a hit must never hide a use from an allocation that may leave its set).
struct ResTouchCache {
    static constexpr uint32_t kSize = 4096; // power of two
    struct E {
        const void* p = nullptr;
        uint64_t seq = 0;
        uint32_t gen = 0;
    };
    E e[kSize];
    uint32_t gen = 1;
    uint64_t hits = 0, misses = 0;
    static uint32_t Index(const void* p) {
        const uint64_t x = (uint64_t)(uintptr_t)p;
        return (uint32_t)((x >> 4) ^ (x >> 16)) & (kSize - 1);
    }
    // true: p was touched for seq since the last Invalidate (skip); false: touch it (now recorded)
    bool Seen(const void* p, uint64_t seq) {
        E& x = e[Index(p)];
        if (x.p == p && x.seq == seq && x.gen == gen) {
            hits++;
            return true;
        }
        x.p = p;
        x.seq = seq;
        x.gen = gen;
        misses++;
        return false;
    }
    void Invalidate() {
        if (++gen == 0) { // wrapped: old entries could match again
            memset((void*)e, 0, sizeof(e));
            gen = 1;
        }
    }
};

} // namespace ps4gnm

#endif // PS4_GNM_RESTRIM_H
