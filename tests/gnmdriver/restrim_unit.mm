// Host test of PS4_GNM_RES_TRIM (ps4_gnm_restrim.h, GnmResidency::Trim / Touch / Pin) with real Metal
// residency sets and synthetic buffers and textures. Checks: the word's parser; the touch cache; an idle
// allocation leaves its set only after N idle frames, only once every group that used it was submitted on
// its queue (both queues), and only once the trim's seq completed; a use before that cancels the trim; a
// use after it puts the allocation back (a texture view through its root); the set's allocated size drops
// and comes back; a release (Remove) of a trimmed allocation erases it; a use never cancels a release;
// Builtin and pinned allocations are never trimmed; Add of a trimmed allocation puts it back; the
// TrimmedAt bookkeeping the PS4_GNM_RESIDENCY_CHECK line uses. Needs a GPU (exit 77 without one).
// --no-gen: Trim ignores the queue generations (mutation: must fail).
#include "ps4_gnm_residency.h"
#include "ps4_gnm_restrim.h"
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
using namespace ps4gnm;

static id<MTLTexture> Tex(id<MTLDevice> dev) {
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:256 height:256 mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
    td.storageMode = MTLStorageModePrivate;
    return [dev newTextureWithDescriptor:td];
}
static id<MTLBuffer> Buf(id<MTLDevice> dev) { return [dev newBufferWithLength:1 << 20 options:MTLResourceStorageModeShared]; }

static void ParserAndCache() {
    uint32_t f = 99;
    CHECK(ParseResTrim(nullptr, &f) && f == 0);
    CHECK(ParseResTrim("", &f) && f == 0);
    CHECK(ParseResTrim("0", &f) && f == 0);
    CHECK(ParseResTrim("60", &f) && f == 60);
    CHECK(ParseResTrim("2", &f) && f == 2);
    CHECK(ParseResTrim("36000", &f) && f == 36000);
    CHECK(!ParseResTrim("1", &f));
    CHECK(!ParseResTrim("-5", &f));
    CHECK(!ParseResTrim("36001", &f));
    CHECK(!ParseResTrim("abc", &f));
    CHECK(!ParseResTrim("60x", &f));
    static ResTouchCache c; // 96 KiB: not on the stack
    int a = 0, b = 0;
    CHECK(!c.Seen(&a, 5)); // first: touch
    CHECK(c.Seen(&a, 5));  // again in the same seq: skip
    CHECK(!c.Seen(&a, 6)); // a later seq: touch
    CHECK(!c.Seen(&b, 6) && c.Seen(&b, 6) && c.Seen(&a, 6));
    c.Invalidate();        // a trim was scheduled: every allocation is touched again
    CHECK(!c.Seen(&a, 6) && !c.Seen(&b, 6));
    c.gen = 0xffffffffu;
    c.Invalidate(); // wrap: cleared, still consistent
    CHECK(c.gen == 1 && !c.Seen(&a, 6) && c.Seen(&a, 6));
}

