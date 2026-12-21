// Host test of the presenter's window downscale (pkg/runtime/modules/libSceVideoOut/ps4_present_downscale.h):
// the size fit, the shader on an offscreen texture against the CPU reference, an exact 2x box case, and
// aliasing energy of a one-pixel pattern at 2.1x against the bilinear minification it replaces.
// Needs a Metal device. Build and run: tools/present_downscale_unit.sh.
#import <Metal/Metal.h>
#include <assert.h>
#include <stdio.h>
#include "ps4_present_downscale.h"

static id<MTLDevice> dev;
static id<MTLCommandQueue> q;

// Runs ds_fs: src (w x h, gray planes as BGRA8) -> ow x oh; returns the red channel (0..255).
static void Run(const uint8_t *g, unsigned w, unsigned h, unsigned ow, unsigned oh, uint8_t *out) {
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:@PS4_DOWNSCALE_MSL options:nil error:&err];
    assert(lib);
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"ds_vs"];
    d.fragmentFunction = [lib newFunctionWithName:@"ds_fs"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:d error:&err];
    assert(pso);
    uint8_t *px = malloc((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = g[i], px[i * 4 + 3] = 255;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
    id<MTLTexture> src = [dev newTextureWithDescriptor:td];
    [src replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:px bytesPerRow:w * 4];
    free(px);
    td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:ow height:oh mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModeShared;
    id<MTLTexture> dst = [dev newTextureWithDescriptor:td];
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = dst;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:pso];
    const float prm[4] = {0, 0, 1.0f, 0}, dsp[4] = {(float)w / ow, (float)h / oh, 0, 0};
    [enc setFragmentBytes:prm length:sizeof prm atIndex:0];
    [enc setFragmentBytes:dsp length:sizeof dsp atIndex:1];
    [enc setFragmentTexture:src atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    uint8_t *o4 = malloc((size_t)ow * oh * 4);
    [dst getBytes:o4 bytesPerRow:ow * 4 fromRegion:MTLRegionMake2D(0, 0, ow, oh) mipmapLevel:0];
    for (size_t i = 0; i < (size_t)ow * oh; i++) out[i] = o4[i * 4 + 2];
    free(o4);
}

// 2 x 2 bilinear minification at pixel centres (what CoreAnimation's linear filter does), 0..255.
static float Bilinear(const uint8_t *g, unsigned w, unsigned h, unsigned ow, unsigned oh, unsigned x, unsigned y) {
    const float fx = (x + 0.5f) * w / ow - 0.5f, fy = (y + 0.5f) * h / oh - 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    const float ax = fx - x0, ay = fy - y0;
    #define P(X, Y) ((float)g[(size_t)MIN(MAX(Y, 0), (int)h - 1) * w + MIN(MAX(X, 0), (int)w - 1)])
    return (P(x0, y0) * (1 - ax) + P(x0 + 1, y0) * ax) * (1 - ay) + (P(x0, y0 + 1) * (1 - ax) + P(x0 + 1, y0 + 1) * ax) * ay;
}

static double StdDev(const float *v, size_t n, double *mean) {
    double s = 0, s2 = 0;
    for (size_t i = 0; i < n; i++) s += v[i], s2 += (double)v[i] * v[i];
    *mean = s / n;
    return sqrt(s2 / n - *mean * *mean);
}

int main(void) {
    @autoreleasepool {
        // fit
        unsigned ow, oh;
        assert(!ps4_downscale_fit(1920, 1080, 1920, 1080, &ow, &oh));
        assert(!ps4_downscale_fit(1920, 1080, 3840, 2160, &ow, &oh)); // bigger window: not ours
        assert(ps4_downscale_fit(1920, 1080, 906, 508, &ow, &oh));
        assert(ow <= 906 && oh <= 508 && (ow == 906 || oh == 508));
        assert(ps4_downscale_fit(1920, 1080, 1920, 600, &ow, &oh) && oh == 600 && ow == 1067); // height-limited
        assert(ps4_downscale_fit(1920, 1080, 960, 2000, &ow, &oh) && ow == 960 && oh == 540); // width-limited
        assert(!ps4_downscale_fit(0, 1080, 10, 10, &ow, &oh));
        assert(ps4_downscale_mode(NULL) == PS4_DS_AREA && ps4_downscale_mode("area") == PS4_DS_AREA);
        assert(ps4_downscale_mode("bilinear") == PS4_DS_BILINEAR);
        printf("[+] fit and mode parsing\n");

        dev = MTLCreateSystemDefaultDevice();
        if (!dev) {
            printf("[downscale] no Metal device: GPU parts skipped\n");
            return 0;
        }
        q = [dev newCommandQueue];

        // exact 2x box: blocks (0, 64 / 128, 192) -> 96, plus a flat run
        {
            enum { W = 64, H = 32 };
            uint8_t g[W * H], o[(W / 2) * (H / 2)];
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) g[y * W + x] = (uint8_t)(((x & 1) + 2 * (y & 1)) * 64 + ((x / 2) % 2) * 0);
            Run(g, W, H, W / 2, H / 2, o);
            for (size_t i = 0; i < sizeof o; i++) assert(o[i] == 96);
            for (int i = 0; i < W * H; i++) g[i] = (uint8_t)(i % 5 == 0 ? 200 : 40);
            Run(g, W, H, W / 2, H / 2, o);
            for (int y = 0; y < H / 2; y++)
                for (int x = 0; x < W / 2; x++) {
                    const int s = g[2 * y * W + 2 * x] + g[2 * y * W + 2 * x + 1] + g[(2 * y + 1) * W + 2 * x] + g[(2 * y + 1) * W + 2 * x + 1];
                    assert(abs((int)o[y * (W / 2) + x] - (s + 2) / 4) <= 1);
                }
            printf("[+] exact 2x box (block mean 96, and a mixed pattern within 1 LSB)\n");
        }

        // 2.1x of a one-pixel checker and of one-pixel lines: shader == CPU reference, aliasing far below bilinear
        {
            const unsigned W = 210, H = 210, OW = 100, OH = 100;
            for (int pat = 0; pat < 2; pat++) {
                uint8_t *g = malloc(W * H), *o = malloc(OW * OH);
                float *fp = malloc(sizeof(float) * W * H), *fa = malloc(sizeof(float) * OW * OH), *fb = malloc(sizeof(float) * OW * OH);
                for (unsigned y = 0; y < H; y++)
                    for (unsigned x = 0; x < W; x++) g[y * W + x] = (pat ? (x & 1) : ((x ^ y) & 1)) ? 255 : 0;
                for (size_t i = 0; i < (size_t)W * H; i++) fp[i] = g[i] / 255.0f;
                Run(g, W, H, OW, OH, o);
                int worst = 0;
                for (unsigned y = 0; y < OH; y++)
                    for (unsigned x = 0; x < OW; x++) {
                        const float ref = ps4_downscale_ref(fp, W, H, OW, OH, x, y) * 255.0f;
                        const int d = abs((int)o[y * OW + x] - (int)lroundf(ref));
                        if (d > worst) worst = d;
                        fa[y * OW + x] = o[y * OW + x];
                        fb[y * OW + x] = Bilinear(g, W, H, OW, OH, x, y);
                    }
                assert(worst <= 1); // shader == reference
                double ma, mb;
                const double sa = StdDev(fa, OW * OH, &ma), sb = StdDev(fb, OW * OH, &mb);
                printf("    pattern %s: area mean %.1f std %.2f | bilinear mean %.1f std %.2f | shader vs ref max %d\n",
                       pat ? "lines" : "checker", ma, sa, mb, sb, worst);
                assert(fabs(ma - 127.5) < 2.0);
                assert(sa < 0.25 * sb); // aliasing energy (variance) at most 1/16 of bilinear's
                free(g); free(o); free(fp); free(fa); free(fb);
            }
            printf("[+] 2.1x one-pixel patterns: shader == CPU reference, aliasing std < 1/4 of bilinear\n");
        }
        // GPU cost of the pass at the test window's size (1920x1080 -> 903x508), 20 passes in one command buffer
        {
            NSError *err = nil;
            id<MTLLibrary> lib = [dev newLibraryWithSource:@PS4_DOWNSCALE_MSL options:nil error:&err];
            MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
            d.vertexFunction = [lib newFunctionWithName:@"ds_vs"];
            d.fragmentFunction = [lib newFunctionWithName:@"ds_fs"];
            d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:d error:&err];
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:1920 height:1080 mipmapped:NO];
            id<MTLTexture> src = [dev newTextureWithDescriptor:td];
            td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:903 height:508 mipmapped:NO];
            td.usage = MTLTextureUsageRenderTarget;
            id<MTLTexture> dst = [dev newTextureWithDescriptor:td];
            double best = 1e9;
            for (int rep = 0; rep < 5; rep++) {
                id<MTLCommandBuffer> cb = [q commandBuffer];
                for (int k = 0; k < 20; k++) {
                    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                    rp.colorAttachments[0].texture = dst;
                    rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
                    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
                    [enc setRenderPipelineState:pso];
                    const float prm[4] = {0, 0, 1.0f, 0}, dsp[4] = {1920.0f / 903, 1080.0f / 508, 1, 0};
                    [enc setFragmentBytes:prm length:sizeof prm atIndex:0];
                    [enc setFragmentBytes:dsp length:sizeof dsp atIndex:1];
                    [enc setFragmentTexture:src atIndex:0];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                    [enc endEncoding];
                }
                [cb commit];
                [cb waitUntilCompleted];
                const double ms = (cb.GPUEndTime - cb.GPUStartTime) * 1000.0 / 20.0;
                if (ms < best) best = ms;
            }
            printf("[+] GPU cost of the pass 1920x1080 -> 903x508: %.3f ms\n", best);
            assert(best < 1.0);
        }
        printf("[present-downscale] all passed\n");
    }
    return 0;
}
