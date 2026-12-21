// the copy sequence PackedArrayFor (ps4_gnm_draw.mm) encodes, on synthetic data:
// RGBA32Uint 2D-array level targets (one texel per BC6H block) -> per slice to a buffer -> BC6H cube array level/slice.
// The result must equal the same blocks uploaded straight into a BC6H cube array (slice = cube * 6 + face, level sizes
// down to one block).
#import <Metal/Metal.h>
#include <cstdio>
#include <cstring>
#include <vector>
static int g_fail = 0;
int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { printf("packed_array_metal: SKIP (no Metal device)\n"); return 0; }
        const uint32_t W = 8, H = 8, cubes = 2, slices = cubes * 6, levels = 2;
        id<MTLCommandQueue> q = [dev newCommandQueue];
        auto bc = [&](MTLStorageMode sm) {
            MTLTextureDescriptor* td = [MTLTextureDescriptor new];
            td.textureType = MTLTextureTypeCubeArray;
            td.pixelFormat = MTLPixelFormatBC6H_RGBUfloat;
            td.width = W; td.height = H; td.mipmapLevelCount = levels; td.arrayLength = cubes;
            td.storageMode = sm;
            return [dev newTextureWithDescriptor:td];
        };
        id<MTLTexture> ref = bc(MTLStorageModeShared), out = bc(MTLStorageModePrivate);
        if (!ref || !out) { printf("packed_array_metal: SKIP (no BC6H cube arrays)\n"); return 0; }
        // synthetic blocks: byte pattern from (level, slice, block, byte)
        std::vector<std::vector<uint8_t>> blocks(levels);
        id<MTLTexture> tgt[2];
        uint64_t total = 0;
        for (uint32_t m = 0; m < levels; ++m) {
            const uint32_t bw = std::max(1u, (W >> m) / 4), bh = std::max(1u, (H >> m) / 4);
            blocks[m].resize((size_t)bw * bh * 16 * slices);
            for (size_t i = 0; i < blocks[m].size(); ++i) blocks[m][i] = (uint8_t)(i * 131 + m * 17 + (i >> 4) * 7);
            MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Uint width:bw height:bh mipmapped:NO];
            td.textureType = MTLTextureType2DArray; td.arrayLength = slices; td.storageMode = MTLStorageModeShared;
            tgt[m] = [dev newTextureWithDescriptor:td];
            const size_t row = bw * 16, layer = row * bh;
            for (uint32_t s = 0; s < slices; ++s) {
                [tgt[m] replaceRegion:MTLRegionMake2D(0, 0, bw, bh) mipmapLevel:0 slice:s withBytes:blocks[m].data() + layer * s
                          bytesPerRow:row bytesPerImage:layer];
                [ref replaceRegion:MTLRegionMake2D(0, 0, std::max(1u, W >> m), std::max(1u, H >> m)) mipmapLevel:m slice:s
                         withBytes:blocks[m].data() + layer * s bytesPerRow:row bytesPerImage:layer];
            }
            total += layer * slices;
        }
        id<MTLBuffer> staging = [dev newBufferWithLength:total options:MTLResourceStorageModePrivate];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
        uint64_t off = 0;
        for (uint32_t m = 0; m < levels; ++m) { // as PackedArrayFor: CopyTextureToBuffer + CopyBufferToTexture per slice
            const uint32_t w = std::max(1u, W >> m), h = std::max(1u, H >> m), bw = (w + 3) / 4, bh = (h + 3) / 4;
            const uint64_t row = bw * 16, layer = row * bh;
            for (uint32_t s = 0; s < slices; ++s) {
                [bl copyFromTexture:tgt[m] sourceSlice:s sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(bw, bh, 1)
                           toBuffer:staging destinationOffset:off + layer * s destinationBytesPerRow:row destinationBytesPerImage:layer];
                [bl copyFromBuffer:staging sourceOffset:off + layer * s sourceBytesPerRow:row sourceBytesPerImage:layer
                        sourceSize:MTLSizeMake(w, h, 1) toTexture:out destinationSlice:s destinationLevel:m destinationOrigin:MTLOriginMake(0, 0, 0)];
            }
            off += layer * slices;
        }
        // read both back
        id<MTLBuffer> ra = [dev newBufferWithLength:total options:MTLResourceStorageModeShared];
        id<MTLBuffer> rb = [dev newBufferWithLength:total options:MTLResourceStorageModeShared];
        off = 0;
        for (uint32_t m = 0; m < levels; ++m) {
            const uint32_t w = std::max(1u, W >> m), h = std::max(1u, H >> m), bw = (w + 3) / 4, bh = (h + 3) / 4;
            const uint64_t row = bw * 16, layer = row * bh;
            for (uint32_t s = 0; s < slices; ++s) {
                [bl copyFromTexture:out sourceSlice:s sourceLevel:m sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                           toBuffer:ra destinationOffset:off + layer * s destinationBytesPerRow:row destinationBytesPerImage:layer];
                [bl copyFromTexture:ref sourceSlice:s sourceLevel:m sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                           toBuffer:rb destinationOffset:off + layer * s destinationBytesPerRow:row destinationBytesPerImage:layer];
            }
            off += layer * slices;
        }
        [bl endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) { fprintf(stderr, "FAIL: command buffer status %ld\n", (long)cb.status); ++g_fail; }
        if (memcmp(ra.contents, rb.contents, total) != 0) { fprintf(stderr, "FAIL: assembled cube array differs from the direct upload\n"); ++g_fail; }
        // and the direct upload holds the synthetic blocks (level 1 slice 11 = cube 1 face 5)
        const uint8_t* p = (const uint8_t*)rb.contents;
        const size_t l0 = blocks[0].size();
        if (memcmp(p + l0 + 11 * 16, blocks[1].data() + 11 * 16, 16) != 0) { fprintf(stderr, "FAIL: reference readback\n"); ++g_fail; }
    }
    if (g_fail) { fprintf(stderr, "packed_array_metal: %d failures\n", g_fail); return 1; }
    printf("packed_array_metal: OK\n");
    return 0;
}