// RES_TRIM with the safe residency order (PS4_GNM_RES_SAFE, default on since 1.1.6) and its journal: a trim's set
// removal waits for the next Commit, a put-back before it cancels the removal (no set call), so no commit ever
// removes and adds one allocation; a put-back after it re-adds; a release of a trimmed one goes once.
static void SafeOrder(id<MTLDevice> dev) {
    GnmResidency r;
    std::string why;
    CHECK(r.Init(dev, &why));
    r.SetSafe(true);
    r.SetJournal(true);
    r.SetTrimClasses(1u << (int)GnmResidencyClass::Guest);
    id<MTLBuffer> a = Buf(dev), b = Buf(dev), keep = Buf(dev);
    const uint32_t gen[2] = {0, 0};
    r.Trim(0, 10, gen, 0);
    r.Add(a, GnmResidencyClass::Guest);
    r.Add(b, GnmResidencyClass::Guest);
    r.Add(keep, GnmResidencyClass::Guest);
    r.Pin(keep);
    r.Commit();
    const uint64_t full = r.AllocatedSize();
    // trim a + b (idle 10 frames), retired; a used again before any commit
    CHECK(r.Trim(10, 10, gen, 3) == 2);
    r.Retire(3);
    CHECK(r.Trimmed(a) && r.Trimmed(b) && !r.Contains(a));
    CHECK(r.Touch(a, 11, 0, 0)); // put back: its removal never reached the set
    CHECK(r.Contains(a) && !r.Trimmed(a));
    r.Commit();
    CHECK(r.JournalViolations() == 0);
    CHECK(r.AllocatedSize() < full && r.AllocatedSize() > 0); // b out of the set, a and keep in it
    GnmResidency::TrimStats s = r.TrimInfo();
    CHECK(s.trimmed_now == 1);
    // b back after its removal was committed: re-added, the next commit has the set full
    CHECK(r.Touch(b, 12, 0, 0));
    r.Commit();
    CHECK(r.AllocatedSize() == full && r.JournalViolations() == 0);
    // trim b again, then released before the trim's removal was committed: removed once, at a commit
    const uint32_t gen1[2] = {1, 0}; // the groups that used a and b (queue 0, first submit) are submitted
    CHECK(r.Trim(30, 10, gen1, 5) == 2); // a (idle since 11) and b (12)
    r.Retire(5);
    r.Remove(b, 6);
    r.Retire(6);
    r.NoteFrame();
    r.Commit();
    CHECK(r.JournalViolations() == 0 && r.Count() == 2 && !r.Contains(b) && r.DoomedCount() == 0);
    CHECK(r.Touch(a, 31, 0, 0)); // a's committed trim: back
    r.Commit();
    CHECK(r.JournalViolations() == 0 && r.Contains(a) && r.Contains(keep));
    s = r.TrimInfo();
    CHECK(s.trimmed_now == 0 && s.trimmed_bytes == 0);
}

