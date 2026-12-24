// Host test of GnmResidency (ps4_gnm_residency.h) with real Metal residency sets and synthetic textures:
// held / removal due / retired, views count through their root texture, the later of two removals wins, an Add
// cancels a waiting removal, and the PS4_GNM_RESIDENCY_CHECK bookkeeping (TrackRemoved / WasRemoved) that names
// a resource used after its set let it go. Needs a GPU (exit 77 without one); nothing is drawn.
#include "ps4_gnm_residency.h"
#import <Metal/Metal.h>
#include <stdio.h>
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
using namespace ps4gnm;

static id<MTLTexture> Tex(id<MTLDevice> dev) {
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:64 height:64 mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
    td.storageMode = MTLStorageModePrivate;
    return [dev newTextureWithDescriptor:td];
}

int main(int argc, char** argv) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev || ![dev respondsToSelector:@selector(newResidencySetWithDescriptor:error:)]) {
            fprintf(stderr, "no Metal device with residency sets\n");
            return 77;
        }
        const bool track = !(argc > 1 && !strcmp(argv[1], "--no-track")); // a mutation: the bookkeeping off
        GnmResidency r;
        std::string why;
        CHECK(r.Init(dev, &why));
        r.TrackRemoved(track);
        id<MTLTexture> a = Tex(dev), b = Tex(dev);
        id<MTLTexture> av = [a newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB];
        id<MTLTexture> avv = [av newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm];
        CHECK(!r.Contains(a) && !r.Contains(av));
        CHECK(!r.WasRemoved((__bridge const void*)a, nullptr)); // never in a set
        r.Add(a, GnmResidencyClass::Texture);
        r.Add(b, GnmResidencyClass::Texture);
        CHECK(r.ResidentFor(a, 100) && r.ResidentFor(av, 100) && r.ResidentFor(avv, 100)); // views: through the root
        CHECK((__bridge void*)GnmResidency::Base(avv) == (__bridge void*)a && GnmResidency::Base(a) == nil);
        // removal after seq 10: resident for seq 10, not for 11 (it may retire while 11 runs)
        r.Remove(a, 10);
        CHECK(r.ResidentFor(a, 10) && !r.ResidentFor(a, 11) && !r.ResidentFor(av, 11) && r.Contains(a));
        r.Retire(9);
        CHECK(r.Contains(a));
        r.Retire(10);
        CHECK(!r.Contains(a) && !r.Contains(avv));
        GnmResidency::RemovedInfo ri;
        CHECK(r.WasRemoved((__bridge const void*)a, &ri) && ri.after_seq == 10 && ri.completed_seq == 10);
        CHECK(!r.WasRemoved((__bridge const void*)b, nullptr));
        // made resident again: no longer reported as removed
        r.Add(a, GnmResidencyClass::Texture);
        CHECK(r.ResidentFor(av, 50) && !r.WasRemoved((__bridge const void*)a, nullptr));
        // the later of two removals wins; an Add cancels a waiting removal
        r.Remove(b, 20);
        r.Remove(b, 15);
        r.Retire(15);
        CHECK(r.Contains(b) && r.ResidentFor(b, 20) && !r.ResidentFor(b, 21));
        r.Add(b, GnmResidencyClass::Texture);
        r.Retire(30);
        CHECK(r.Contains(b) && r.ResidentFor(b, 1000) && !r.WasRemoved((__bridge const void*)b, nullptr));
        CHECK(r.Count() == 2 && r.PendingCount() == 0);
        r.TrackRemoved(false);
        r.Remove(a, 40);
        r.Retire(40);
        CHECK(!r.Contains(a) && !r.WasRemoved((__bridge const void*)a, nullptr)); // off: nothing kept
    }
    if (fails) {
        fprintf(stderr, "residency_unit: %d failed\n", fails);
        return 1;
    }
    printf("residency_unit: ok\n");
    return 0;
}
