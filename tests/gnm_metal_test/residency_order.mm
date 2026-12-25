// SPDX-License-Identifier: GPL-2.0-or-later
//
// Ordering rules of GnmResidency (ps4_gnm_residency.h) that the macOS GPU driver depends on. A residency set
// does not retain its allocations, and the IOGPU kernel side panics ("Memory object not found in
// fMemoryCountedSet or fPendingMemorySet", IOGPUGroupMemory.cpp) when it meets a freed allocation that a set
// still lists, or a commit that both removes and adds the same allocation. So:
//  (a) an allocation stays alive until the commit that takes it out of its set has run;
//  (b) a removal and an add of the same allocation never land in one commit (an Add after the removal
//      became due cancels it: no set call at all);
//  (c) with frame batching, due removals reach the set only at the first commit after a frame end (or once
//      enough of them wait), while adds are committed at once;
//  and the journal check (PS4_GNM_RESIDENCY_CHECK) counts a commit that breaks (b) when the safe path is off.
// Real residency sets, synthetic buffers; nothing runs on the GPU. Exit 77: no device with residency sets.
#include "ps4_gnm_residency.h"
#import <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>

using namespace ps4gnm;

static int fails;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            fails++;                                                              \
        }                                                                         \
    } while (0)

static id<MTLBuffer> Buf(id<MTLDevice> dev) {
    return [dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
}

static bool InSet(GnmResidency& r, id<MTLAllocation> a) {
    return [r.Set(GnmResidencyClass::Guest) containsAllocation:a];
}

int main() {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev || ![dev respondsToSelector:@selector(newResidencySetWithDescriptor:error:)]) {
        fprintf(stderr, "no Metal device with residency sets\n");
        return 77;
    }
    std::string why;
    // (a) alive until the removing commit
    {
        GnmResidency r;
        CHECK(r.Init(dev, &why));
        __weak id<MTLBuffer> weak = nil;
        @autoreleasepool {
            id<MTLBuffer> b = Buf(dev);
            weak = b;
            r.Add(b, GnmResidencyClass::Guest);
            r.Commit();
            r.Remove(b, 5);
            b = nil;
        }
        r.Retire(5);
        CHECK(!r.Contains(weak)); // logically out of its set from the Retire on
        CHECK(weak != nil);       // but alive: the set still lists it until the commit
        @autoreleasepool {
            r.Commit();
        }
        CHECK(weak == nil); // committed out: let go
        CHECK(r.Count() == 0);
    }
    // (b) a due removal followed by an Add before the commit: no remove + add in one commit
    {
        GnmResidency r;
        CHECK(r.Init(dev, &why));
        r.SetJournal(true);
        id<MTLBuffer> b = Buf(dev);
        r.Add(b, GnmResidencyClass::Guest);
        r.Commit();
        r.Remove(b, 3);
        r.Retire(3);
        r.Add(b, GnmResidencyClass::Guest); // re-used before the removal was committed
        CHECK(r.Contains(b));
        r.Commit();
        CHECK(InSet(r, b));
        CHECK(r.JournalViolations() == 0);
        // a later removal still works
        r.Remove(b, 4);
        r.Retire(4);
        r.Commit();
        CHECK(!InSet(r, b) && !r.Contains(b));
        CHECK(r.JournalViolations() == 0);
    }
    // the journal sees a violation when the safe path is off (mutation check of the journal itself)
    {
        GnmResidency r;
        CHECK(r.Init(dev, &why));
        r.SetSafe(false);
        r.SetJournal(true);
        id<MTLBuffer> b = Buf(dev);
        r.Add(b, GnmResidencyClass::Guest);
        r.Commit();
        r.Remove(b, 3);
        r.Retire(3);
        r.Add(b, GnmResidencyClass::Guest);
        r.Commit();
        CHECK(r.JournalViolations() == 1);
    }
    // (c) frame batching: removals wait for a frame end, adds do not
    {
        GnmResidency r;
        CHECK(r.Init(dev, &why));
        r.SetFrameBatch(true);
        id<MTLBuffer> a = Buf(dev), b = Buf(dev);
        r.Add(a, GnmResidencyClass::Guest);
        r.Commit();
        CHECK(InSet(r, a));
        r.Remove(a, 2);
        r.Retire(2);
        r.Add(b, GnmResidencyClass::Guest);
        r.Commit(); // mid-frame: b in, a still listed (and alive)
        CHECK(InSet(r, b) && InSet(r, a) && !r.Contains(a));
        CHECK(r.DoomedCount() == 1);
        r.NoteFrame();
        r.Commit();
        CHECK(!InSet(r, a) && InSet(r, b) && r.DoomedCount() == 0);
        CHECK(r.RemovalCommits() == 1);
    }
    // teardown: a residency object destroyed with due removals releases them only after its sets are emptied
    {
        __weak id<MTLBuffer> weak = nil;
        {
            GnmResidency r;
            CHECK(r.Init(dev, &why));
            @autoreleasepool {
                id<MTLBuffer> b = Buf(dev);
                weak = b;
                r.Add(b, GnmResidencyClass::Guest);
                r.Commit();
                r.Remove(b, 1);
                b = nil;
            }
            r.Retire(1);
            CHECK(weak != nil);
        }
        CHECK(weak == nil);
    }
    if (fails) {
        fprintf(stderr, "residency_order: %d failed\n", fails);
        return 1;
    }
    printf("residency_order: ok\n");
    return 0;
}