int main(int argc, char** argv) {
    const bool nogen = argc > 1 && !strcmp(argv[1], "--no-gen");
    ParserAndCache();
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev || ![dev respondsToSelector:@selector(newResidencySetWithDescriptor:error:)]) {
            fprintf(stderr, "no Metal device with residency sets\n");
            return 77;
        }
        SafeOrder(dev);
        GnmResidency r;
        std::string why;
        CHECK(r.Init(dev, &why));
        r.TrackRemoved(true);
        r.SetTrimClasses((1u << (int)GnmResidencyClass::Guest) | (1u << (int)GnmResidencyClass::Texture));
        id<MTLBuffer> g = Buf(dev), h = Buf(dev), pinned = Buf(dev), bi = Buf(dev);
        id<MTLTexture> t = Tex(dev);
        id<MTLTexture> tv = [t newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB];
        const uint32_t N = 10;
        uint32_t gen[2] = {3, 0};
        auto trim = [&](uint64_t frame, uint64_t after_seq) {
            uint32_t gq[2] = {gen[0], gen[1]};
            if (nogen) gq[0] = gq[1] = 0xffffffffu; // mutation: every group counts as submitted
            return r.Trim(frame, N, gq, after_seq);
        };
        r.Trim(0, N, gen, 0); // the residency's frame is 0
        r.Add(g, GnmResidencyClass::Guest);
        r.Add(h, GnmResidencyClass::Guest);
        r.Add(pinned, GnmResidencyClass::Guest);
        r.Pin(pinned);
        r.Add(bi, GnmResidencyClass::Builtin);
        r.Add(t, GnmResidencyClass::Texture);
        r.Commit();
        const uint64_t full = r.AllocatedSize();
        CHECK(full >= 4u << 20);
        // g used at frame 5 by the open group of queue 0 (generation 3: its 4th submit)
        CHECK(!r.Touch(g, 5, 0, 3)); // resident: nothing to put back
        CHECK(!r.Touch(h, 5, 0, 3));
        // frame 10: g idle 5 frames < N: not a candidate; t, pinned, bi idle 10 (added at 0): t is (Texture class)
        CHECK(trim(10, 7) == 1);
        CHECK(r.ResidentFor(t, 7) && !r.ResidentFor(t, 8) && !r.Trimmed(t));
        r.Retire(7);
        CHECK(r.Trimmed(t) && !r.Contains(t) && !r.Contains(tv) && r.Count() == 5);
        r.Commit();
        CHECK(r.AllocatedSize() < full);
        // frame 15: g idle 10 frames, but the group that used it (submit 4 of queue 0) is not submitted yet
        CHECK(trim(15, 9) == 0 || nogen);
        CHECK(r.Contains(g) && r.PendingCount() == (nogen ? 2u : 0u));
        if (!nogen) {
            gen[0] = 4; // submitted (with seq <= 12)
            CHECK(trim(15, 12) == 2); // g and h
            // h is used again before seq 12 completed: its trim is cancelled
            CHECK(!r.Touch(h, 15, 0, 4));
            r.Retire(12);
            CHECK(r.Trimmed(g) && !r.Contains(g) && !r.Trimmed(h) && r.Contains(h));
        }
        uint64_t at = 0;
        CHECK(r.TrimmedAt((__bridge const void*)g, &at) && at == 5); // idle since frame 5
        CHECK(!r.TrimmedAt((__bridge const void*)h, nullptr));
        // never: pinned (Pin) and Builtin (class mask), whatever their idle time
        CHECK(r.Contains(pinned) && r.Contains(bi) && !r.Trimmed(pinned) && !r.Trimmed(bi));
        // a use through a view puts its root texture back; the next Commit has the set full again
        CHECK(r.Touch(tv, 16, 0, 4));
        CHECK(r.Contains(t) && r.Contains(tv) && !r.Trimmed(t));
        CHECK(r.Touch(g, 16, 1, 0)); // g back, now used on queue 1 (its first submit)
        r.Commit();
        CHECK(r.AllocatedSize() == full);
        GnmResidency::TrimStats s = r.TrimInfo();
        CHECK(s.readds == 2 && s.trims == 2 && s.trimmed_now == 0 && s.trimmed_bytes == 0);
        // queue 1's open group used g: no trim while it is open, even when queue 0 moved on
        gen[0] = 9;
        CHECK(trim(40, 20) == 2 || nogen); // t and h (idle since 16 and 15); g waits for queue 1
        r.Retire(20);
        CHECK((!r.Trimmed(g) && r.Contains(g)) || nogen);
        gen[1] = 1;
        CHECK(trim(41, 21) == 1 || nogen);
        r.Retire(21);
        CHECK(r.Trimmed(g) && r.Trimmed(t) && r.Trimmed(h));
        s = r.TrimInfo();
        CHECK(s.trimmed_now == 3 && s.trimmed_bytes > 0);
        // Add of a trimmed allocation (the renderer makes it resident again): back in its set
        r.Add(h, GnmResidencyClass::Guest);
        CHECK(r.Contains(h) && !r.Trimmed(h));
        // a release of a trimmed allocation: erased once its seq completed, never added back
        const size_t n0 = r.Count();
        r.Remove(g, 30);
        r.Retire(30);
        CHECK(r.Count() == n0 - 1 && !r.Contains(g) && !r.Trimmed(g));
        CHECK(!r.Touch(g, 50, 0, 9)); // unknown now: ignored
        // a use never cancels a release: h released after seq 31, then used (a caller bug the check reports)
        r.Remove(h, 31);
        r.Touch(h, 51, 0, 9);
        CHECK(r.ResidentFor(h, 31) && !r.ResidentFor(h, 32));
        r.Retire(31);
        CHECK(!r.Contains(h) && r.Count() == n0 - 2);
        // a trim scheduled for a released one does not resurrect it; trims off (mask 0): nothing trimmed
        r.SetTrimClasses(0);
        r.Touch(t, 60, 0, 9);
        CHECK(trim(1000, 40) == 0 && r.Contains(t));
        s = r.TrimInfo();
        CHECK(s.trimmed_now == 0);
    }
    if (fails) {
        fprintf(stderr, "restrim_unit: %d failed\n", fails);
        return 1;
    }
    printf("restrim_unit: ok\n");
    return 0;
}
