// SPDX-License-Identifier: GPL-2.0-or-later
// The persistent shader caches keep their bulk on disk: a translation cached in the session and by
// an earlier one comes back whole although the templates in memory carry no SPIR-V or MSL, and a
// stored Metal library still builds pipelines after its file was unlinked (it is mapped, not
// read). Run by TestMetalShaderStore (pkg/runtime): "write", then "read" in a new process.

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <string>

#include "gcn_recompiler.h"
#include "ps4_gnm_library_store.h"
#include "ps4_gnm_shader_cache.h"

extern "C" int ps4_current_game_key(char* key, size_t n) {
    snprintf(key, n, "TEST00001");
    return 1;
}

namespace {

int g_failed = 0;
void Check(bool ok, const char* what) {
    if (ok) return;
    fprintf(stderr, "FAIL: %s\n", what);
    g_failed = 1;
}

// s_mov vcc_hi, <footer offset>; v_mov v1, 0; buffer_store_dword v0 (user data s[0:3]); s_endpgm; footer
alignas(8) uint32_t g_code[16] = {0xBEEB03FFu, 2u, 0x7E020280u, 0xE0701000u, 0x80000001u, 0xBF810000u};
constexpr uint64_t kAddr = 0x10000;

bool ReadGuest(void*, uint64_t addr, void* out, uint64_t n) {
    if (addr < kAddr || addr + n > kAddr + sizeof(g_code)) return false;
    memcpy(out, (const uint8_t*)g_code + (addr - kAddr), n);
    return true;
}

gcn_shader* Translate(const gcn_runtime_info& rt, const uint32_t ud[16]) {
    gcn_compile_desc d{};
    d.hw_stage = GCN_HW_CS;
    d.sw_stage = GCN_SW_COMPUTE;
    d.code_addr = kAddr;
    memcpy(d.user_data, ud, 64);
    d.runtime = &rt;
    d.read_guest = ReadGuest;
    d.flags = GCN_COMPILE_EMIT_MSL;
    gcn_shader* sh = nullptr;
    char err[256] = {0};
    if (gcn_compile(&d, &sh, err, sizeof(err)) != GCN_OK) fprintf(stderr, "compile: %s\n", err);
    return sh;
}

gcn_runtime_info Setup(uint32_t ud[16]) {
    memcpy(&g_code[6], "OrbShdr\x01", 8);
    g_code[8] = 24u << 8;
    g_code[10] = 0x1234;
    gcn_runtime_info rt{};
    rt.hw_stage = GCN_HW_CS;
    rt.sw_stage = GCN_SW_COMPUTE;
    rt.num_allocated_vgprs = 4;
    rt.num_user_data = 4;
    rt.cs.workgroup_size[0] = rt.cs.workgroup_size[1] = rt.cs.workgroup_size[2] = 1;
    const uint32_t u[16] = {0x600000, 0, 4096, 4 | (5 << 3) | (6 << 6) | (7 << 9) | (4 << 12) | (4 << 15)};
    memcpy(ud, u, 64);
    gcn_profile profile;
    gcn_profile_default_metal(&profile);
    gcn_msl_options msl;
    gcn_msl_options_default(&msl);
    ps4gnm_shader_cache::Start(profile, msl);
    return rt;
}

void LoseWrite() {
    uint32_t ud[16];
    gcn_runtime_info rt = Setup(ud);
    ps4gnm_shader_cache::Key key;
    ps4gnm_shader_cache::MakeKey(GCN_HW_CS, GCN_SW_COMPUTE, rt, kAddr, ReadGuest, nullptr, &key);
    gcn_shader* fresh = Translate(rt, ud);
    setenv("PS4_GNM_GCN_WRITE_DELAY_MS", "3000", 1);
    ps4gnm_shader_cache::Store(key, fresh);
}

void ReadLost() {
    uint32_t ud[16];
    gcn_runtime_info rt = Setup(ud);
    ps4gnm_shader_cache::Key key;
    ps4gnm_shader_cache::MakeKey(GCN_HW_CS, GCN_SW_COMPUTE, rt, kAddr, ReadGuest, nullptr, &key);
    usleep(300000); // the startup loader
    Check(!ps4gnm_shader_cache::HasKeyEntries(key),
          "smcache: a process that ended with the write queued leaves no entry (what Flush at quit prevents)");
}

void TestTranslations(bool write) {
    memcpy(&g_code[6], "OrbShdr\x01", 8);
    g_code[8] = 24u << 8; // program length in bytes
    g_code[10] = 0x1234;  // program hash
    gcn_runtime_info rt{};
    rt.hw_stage = GCN_HW_CS;
    rt.sw_stage = GCN_SW_COMPUTE;
    rt.num_allocated_vgprs = 4;
    rt.num_user_data = 4;
    rt.cs.workgroup_size[0] = rt.cs.workgroup_size[1] = rt.cs.workgroup_size[2] = 1;
    const uint32_t ud[16] = {0x600000, 0, 4096, 4 | (5 << 3) | (6 << 6) | (7 << 9) | (4 << 12) | (4 << 15)};
    gcn_profile profile;
    gcn_profile_default_metal(&profile);
    gcn_msl_options msl;
    gcn_msl_options_default(&msl);
    ps4gnm_shader_cache::Start(profile, msl);
    Check(ps4gnm_shader_cache::Enabled(), "translation cache opened");
    ps4gnm_shader_cache::Key key;
    Check(ps4gnm_shader_cache::MakeKey(GCN_HW_CS, GCN_SW_COMPUTE, rt, kAddr, ReadGuest, nullptr, &key), "key");
    gcn_shader* fresh = Translate(rt, ud);
    Check(fresh && gcn_shader_msl(fresh), "translated");
    if (g_failed) return;
    if (write) {
        Check(!ps4gnm_shader_cache::Lookup(key, kAddr, ud, ReadGuest, nullptr), "nothing cached yet");
        Check(!ps4gnm_shader_cache::HasKeyEntries(key), "no entries for a program that was never stored (the preparation translates it again)");
        // smcache: the file is written on the writer queue; Flush waits for it (the quit path and the preparation's
        // marker call it). The delay keeps the write pending long enough to see it.
        setenv("PS4_GNM_GCN_WRITE_DELAY_MS", "150", 1);
        ps4gnm_shader_cache::Store(key, fresh);
        unsetenv("PS4_GNM_GCN_WRITE_DELAY_MS");
        Check(ps4gnm_shader_cache::Queued() == 1, "smcache: the stored file is queued, not written yet");
        Check(ps4gnm_shader_cache::Flush(10), "smcache: Flush returns once the file is written");
        Check(ps4gnm_shader_cache::Queued() == 0, "smcache: nothing queued after Flush");
        Check(ps4gnm_shader_cache::Flush(0.0), "smcache: Flush of an empty queue is true at once");
    }
    // a later session's first lookup loads its bucket itself (the startup loader may not have
    // reached it): a hit at once, not a miss that translates the program live
    if (!write) {
        Check(ps4gnm_shader_cache::HasKeyEntries(key), "a later session knows the stored program before any lookup");
        gcn_shader* first = ps4gnm_shader_cache::Lookup(key, kAddr, ud, ReadGuest, nullptr);
        Check(first != nullptr, "the first lookup of a later session hits (it loads its bucket)");
        if (first) gcn_shader_destroy(first);
    }
    // the file is written, or read at startup, in the background
    gcn_shader* hit = nullptr;
    for (int i = 0; i < 500 && !hit; ++i) {
        hit = ps4gnm_shader_cache::Lookup(key, kAddr, ud, ReadGuest, nullptr);
        if (!hit) usleep(10000);
    }
    Check(ps4gnm_shader_cache::HasKeyEntries(key), "entries exist for the stored program");
    Check(hit != nullptr, write ? "hit in the session that stored it" : "hit in a later session");
    if (!hit) return;
    std::string why;
    Check(ps4gnm_shader_cache::SameTranslation(hit, fresh, &why), why.c_str());
    size_t words = 0;
    gcn_shader_spirv(hit, &words);
    Check(words != 0, "the hit has its SPIR-V");
    gcn_shader_release_code(hit, 0);
    gcn_shader_spirv(hit, &words);
    Check(words == 0 && gcn_shader_msl(hit), "SPIR-V released, MSL kept");
    gcn_shader_release_code(hit, 1);
    Check(!gcn_shader_msl(hit), "MSL released");
    Check(gcn_shader_is_compatible(hit, ud, &rt, ReadGuest, nullptr), "still comparable with a draw");
}

void TestLibraries(id<MTLDevice> dev, const std::string& dir, bool write) {
    const char* src = "#include <metal_stdlib>\nusing namespace metal;\n"
                      "kernel void main0(device uint* o [[buffer(0)]]) { o[0] = 4711; }\n";
    MTLCompileOptions* opt = [MTLCompileOptions new];
    const ps4gnm_lib_store::Key k = ps4gnm_lib_store::MakeKey(src, strlen(src));
    Check(ps4gnm_lib_store::Open(dev, dir, opt, 64u << 20), "library store opened");
    NSError* e = nil;
    if (write) {
        MTLComputePipelineDescriptor* d = [MTLComputePipelineDescriptor new];
        d.computeFunction = [[dev newLibraryWithSource:@(src) options:opt error:&e] newFunctionWithName:@"main0"];
        ps4gnm_lib_store::StoreCompute(k, d);
        Check(ps4gnm_lib_store::Flush(30) && ps4gnm_lib_store::Has(k), "library stored");
        return;
    }
    id<MTLFunction> fn = ps4gnm_lib_store::Load(k, ps4gnm_lib_store::kKernel, nullptr);
    Check(fn != nil, "library loaded");
    const std::string path = ps4gnm_lib_store::Dir() + "/" + ps4gnm_lib_store::FileName(k);
    Check(unlink(path.c_str()) == 0, "entry unlinked");
    id<MTLComputePipelineState> pso = fn ? [dev newComputePipelineStateWithFunction:fn error:&e] : nil;
    Check(pso != nil, "pipeline from the mapped library");
    if (!pso) return;
    id<MTLBuffer> out = [dev newBufferWithLength:16 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    [enc setComputePipelineState:pso];
    [enc setBuffer:out offset:0 atIndex:0];
    [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    Check(*(const uint32_t*)out.contents == 4711, "its result");

    // A damaged entry is refused and deleted.
    FILE* f = fopen(path.c_str(), "wb");
    fputs("damaged", f);
    fclose(f);
    Check(ps4gnm_lib_store::Load(k, ps4gnm_lib_store::kKernel, nullptr) == nil, "damaged entry refused");
    Check(access(path.c_str(), F_OK) != 0, "damaged entry deleted");
}

// The mesh tessellator's mesh functions are stored as the other stages are (StoreMesh, stage kMesh): archived
// in a mesh render pipeline with an object function, loaded by a later process, and a pipeline of that process
// (with its own object and fragment functions) draws with it.
const char* kMeshSrc = "#include <metal_stdlib>\nusing namespace metal;\n"
                       "struct Payload { float x; };\n"
                       "struct V { float4 p [[position]]; };\n"
                       "using M = mesh<V, void, 3, 1, topology::triangle>;\n"
                       "[[mesh]] void main0(M m, const object_data Payload& pl [[payload]], uint t [[thread_index_in_threadgroup]]) {\n"
                       "  if (t == 0) { m.set_primitive_count(1); m.set_index(0, 0); m.set_index(1, 1); m.set_index(2, 2); }\n"
                       "  if (t < 3) { V v; v.p = float4(t == 1 ? 3.0 : -1.0, t == 2 ? 3.0 : -1.0, 0.0, pl.x); m.set_vertex(t, v); }\n"
                       "}\n";
const char* kObjFragSrc = "#include <metal_stdlib>\nusing namespace metal;\n"
                          "struct Payload { float x; };\n"
                          "[[object]] void obj(object_data Payload& pl [[payload]], mesh_grid_properties g, uint t [[thread_index_in_threadgroup]]) {\n"
                          "  if (t == 0) { pl.x = 1.0; g.set_threadgroups_per_grid(uint3(1, 1, 1)); }\n"
                          "}\n"
                          "fragment float4 frag() { return float4(0.25, 0.5, 0.75, 1.0); }\n";

void TestMeshLibraries(id<MTLDevice> dev, bool write) {
    if (![dev supportsFamily:MTLGPUFamilyMetal3]) {
        printf("  mesh store: SKIP (no mesh shaders)\n");
        return;
    }
    MTLCompileOptions* opt = [MTLCompileOptions new];
    NSError* e = nil;
    id<MTLLibrary> of = [dev newLibraryWithSource:@(kObjFragSrc) options:opt error:&e];
    Check(of != nil, "object/fragment library");
    if (!of) return;
    const ps4gnm_lib_store::Key k = ps4gnm_lib_store::MakeKey(kMeshSrc, strlen(kMeshSrc));
    MTLMeshRenderPipelineDescriptor* d = [MTLMeshRenderPipelineDescriptor new];
    d.objectFunction = [of newFunctionWithName:@"obj"];
    d.payloadMemoryLength = 16;
    d.maxTotalThreadsPerObjectThreadgroup = 1;
    d.maxTotalThreadsPerMeshThreadgroup = 32;
    if (write) {
        id<MTLLibrary> ml = [dev newLibraryWithSource:@(kMeshSrc) options:opt error:&e];
        d.meshFunction = [ml newFunctionWithName:@"main0"];
        d.rasterizationEnabled = NO; // as the renderer's prepare archives them (no fragment, no attachment)
        Check(d.meshFunction != nil, "mesh function compiled");
        ps4gnm_lib_store::StoreMesh(k, d);
        Check(ps4gnm_lib_store::Flush(30) && ps4gnm_lib_store::Has(k), "mesh function stored");
        ps4gnm_lib_store::Key full;
        uint32_t stage = 0;
        Check(ps4gnm_lib_store::Peek(k, &full, &stage) && stage == ps4gnm_lib_store::kMesh, "entry of the mesh stage");
        return;
    }
    Check(ps4gnm_lib_store::Load(k, ps4gnm_lib_store::kVertex, nullptr) == nil, "not served as another stage");
    // (that refusal deleted the entry: write it again for the real load)
    id<MTLLibrary> ml = [dev newLibraryWithSource:@(kMeshSrc) options:opt error:&e];
    d.meshFunction = [ml newFunctionWithName:@"main0"];
    d.rasterizationEnabled = NO;
    ps4gnm_lib_store::StoreMesh(k, d);
    ps4gnm_lib_store::Flush(30);
    id<MTLFunction> fn = ps4gnm_lib_store::Load(k, ps4gnm_lib_store::kMesh, nullptr);
    Check(fn != nil && fn.functionType == MTLFunctionTypeMesh, "mesh function loaded");
    if (!fn) return;
    d.meshFunction = fn;
    d.rasterizationEnabled = YES;
    d.fragmentFunction = [of newFunctionWithName:@"frag"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithMeshDescriptor:d options:MTLPipelineOptionNone
                                                                         reflection:nil error:&e];
    Check(pso != nil, "mesh pipeline from the stored function");
    if (!pso) return;
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4
                                                                                height:4 mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModeShared;
    id<MTLTexture> rt = [dev newTextureWithDescriptor:td];
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor new];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:pso];
    [enc drawMeshThreadgroups:MTLSizeMake(1, 1, 1) threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1)
        threadsPerMeshThreadgroup:MTLSizeMake(32, 1, 1)];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    uint8_t px[4] = {0, 0, 0, 0};
    [rt getBytes:px bytesPerRow:16 fromRegion:MTLRegionMake2D(1, 1, 1, 1) mipmapLevel:0];
    Check(px[0] == 64 && px[1] == 128 && px[2] == 191 && px[3] == 255, "it draws (the triangle covers the target)");
}

} // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        if (argc != 3) return 2;
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) return 77;
        setenv("PS4RECOMP_CACHE_DIR", argv[2], 1);
        const bool write = strcmp(argv[1], "write") == 0;
        if (strcmp(argv[1], "lose") == 0) { // smcache: the process ends with the write still queued (no Flush)
            LoseWrite();
            _exit(0);
        }
        if (strcmp(argv[1], "readlost") == 0) { // the next session finds no entry for that program
            ReadLost();
            return g_failed;
        }
        TestTranslations(write);
        TestLibraries(dev, argv[2], write);
        TestMeshLibraries(dev, write);
        return g_failed;
    }
}
