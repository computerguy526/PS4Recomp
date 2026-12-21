// SPDX-License-Identifier: GPL-2.0-or-later
// Metal fact behind the NaN-coordinate guard: a texture sample whose coordinate is NaN
// reads the LAST texel/slice under clamp-to-edge on Apple GPUs; GCN hardware converts a NaN coordinate to 0 (first
// slice). A guest shader that computes slice = k * log2(a * depth + b) with a * depth + b < 0 (a froxel fog volume
// that starts some distance from the camera) therefore gets the far end of the volume for near pixels here: a
// camera-locked step where a * depth + b changes sign. With the bit-pattern guard (the form EmitFPIsNan32 emits,
// safe under fast math) the sample reads slice 0. Exit 1 when either fact does not hold on this machine.
#import <Metal/Metal.h>
#include <cstdio>
#include <cstring>
static NSString* src = @R"(
#include <metal_stdlib>
using namespace metal;
struct V { float4 pos [[position]]; };
vertex V vs(uint vid [[vertex_id]]) { V o; o.pos = float4(float((vid << 1) & 2) * 2.0 - 1.0, float(vid & 2) * 2.0 - 1.0, 0.0, 1.0); return o; }
struct P { float mode; float a; float b; float k; };
fragment float4 fs(V in [[stage_in]], constant P& p [[buffer(0)]], texture3d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {
    float z = p.k * log2(p.a * 15.0 + p.b);           // the game's expression: 0.5 * log2(0.1219 * depth - 1.9387)
    if (p.mode == 1.0) { uint u = as_type<uint>(z); z = (((u & 0x7f800000u) == 0x7f800000u) && ((u & 0x7fffffu) != 0u)) ? 0.0 : z; }
    return t.sample(s, float3(0.5, 0.5, z), level(0.0));
}
)";
int main() {
    id<MTLDevice> d = MTLCreateSystemDefaultDevice();
    NSError* e = nil;
    id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&e];
    if (!lib) { printf("compile: %s\n", e.description.UTF8String); return 1; }
    MTLTextureDescriptor* td = [MTLTextureDescriptor new];
    td.textureType = MTLTextureType3D; td.pixelFormat = MTLPixelFormatRGBA16Float; td.width = 4; td.height = 4; td.depth = 64;
    id<MTLTexture> t = [d newTextureWithDescriptor:td];
    for (int z = 0; z < 64; ++z) { __fp16 px[4 * 16]; for (int i = 0; i < 16; ++i) { px[4*i] = (__fp16)z; px[4*i+1] = px[4*i+2] = 0; px[4*i+3] = 1; }
        [t replaceRegion:MTLRegionMake3D(0,0,z,4,4,1) mipmapLevel:0 slice:0 withBytes:px bytesPerRow:32 bytesPerImage:128]; }
    MTLSamplerDescriptor* sd = [MTLSamplerDescriptor new];
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear; sd.sAddressMode = sd.tAddressMode = sd.rAddressMode = MTLSamplerAddressModeClampToEdge;
    id<MTLSamplerState> s = [d newSamplerStateWithDescriptor:sd];
    MTLTextureDescriptor* od = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float width:4 height:4 mipmapped:NO];
    od.usage = MTLTextureUsageRenderTarget; od.storageMode = MTLStorageModeShared;
    id<MTLTexture> o = [d newTextureWithDescriptor:od];
    MTLRenderPipelineDescriptor* pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:@"vs"]; pd.fragmentFunction = [lib newFunctionWithName:@"fs"]; pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
    id<MTLRenderPipelineState> ps = [d newRenderPipelineStateWithDescriptor:pd error:&e];
    id<MTLCommandQueue> q = [d newCommandQueue];
    struct { const char* name; float p[4]; } cases[] = {
        {"NaN coordinate (b=-1.9387, depth 15: log2 of -0.11), raw", {0, 0.121937f, -1.93868f, 0.5f}},
        {"same with the NaN->0 guard", {1, 0.121937f, -1.93868f, 0.5f}},
        {"-inf coordinate (log2 of 0), raw", {0, 0.f, 0.f, 0.5f}},
        {"in range z=0.5 (log2 of 2), raw", {0, 0.f, 2.f, 0.5f}},
    };
    printf("device %s\n", d.name.UTF8String);
    float got[4] = {}; int n = 0;
    for (auto& c : cases) {
        MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor new];
        rp.colorAttachments[0].texture = o; rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
        [en setRenderPipelineState:ps]; [en setFragmentBytes:c.p length:16 atIndex:0]; [en setFragmentTexture:t atIndex:0]; [en setFragmentSamplerState:s atIndex:0];
        [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [en endEncoding]; [cb commit]; [cb waitUntilCompleted];
        float px[4]; [o getBytes:px bytesPerRow:64 fromRegion:MTLRegionMake2D(1,1,1,1) mipmapLevel:0];
        printf("%-62s -> slice value %.2f (of 0..63)\n", c.name, px[0]);
        got[n++] = px[0];
    }
    const bool ok = got[1] == 0.f && got[2] == 0.f && got[3] > 31.f && got[3] < 32.f;
    printf("raw NaN coordinate reads slice %.2f (GCN: 0); guard reads %.2f: %s\n", got[0], got[1], ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
