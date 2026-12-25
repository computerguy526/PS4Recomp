// SPDX-License-Identifier: GPL-2.0-or-later
//
// The mesh tessellator (ps4_gnm_tessellator.h, PS4_GNM_TESS=mesh) against the compute tessellator
// (which tessellator.mm checks against Metal 3's hardware tessellation): the same patches through
// both, with a domain shader in the pull form the recompiler emits (MakeMeshSource turns it into
// the mesh function). Required, per case (tri / quad x integer, pow2, fractional odd / even x both
// windings, factors 0 / 1 / odd / even / fractional / 64 / mixed / pseudo-random):
//  - the same triangles, bit for bit: every triangle's three domain points (u, v, w, patch) as the
//    mesh function emits them (MeshConfig::capture) against the compute tessellator's indices over
//    its points, compared as multisets with each triangle rotated to a canonical first corner (the
//    winding kept; the order of the triangles may differ);
//  - the same image (back faces culled for the case's front face, so a winding error shows);
//  - no dropped mesh threadgroup (the packing's vertex bound) and, after the object stage's patches
//    per threadgroup follow the feedback (PatchesPerObject), no dropped patch.
// A domain shader with large outputs (13 float4) runs with fewer points per mesh threadgroup.
// Where the GPU supports Metal 4, the mesh draw also runs through Metal4Backend (DrawMesh, the vertex
// stage's argument table shared with the object and mesh stages), as the renderer runs it there.
// --bench: GPU time of N tessellated draws per frame through Metal 3's hardware tessellation, the
// compute tessellator and the mesh tessellator (same domain shader, same factors).
// --ds FILE (repeatable): a real domain shader's pull MSL (gcn_test output): mesh function + mesh
// pipeline must build, and one draw over 64 patches must complete without GPU errors.
// --frame FILE: the draw instances of a frame captured with PS4_GNM_TESS_DUMP=FILE (real factors; the
// file is game-derived: local only) as mesh tessellated draws, frame after frame without waiting, as
// the renderer submits them: --frames M, --cbs C command buffers a frame, --inflight N (at most N
// command buffers with mesh draws on the GPU; 0: no bound), --max-v V, --groups G (the pipelines'
// declared maxTotalThreadgroupsPerMeshGrid, patches per object threadgroup lowered to fit; 0: undeclared),
// --ballast MB (other memory resident in the queue's residency set, as the game's). Prints every
// command buffer status and error, GPU ms, drops. Exit 0 when it ran (failures are data), 1 on setup.
// Bisect knobs of --frame (MESH_BENCH_*), --trivial (a minimal object + mesh pipeline, TRIV_*) and --scan
// (each draw alone) found the M1/M2 "Insufficient Memory" failures (ps4meshgroups, 12-25): the object stage's
// per-thread stores to the payload's tail (scratch[32] after entries[1024]). MeshConfig::payload_front puts
// that array first; the regression runs every case in both layouts.
// Exit 77: no Metal device.
#import <Metal/Metal.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <map>
#include <memory>
#include <mutex>
#include <tuple>

#include <dispatch/dispatch.h>
#include <unistd.h>

#include "ps4_gnm_backend_metal4.h"
#include "ps4_gnm_compile_options.h"
#include "ps4_gnm_loop_budget.h"
#include "ps4_gnm_tessellator.h"

using namespace ps4gnm_tess;

namespace {

constexpr int kSize = 512;
constexpr uint32_t kDomainSlot = 19; // gcn_recompiler.h GCN_TESS_DOMAIN_BUFFER_SLOT
constexpr uint32_t kPlaceSlot = 3;   // the test domain shader's constants

// A domain shader in the recompiler's pull form (gcn_msl.cpp MakeTessEvalPull): the patch's domain
// onto the target, patch p in cell p of a cols x cols grid; out_attr0 = the domain point.
std::string PullDs(int extra_attrs, bool instance_arg) {
    std::string s = "#include <metal_stdlib>\n#include <simd/simd.h>\n\nusing namespace metal;\n\nstruct main0_out\n{\n"
                    "    float4 out_attr0 [[user(locn0)]];\n";
    for (int i = 0; i < extra_attrs; ++i)
        s += "    float4 out_attr" + std::to_string(i + 1) + " [[user(locn" + std::to_string(i + 1) + ")]];\n";
    s += "    float4 gl_Position [[position]];\n};\n\nstruct Place\n{\n    float4 v;\n};\n\n"
         "vertex main0_out main0(constant Place& place [[buffer(3)]]";
    if (instance_arg) s += ", uint gl_InstanceIndex [[instance_id]]";
    s += ", const device float4* spvTessDomain [[buffer(19)]], uint spvTessVertex [[vertex_id]])\n{\n"
         "    const float4 spvTessPoint = spvTessDomain[spvTessVertex];\n"
         "    float3 gl_TessCoordIn = spvTessPoint.xyz;\n"
         "    uint gl_PrimitiveID = as_type<uint>(spvTessPoint.w);\n"
         "    main0_out out = {};\n"
         "    const float cols = place.v.x;\n"
         "    const float cell = 2.0 / cols;\n"
         "    const float2 org = float2(-1.0 + cell * float(gl_PrimitiveID % uint(cols)), -1.0 + cell * float(gl_PrimitiveID / uint(cols)));\n"
         "    const float3 c = gl_TessCoordIn;\n"
         "    const float2 q = place.v.y > 0.5 ? float2(0.05, 0.05) * c.z + float2(0.95, 0.05) * c.x + float2(0.05, 0.95) * c.y\n"
         "                                     : float2(0.05 + 0.9 * c.x, 0.05 + 0.9 * c.y);\n"
         // a loop (1.0 after it): the renderer puts its loop budget at the function's start
         "    float one = 0.0;\n"
         "    for (int i = 0; i < int(place.v.w) + 2; i++)\n"
         "    {\n"
         "        one += 0.5;\n"
         "    }\n"
         "    out.gl_Position = float4(org + q * cell, 0.5, one);\n"
         "    out.out_attr0 = float4(c, 1.0);\n";
    for (int i = 0; i < extra_attrs; ++i)
        s += "    out.out_attr" + std::to_string(i + 1) + " = float4(c * " + std::to_string(i + 2) + ".0, 0.0);\n";
    if (instance_arg) s += "    out.out_attr0.w += float(gl_InstanceIndex);\n";
    s += "    return out;\n}\n\n";
    return s;
}

// The same placement with Metal 3's hardware tessellation (bench only).
const char* const kHwDs = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 color [[user(locn0)]]; float4 pos [[position]]; };
static VOut Place2(float3 c, uint patch, float4 place) {
    VOut o;
    const float cols = place.x;
    const float cell = 2.0 / cols;
    const float2 org = float2(-1.0 + cell * float(patch % uint(cols)), -1.0 + cell * float(patch / uint(cols)));
    const float2 q = place.y > 0.5 ? float2(0.05, 0.05) * c.z + float2(0.95, 0.05) * c.x + float2(0.05, 0.95) * c.y
                                   : float2(0.05 + 0.9 * c.x, 0.05 + 0.9 * c.y);
    o.pos = float4(org + q * cell, 0.5, 1.0);
    o.color = float4(c, 1.0);
    return o;
}
[[patch(triangle, 1)]] vertex VOut hw_tri(float3 c [[position_in_patch]], uint patch [[patch_id]], constant float4& place [[buffer(3)]]) {
    return Place2(c, patch, place);
}
[[patch(quad, 1)]] vertex VOut hw_quad(float2 c [[position_in_patch]], uint patch [[patch_id]], constant float4& place [[buffer(3)]]) {
    return Place2(float3(c, 0.0), patch, place);
}
)MSL";

const char* const kFrag = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct FIn { float4 color [[user(locn0)]]; };
fragment float4 frag(FIn in [[stage_in]]) { return float4(in.color.xyz, 1.0); }
)MSL";

struct Tri {
    float v[12]; // 3 x (u, v, w, patch)
    bool operator<(const Tri& o) const { return memcmp(v, o.v, sizeof(v)) < 0; }
    bool operator==(const Tri& o) const { return memcmp(v, o.v, sizeof(v)) == 0; }
};

// Rotated so the smallest corner (bytes) comes first, the cyclic order (winding) kept.
Tri Canonical(const float* c) {
    int first = 0;
    for (int k = 1; k < 3; ++k)
        if (memcmp(c + 4 * k, c + 4 * first, 16) < 0) first = k;
    Tri t;
    for (int k = 0; k < 3; ++k) memcpy(t.v + 4 * k, c + 4 * ((first + k) % 3), 16);
    return t;
}

struct Case {
    const char* name;
    uint32_t domain;
    uint32_t partitioning;
    uint32_t output; // kTrianglesCw / kTrianglesCcw
    std::vector<float> factors; // 4 (tri) or 6 (quad) per patch
};

uint32_t PatchCount(const Case& c) { return (uint32_t)c.factors.size() / (c.domain == kTriangle ? 4 : 6); }

id<MTLBuffer> FactorBuffer(id<MTLDevice> dev, const Case& c) {
    std::vector<__fp16> f(c.factors.size());
    for (size_t i = 0; i < f.size(); ++i) f[i] = (__fp16)c.factors[i];
    return [dev newBufferWithBytes:f.data() length:std::max<size_t>(16, f.size() * 2) options:MTLResourceStorageModeShared];
}

id<MTLTexture> Target(id<MTLDevice> dev) {
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:kSize height:kSize mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModeShared;
    return [dev newTextureWithDescriptor:td];
}

std::vector<uint8_t> Pixels(id<MTLTexture> rt) {
    std::vector<uint8_t> px(kSize * kSize * 4);
    [rt getBytes:px.data() bytesPerRow:kSize * 4 fromRegion:MTLRegionMake2D(0, 0, kSize, kSize) mipmapLevel:0];
    return px;
}

MTLRenderPassDescriptor* Pass(id<MTLTexture> rt) {
    MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = rt;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    return rp;
}

// Bench only: patches per object threadgroup for a pipeline declaring `groups` mesh threadgroups per
// object threadgroup (0: undeclared, Metal's 1,024).
uint32_t PpoFor(const MeshFeedback& fb, uint32_t groups) {
    if (!groups || groups > kMaxMeshGroups) return PatchesPerObject(fb);
    uint32_t n = kObjectThreads;
    while (n > 1 && (uint64_t)n * fb.max_groups_per_patch > groups) n >>= 1;
    return n;
}

float Cols(uint32_t patches) { return std::ceil(std::sqrt((float)std::max(1u, patches))); }

// Bench only (--frame): MESH_BENCH_SUB="from=>to|from=>to" rewrites the kernels' and the mesh function's
// text (the object stage's payload, threadgroup sizes...) to bisect what the driver objects to.
std::string BenchSub(std::string s) {
    const char* e = getenv("MESH_BENCH_SUB");
    if (!e) return s;
    std::string rules = e;
    for (size_t at = 0; at <= rules.size();) {
        size_t bar = rules.find('|', at);
        if (bar == std::string::npos) bar = rules.size();
        const std::string r = rules.substr(at, bar - at);
        at = bar + 1;
        const size_t arrow = r.find("=>");
        if (arrow == std::string::npos) continue;
        const std::string from = r.substr(0, arrow), to = r.substr(arrow + 2);
        for (size_t p = 0; !from.empty() && (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
    }
    return s;
}

struct Env {
    id<MTLDevice> dev;
    id<MTLCommandQueue> q;
    Kernels k;
    id<MTLFunction> frag;
};

// ---- compute tessellator
struct ComputeOut {
    id<MTLBuffer> points, indices, result;
    uint32_t point_capacity, index_capacity;
};

void EncodeCompute(const Env& e, id<MTLComputeCommandEncoder> enc, const Case& c, id<MTLBuffer> factors, ComputeOut* o,
                   id<MTLBuffer> feedback) {
    const uint32_t n = PatchCount(c);
    Params p{c.domain, c.partitioning, c.output, n, o->point_capacity, o->index_capacity, 0, 0};
    id<MTLBuffer> counts = [e.dev newBufferWithLength:std::max(16u, n * 8) options:MTLResourceStorageModePrivate];
    id<MTLBuffer> offsets = [e.dev newBufferWithLength:std::max(16u, n * 8) options:MTLResourceStorageModePrivate];
    [enc setBytes:&p length:sizeof(p) atIndex:kParamsSlot];
    [enc setBuffer:factors offset:0 atIndex:kFactorsSlot];
    [enc setBuffer:counts offset:0 atIndex:kCountsSlot];
    [enc setBuffer:offsets offset:0 atIndex:kOffsetsSlot];
    [enc setBuffer:o->result offset:0 atIndex:kResultSlot];
    [enc setBuffer:o->points offset:0 atIndex:kPointsSlot];
    [enc setBuffer:o->indices offset:0 atIndex:kIndicesSlot];
    [enc setBuffer:feedback offset:0 atIndex:kFeedbackSlot];
    [enc setComputePipelineState:e.k.count];
    [enc dispatchThreads:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
    [enc setComputePipelineState:e.k.offsets];
    const NSUInteger scan = OffsetsThreads(n, (uint32_t)e.k.offsets.maxTotalThreadsPerThreadgroup);
    [enc dispatchThreads:MTLSizeMake(scan, 1, 1) threadsPerThreadgroup:MTLSizeMake(scan, 1, 1)];
    [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
    [enc setComputePipelineState:e.k.emit];
    [enc dispatchThreads:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
}

ComputeOut NewComputeOut(id<MTLDevice> dev, uint32_t points, uint32_t indices, MTLResourceOptions mode) {
    ComputeOut o;
    o.point_capacity = points;
    o.index_capacity = indices;
    o.points = [dev newBufferWithLength:(size_t)points * 16 options:mode];
    o.indices = [dev newBufferWithLength:(size_t)indices * 4 options:mode];
    o.result = [dev newBufferWithLength:sizeof(Result) options:MTLResourceStorageModeShared];
    return o;
}

// The compute tessellator's triangles and image.
bool RunCompute(const Env& e, const Case& c, id<MTLRenderPipelineState> pull, std::vector<Tri>* tris,
                std::vector<uint8_t>* px) {
    const uint32_t n = PatchCount(c);
    id<MTLBuffer> factors = FactorBuffer(e.dev, c);
    ComputeOut o = NewComputeOut(e.dev, n * kMaxPointsPerPatch, n * kMaxIndicesPerPatch, MTLResourceStorageModeShared);
    id<MTLBuffer> feedback = [e.dev newBufferWithLength:sizeof(Feedback) options:MTLResourceStorageModeShared];
    memset(feedback.contents, 0, sizeof(Feedback));
    id<MTLTexture> rt = Target(e.dev);
    id<MTLCommandBuffer> cb = [e.q commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    EncodeCompute(e, enc, c, factors, &o, feedback);
    [enc endEncoding];
    id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:Pass(rt)];
    [r setRenderPipelineState:pull];
    [r setCullMode:MTLCullModeBack];
    [r setFrontFacingWinding:c.output == kTrianglesCw ? MTLWindingCounterClockwise : MTLWindingClockwise];
    const float place[4] = {Cols(n), c.domain == kTriangle ? 1.0f : 0.0f, 0, 0};
    [r setVertexBytes:place length:sizeof(place) atIndex:kPlaceSlot];
    [r setVertexBuffer:o.points offset:0 atIndex:kDomainSlot];
    [r drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt32 indexBuffer:o.indices
           indexBufferOffset:0 indirectBuffer:o.result indirectBufferOffset:0];
    [r endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.error) {
        fprintf(stderr, "FAIL compute command buffer: %s\n", cb.error.localizedDescription.UTF8String);
        return false;
    }
    const Result* res = (const Result*)o.result.contents;
    if (res->dropped) {
        fprintf(stderr, "FAIL compute tessellator dropped %u patches\n", res->dropped);
        return false;
    }
    const float* pts = (const float*)o.points.contents;
    const uint32_t* idx = (const uint32_t*)o.indices.contents;
    tris->clear();
    for (uint32_t i = 0; i + 2 < res->draw[0]; i += 3) {
        float corners[12];
        for (int k = 0; k < 3; ++k) memcpy(corners + 4 * k, pts + 4 * idx[i + k], 16);
        tris->push_back(Canonical(corners));
    }
    *px = Pixels(rt);
    return true;
}

// ---- mesh tessellator
struct MeshPipe {
    id<MTLRenderPipelineState> pso;
    uint32_t max_v = 0;
    uint32_t groups = 0; // declared maxTotalThreadgroupsPerMeshGrid (0: undeclared)
};

// The mesh pipeline of a pull domain shader: max_v from kMeshMaxVertices down while Metal refuses
// the mesh's size (as the renderer does).
MeshPipe MakeMeshPipe(const Env& e, const std::string& ds, MeshConfig cfg, id<MTLFunction> frag, std::string* why,
                      uint32_t cfg_groups = 0) {
    MeshPipe out;
    out.groups = cfg_groups;
    // MESH_TESS_MAX_V (bench only): start lower than the renderer does
    const char* start = getenv("MESH_TESS_MAX_V");
    for (uint32_t max_v = start ? uint32_t(atoi(start)) : kMeshMaxVertices; max_v >= 32; max_v >>= 1) {
        cfg.max_v = max_v;
        std::string src;
        // as the renderer (FinalMslStr: loop budget with its os_log; ShaderCompileOptions)
        const std::string fin = getenv("MESH_BENCH_NO_BUDGET") ? ds : ps4gnm::AddLoopBudget(ds, ps4gnm::kShaderLoopBudget, true, 0);
        if (!MakeMeshSource(fin, cfg, &src, why)) return out;
        src = BenchSub(src);
        if (fin.find("ps4LoopBudget") != std::string::npos && src.find("ps4LoopBudget") == std::string::npos) {
            *why = "the loop budget did not reach the mesh function";
            return out;
        }
        if (getenv("MESH_BENCH_TRIVIAL_MESH")) // bisect: our object stage, a mesh stage that emits one triangle
            src = "#include <metal_stdlib>\nusing namespace metal;\n"
                  "struct Payload { uint first_patch; uint entries[1024]; uint scratch[32]; };\n"
                  "struct V { float4 pos [[position]]; float4 c0 [[user(locn0)]]; };\n"
                  "[[mesh]] void main0(metal::mesh<V, void, " + std::to_string(max_v) + ", " + std::to_string(2 * max_v) +
                  ", topology::triangle> m, const object_data Payload& pl [[payload]], uint tid [[thread_index_in_threadgroup]],\n"
                  "    uint tg [[threadgroup_position_in_grid]]) {\n"
                  "    if (tid == 0) m.set_primitive_count(1);\n"
                  "    if (tid < 3) { V v; const float k = float(pl.entries[tg] & 1u);\n"
                  "        v.pos = float4(float(tid & 1u) * 0.01, float(tid >> 1) * 0.01, 0.5, 1.0);\n"
                  "        v.c0 = float4(k); m.set_vertex(tid, v); m.set_index(tid, tid); }\n}\n";
        MTLCompileOptions* opts = ps4gnm::ShaderCompileOptions(src.c_str());
        if (const char* o = getenv("MESH_BENCH_OPTS")) { // bisect: 1 logging off, 2 invariance off
            if (atoi(o) & 1) opts.enableLogging = NO;
            if (atoi(o) & 2) opts.preserveInvariance = NO;
        }
        NSError* err = nil;
        id<MTLLibrary> lib = [e.dev newLibraryWithSource:@(src.c_str()) options:opts error:&err];
        if (!lib) {
            *why = std::string("mesh library: ") + (err ? err.localizedDescription.UTF8String : "?");
            if (getenv("MESH_TEST_DUMP")) fprintf(stderr, "%s\n", src.c_str());
            return out;
        }
        MTLMeshRenderPipelineDescriptor* d = [MTLMeshRenderPipelineDescriptor new];
        d.objectFunction = e.k.object;
        d.meshFunction = [lib newFunctionWithName:@"main0"];
        d.fragmentFunction = frag;
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        d.payloadMemoryLength = getenv("MESH_BENCH_PAYLOAD") ? atoi(getenv("MESH_BENCH_PAYLOAD")) : kMeshPayloadBytes;
        d.maxTotalThreadsPerObjectThreadgroup = kObjectThreads;
        d.maxTotalThreadsPerMeshThreadgroup = kMeshThreads;
        if (cfg_groups) d.maxTotalThreadgroupsPerMeshGrid = cfg_groups;
        d.rasterizationEnabled = frag != nil;
        err = nil;
        out.pso = [e.dev newRenderPipelineStateWithMeshDescriptor:d options:MTLPipelineOptionNone reflection:nil error:&err];
        if (out.pso) {
            out.max_v = max_v;
            return out;
        }
        *why = std::string("mesh pipeline: ") + (err ? err.localizedDescription.UTF8String : "?");
    }
    return out;
}

// How the object stage pre-stitches: patches of at most prestitch_max triangles, into a scratch of
// scratch_cap point indices (too small: the threadgroups that do not fit stitch in the mesh stage).
struct Prestitch {
    uint32_t max_tris = kMeshDefaultPrestitchMax;
    uint32_t scratch_cap = 1u << 26;
    const char* name = "pre-stitch default";
};

MeshParams MakeParams(const Case& c, uint32_t max_v, uint32_t ppo, const Prestitch& pre) {
    MeshParams m{};
    m.domain = c.domain;
    m.partitioning = c.partitioning;
    m.output = c.output;
    m.patch_count = PatchCount(c);
    m.patches_per_object = ppo;
    m.max_v = max_v;
    m.max_p = MeshMaxPrimitives(max_v);
    m.base_instance = 0;
    m.scratch_capacity = pre.scratch_cap;
    m.prestitch_max = pre.max_tris;
    return m;
}

// A draw's scratch: the header zeroed, cap point indices.
id<MTLBuffer> Scratch(id<MTLDevice> dev, uint32_t cap) {
    id<MTLBuffer> b = [dev newBufferWithLength:kMeshScratchHeaderBytes + std::max<size_t>(16, (size_t)cap * 2)
                                       options:MTLResourceStorageModeShared];
    memset(b.contents, 0, kMeshScratchHeaderBytes);
    return b;
}

uint32_t ObjectGroups(uint32_t patches, uint32_t ppo) { return (patches + ppo - 1) / ppo; }

// The mesh tessellator's triangles (captured) and image; *fb: the feedback after the draw.
bool RunMesh(const Env& e, const Case& c, const MeshPipe& mp, uint32_t ppo, const Prestitch& pre, std::vector<Tri>* tris,
             std::vector<uint8_t>* px, MeshFeedback* fb) {
    const uint32_t n = PatchCount(c);
    id<MTLBuffer> factors = FactorBuffer(e.dev, c);
    id<MTLBuffer> feedback = [e.dev newBufferWithLength:sizeof(MeshFeedback) options:MTLResourceStorageModeShared];
    memset(feedback.contents, 0, sizeof(MeshFeedback));
    const uint32_t cap = n * kMaxIndicesPerPatch / 3;
    id<MTLBuffer> capture = [e.dev newBufferWithLength:8 options:MTLResourceStorageModeShared];
    ((uint32_t*)capture.contents)[0] = 0;
    ((uint32_t*)capture.contents)[1] = cap;
    id<MTLBuffer> captured = [e.dev newBufferWithLength:(size_t)cap * 48 options:MTLResourceStorageModeShared];
    id<MTLTexture> rt = Target(e.dev);
    MeshParams params = MakeParams(c, mp.max_v, ppo, pre);
    const uint32_t scap = std::min<uint64_t>(pre.scratch_cap, (uint64_t)n * kMaxIndicesPerPatch);
    id<MTLBuffer> scratch = Scratch(e.dev, scap);
    const float place[4] = {Cols(n), c.domain == kTriangle ? 1.0f : 0.0f, 0, 0};
    id<MTLCommandBuffer> cb = [e.q commandBuffer];
    id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:Pass(rt)];
    [r setRenderPipelineState:mp.pso];
    [r setCullMode:MTLCullModeBack];
    [r setFrontFacingWinding:c.output == kTrianglesCw ? MTLWindingCounterClockwise : MTLWindingClockwise];
    [r setObjectBytes:&params length:sizeof(params) atIndex:kMeshParamsSlot];
    [r setObjectBuffer:feedback offset:0 atIndex:kMeshFeedbackSlot];
    [r setObjectBuffer:factors offset:0 atIndex:kMeshFactorsSlot];
    [r setMeshBytes:&params length:sizeof(params) atIndex:kMeshParamsSlot];
    [r setMeshBuffer:feedback offset:0 atIndex:kMeshFeedbackSlot];
    [r setMeshBuffer:factors offset:0 atIndex:kMeshFactorsSlot];
    [r setMeshBytes:place length:sizeof(place) atIndex:kPlaceSlot];
    [r setObjectBuffer:scratch offset:0 atIndex:kMeshScratchSlot];
    [r setMeshBuffer:scratch offset:0 atIndex:kMeshScratchSlot];
    [r setMeshBuffer:capture offset:0 atIndex:25];
    [r setMeshBuffer:captured offset:0 atIndex:26];
    [r drawMeshThreadgroups:MTLSizeMake(ObjectGroups(n, ppo), 1, 1)
        threadsPerObjectThreadgroup:MTLSizeMake(kObjectThreads, 1, 1)
          threadsPerMeshThreadgroup:MTLSizeMake(kMeshThreads, 1, 1)];
    [r endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.error) {
        fprintf(stderr, "FAIL mesh command buffer (%s, %s, %u patches, %u per object, max_v %u, groups %u): %s\n", c.name, pre.name, n, ppo, mp.max_v, mp.groups, cb.error.localizedDescription.UTF8String);
        return false;
    }
    memcpy(fb, feedback.contents, sizeof(*fb));
    const uint32_t got = std::min(((uint32_t*)capture.contents)[0], cap);
    const float* t = (const float*)captured.contents;
    tris->clear();
    for (uint32_t i = 0; i < got; ++i) tris->push_back(Canonical(t + 12 * i));
    *px = Pixels(rt);
    return true;
}

void Done(void* ctx, const ps4gnm::GnmCompletion& c) { static_cast<std::atomic<int>*>(ctx)->store(c.failed ? -1 : 1); }

// The mesh draw through Metal4Backend (its argument tables, barriers and residency): the image.
bool RunMeshMetal4(ps4gnm::Metal4Backend& be, const Env& e, const Case& c, const MeshPipe& mp, uint32_t ppo,
                   const Prestitch& pre, std::vector<uint8_t>* px) {
    using namespace ps4gnm;
    static uint64_t seq = 0;
    const uint32_t n = PatchCount(c);
    id<MTLBuffer> factors = FactorBuffer(e.dev, c);
    id<MTLBuffer> feedback = [e.dev newBufferWithLength:sizeof(MeshFeedback) options:MTLResourceStorageModeShared];
    memset(feedback.contents, 0, sizeof(MeshFeedback));
    id<MTLBuffer> capture = [e.dev newBufferWithLength:8 options:MTLResourceStorageModeShared];
    memset(capture.contents, 0, 8); // capacity 0: nothing captured
    id<MTLBuffer> captured = [e.dev newBufferWithLength:64 options:MTLResourceStorageModeShared];
    id<MTLTexture> rt = Target(e.dev);
    id<MTLBuffer> scratch = Scratch(e.dev, std::min<uint64_t>(pre.scratch_cap, (uint64_t)n * kMaxIndicesPerPatch));
    for (id<MTLBuffer> b : {factors, feedback, capture, captured, scratch}) be.MakeResident(b, GnmResidencyClass::Builtin);
    be.MakeResident(rt, GnmResidencyClass::Texture);
    MeshParams params = MakeParams(c, mp.max_v, ppo, pre);
    const float place[4] = {Cols(n), c.domain == kTriangle ? 1.0f : 0.0f, 0, 0};
    be.BeginCmd(GnmCmdTarget::Main, @"mesh tessellator test", false);
    be.UseTarget(GnmCmdTarget::Main);
    GnmPassDesc pass;
    pass.color[0].tex = rt;
    pass.color[0].load = GnmLoad::Clear;
    pass.clear_color[0] = MTLClearColorMake(0, 0, 0, 1);
    if (!be.BeginRender(pass)) return false;
    be.SetRenderPipeline(mp.pso);
    GnmFixedState fx;
    fx.vp = MTLViewport{0, 0, kSize, kSize, 0, 1};
    fx.sc = MTLScissorRect{0, 0, kSize, kSize};
    fx.cull = MTLCullModeBack;
    fx.winding = c.output == kTrianglesCw ? MTLWindingCounterClockwise : MTLWindingClockwise;
    fx.fill = MTLTriangleFillModeFill;
    fx.clip = MTLDepthClipModeClip;
    be.SetFixed(fx, kGnmFixedViewport | kGnmFixedScissor | kGnmFixedCull | kGnmFixedWinding | kGnmFixedFill | kGnmFixedClip);
    // the renderer binds the domain shader's resources for the vertex stage
    be.BindBytes(GnmStage::Vertex, kMeshParamsSlot, &params, sizeof(params));
    be.BindBuffer(GnmStage::Vertex, kMeshFeedbackSlot, feedback, 0);
    be.BindBuffer(GnmStage::Vertex, kMeshFactorsSlot, factors, 0);
    be.BindBytes(GnmStage::Vertex, kPlaceSlot, place, sizeof(place));
    be.BindBuffer(GnmStage::Vertex, kMeshScratchSlot, scratch, 0);
    be.BindBuffer(GnmStage::Vertex, 25, capture, 0);
    be.BindBuffer(GnmStage::Vertex, 26, captured, 0);
    // GPU timestamps around the draw (the renderer's PS4_GNM_TESS_TIMES), in the middle of the pass: the
    // same draw once before them, with a feedback and scratch of its own (as each renderer draw has; the
    // scratch's header is a running count), drawing the same pixels
    id<MTLBuffer> feedback0 = [e.dev newBufferWithLength:sizeof(MeshFeedback) options:MTLResourceStorageModeShared];
    memset(feedback0.contents, 0, sizeof(MeshFeedback));
    id<MTLBuffer> scratch0 = Scratch(e.dev, std::min<uint64_t>(pre.scratch_cap, (uint64_t)n * kMaxIndicesPerPatch));
    for (id<MTLBuffer> b : {feedback0, scratch0}) be.MakeResident(b, GnmResidencyClass::Builtin);
    be.BindBuffer(GnmStage::Vertex, kMeshFeedbackSlot, feedback0, 0);
    be.BindBuffer(GnmStage::Vertex, kMeshScratchSlot, scratch0, 0);
    be.DrawMesh(ObjectGroups(n, ppo), kObjectThreads, kMeshThreads);
    be.BindBuffer(GnmStage::Vertex, kMeshFeedbackSlot, feedback, 0);
    be.BindBuffer(GnmStage::Vertex, kMeshScratchSlot, scratch, 0);
    const bool ts = be.Timestamp(0);
    be.DrawMesh(ObjectGroups(n, ppo), kObjectThreads, kMeshThreads);
    const bool ts2 = be.Timestamp(1);
    be.EndEncoder();
    std::atomic<int> done{0};
    be.Commit(++seq, Done, &done);
    for (int i = 0; i < 5000 && !done.load(); ++i) usleep(1000);
    if (done.load() != 1) {
        fprintf(stderr, "FAIL Metal 4 command buffer %s\n", done.load() ? "failed" : "did not complete");
        return false;
    }
    uint64_t ns[2] = {0, 0};
    if (!ts || !ts2 || be.TimestampSlots() < 2 || !be.ReadTimestamps(0, 2, ns) || !ns[0] || ns[1] < ns[0] ||
        ns[1] - ns[0] > 5000000000ull) {
        fprintf(stderr, "FAIL Metal 4 GPU timestamps around the draw: written %d %d, read %llu %llu ns\n", ts, ts2,
                (unsigned long long)ns[0], (unsigned long long)ns[1]);
        return false;
    }
    *px = Pixels(rt);
    return true;
}

id<MTLRenderPipelineState> PullPipeline(const Env& e, const std::string& ds) {
    NSError* err = nil;
    id<MTLLibrary> lib = [e.dev newLibraryWithSource:@(ds.c_str()) options:nil error:&err];
    if (!lib) {
        fprintf(stderr, "FAIL pull library: %s\n", err.localizedDescription.UTF8String);
        return nil;
    }
    MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"main0"];
    d.fragmentFunction = e.frag;
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    id<MTLRenderPipelineState> p = [e.dev newRenderPipelineStateWithDescriptor:d error:&err];
    if (!p) fprintf(stderr, "FAIL pull pipeline: %s\n", err.localizedDescription.UTF8String);
    return p;
}

uint32_t g_seed = 0x1234567u;
float Rand01() {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (float)(g_seed >> 8) / 16777216.0f;
}

std::vector<Case> Cases() {
    std::vector<Case> out;
    const char* const part_names[4] = {"integer", "pow2", "fractional_odd", "fractional_even"};
    for (uint32_t domain : {(uint32_t)kTriangle, (uint32_t)kQuad}) {
        const uint32_t nf = domain == kTriangle ? 4 : 6;
        for (uint32_t part = 0; part < 4; ++part) {
            for (uint32_t output : {(uint32_t)kTrianglesCw, (uint32_t)kTrianglesCcw}) {
                Case c;
                static char names[64][96];
                static int ni = 0;
                snprintf(names[ni], sizeof(names[ni]), "%s %s %s", domain == kTriangle ? "tri" : "quad",
                         part_names[part], output == kTrianglesCw ? "cw" : "ccw");
                c.name = names[ni++ % 64];
                c.domain = domain;
                c.partitioning = part;
                c.output = output;
                auto patch = [&](std::initializer_list<float> f) {
                    std::vector<float> v(f);
                    v.resize(nf, v.back());
                    c.factors.insert(c.factors.end(), v.begin(), v.end());
                };
                patch({0, 4, 4, 4, 4, 4});       // a zero edge: culled
                patch({4, 4, 4, 0});             // inside 0 (clamped, not culled)
                patch({1});                      // all 1 (the minimum case)
                patch({3});                      // odd
                patch({4});                      // even
                patch({2.5f});                   // fractional
                patch({5.3f, 7.9f, 2.2f, 6.1f, 3.3f, 4.4f});
                patch({64});                     // the most
                patch({64, 1, 13.7f, 33, 7.2f, 50}); // mixed
                patch({1, 1, 1, 17, 17, 1});     // inside only
                patch({17, 17, 17, 1, 1, 1});    // outside only
                patch({2, 7, 2, 9, 12, 3});      // uneven inside (quad center strip)
                patch({1.0001f, 1, 1, 1});       // just over 1
                for (int i = 0; i < 24; ++i) {   // pseudo-random
                    std::vector<float> v(nf);
                    for (uint32_t k = 0; k < nf; ++k) v[k] = 0.5f + Rand01() * (Rand01() < 0.2f ? 63.5f : 16.0f);
                    c.factors.insert(c.factors.end(), v.begin(), v.end());
                }
                out.push_back(std::move(c));
            }
        }
    }
    // many high-factor patches: more mesh threadgroups than one object threadgroup's payload holds
    // at 32 patches per object threadgroup (the feedback lowers it)
    Case big;
    big.name = "quad integer cw, 96 patches at 64";
    big.domain = kQuad;
    big.partitioning = kInteger;
    big.output = kTrianglesCw;
    big.factors.assign(96 * 6, 64.0f);
    out.push_back(big);
    return out;
}

int CompareCase(const Env& e, ps4gnm::Metal4Backend* m4, const Case& c, const std::string& ds, const MeshPipe& mp,
                id<MTLRenderPipelineState> pull, const Prestitch& pre) {
    std::vector<Tri> ct, mt;
    std::vector<uint8_t> cpx, mpx;
    if (!RunCompute(e, c, pull, &ct, &cpx)) return 1;
    uint32_t ppo = kObjectThreads;
    MeshFeedback fb{};
    if (!RunMesh(e, c, mp, ppo, pre, &mt, &mpx, &fb)) return 1;
    int retries = 0;
    while (fb.dropped_patches && retries++ < 3) { // as the renderer: patches per object threadgroup from the feedback
        ppo = PpoFor(fb, mp.groups);
        if (!RunMesh(e, c, mp, ppo, pre, &mt, &mpx, &fb)) return 1;
    }
    std::sort(ct.begin(), ct.end());
    std::sort(mt.begin(), mt.end());
    size_t same = 0;
    {
        size_t i = 0, j = 0;
        while (i < ct.size() && j < mt.size()) {
            if (ct[i] == mt[j]) same++, i++, j++;
            else if (ct[i] < mt[j]) i++;
            else j++;
        }
    }
    size_t diff = 0, lit = 0;
    for (size_t i = 0; i < cpx.size(); i += 4) {
        if (memcmp(&cpx[i], &mpx[i], 4)) diff++;
        if (cpx[i] | cpx[i + 1] | cpx[i + 2]) lit++;
    }
    const bool ok = ct.size() == mt.size() && same == ct.size() && diff == 0 && lit > 0 && fb.dropped_groups == 0 &&
                    fb.dropped_patches == 0;
    printf("%s %s, %s (max_v %u, %u patches/object): triangles compute %zu mesh %zu, equal %zu; pixels differ %zu of %zu "
           "lit; mesh groups %u (most per patch %u), dropped groups %u, patches %u; scratch needed %u of %u\n",
           ok ? "ok" : "FAIL", c.name, pre.name, mp.max_v, ppo, ct.size(), mt.size(), same, diff, lit, fb.groups,
           fb.max_groups_per_patch, fb.dropped_groups, fb.dropped_patches, fb.scratch_needed, pre.scratch_cap);
    int failures = ok ? 0 : 1;
    if (m4) {
        std::vector<uint8_t> m4px;
        if (!RunMeshMetal4(*m4, e, c, mp, ppo, pre, &m4px)) return failures + 1;
        size_t d4 = 0;
        for (size_t i = 0; i < cpx.size(); i += 4)
            if (memcmp(&cpx[i], &m4px[i], 4)) d4++;
        printf("%s   Metal 4 backend: %zu pixels differ\n", d4 ? "FAIL" : "ok", d4);
        if (d4) failures++;
    }
    return failures;
}

// ---- bench: GPU ms of `draws` draws of `patches` patches at factor f
constexpr int kReps = 8; // bench frames per command buffer

double GpuMs(id<MTLCommandBuffer> cb) { return (cb.GPUEndTime - cb.GPUStartTime) * 1000.0; }

std::vector<float> g_bench_factors = {1.0f, 2.0f, 4.0f, 7.0f, 8.0f, 16.0f, 32.0f, 64.0f};

int Bench(const Env& e, int draws, int patches) {
    NSError* err = nil;
    id<MTLLibrary> hwlib = [e.dev newLibraryWithSource:@(kHwDs) options:nil error:&err];
    if (!hwlib) {
        fprintf(stderr, "FAIL hw library: %s\n", err.localizedDescription.UTF8String);
        return 1;
    }
    const std::string ds = PullDs(4, false); // 5 float4 + position, as Spider-Man's main domain shader
    id<MTLRenderPipelineState> pull = PullPipeline(e, ds);
    printf("bench: pre-stitch <= %s triangles; %d draws x %d patches per frame, GPU ms per frame (median of 3 x 20 command buffers of 8 frames); domain shader 5 float4 out\n",
           getenv("MESH_TESS_PRESTITCH") ? getenv("MESH_TESS_PRESTITCH") : std::to_string(kMeshDefaultPrestitchMax).c_str(),
           draws, patches);
    printf("%-6s %-16s %6s %9s %9s %9s %12s\n", "domain", "partitioning", "factor", "metal3-hw", "compute", "mesh",
           "tris/patch");
    for (uint32_t domain : {(uint32_t)kTriangle, (uint32_t)kQuad}) {
        const uint32_t nf = domain == kTriangle ? 4 : 6;
        for (uint32_t part : {(uint32_t)kInteger, (uint32_t)kFractionalOdd}) {
            Case c0;
            c0.name = "bench";
            c0.domain = domain;
            c0.partitioning = part;
            c0.output = kTrianglesCw;
            std::string why;
            MeshConfig cfg;
            cfg.domain = domain;
            cfg.partitioning = part;
            cfg.output = kTrianglesCw;
            const MeshPipe mp = MakeMeshPipe(e, ds, cfg, e.frag, &why);
            if (!mp.pso) {
                fprintf(stderr, "FAIL bench mesh pipeline: %s\n", why.c_str());
                return 1;
            }
            MTLRenderPipelineDescriptor* hd = [MTLRenderPipelineDescriptor new];
            hd.vertexFunction = [hwlib newFunctionWithName:domain == kTriangle ? @"hw_tri" : @"hw_quad"];
            hd.fragmentFunction = e.frag;
            hd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
            hd.maxTessellationFactor = 64;
            hd.tessellationFactorFormat = MTLTessellationFactorFormatHalf;
            hd.tessellationFactorStepFunction = MTLTessellationFactorStepFunctionPerPatch;
            hd.tessellationControlPointIndexType = MTLTessellationControlPointIndexTypeNone;
            hd.tessellationOutputWindingOrder = MTLWindingCounterClockwise;
            hd.tessellationPartitionMode =
                part == kInteger ? MTLTessellationPartitionModeInteger : MTLTessellationPartitionModeFractionalOdd;
            id<MTLRenderPipelineState> hw = [e.dev newRenderPipelineStateWithDescriptor:hd error:&err];
            if (!hw) {
                fprintf(stderr, "FAIL hw pipeline: %s\n", err.localizedDescription.UTF8String);
                return 1;
            }
            for (float f : g_bench_factors) {
                Case c = c0;
                for (int p = 0; p < patches; ++p)
                    for (uint32_t k = 0; k < nf; ++k) c.factors.push_back(f);
                id<MTLBuffer> factors = FactorBuffer(e.dev, c);
                id<MTLBuffer> feedback = [e.dev newBufferWithLength:sizeof(Feedback) options:MTLResourceStorageModeShared];
                memset(feedback.contents, 0, sizeof(Feedback));
                id<MTLBuffer> mfb = [e.dev newBufferWithLength:sizeof(MeshFeedback) options:MTLResourceStorageModeShared];
                memset(mfb.contents, 0, sizeof(MeshFeedback));
                std::vector<ComputeOut> outs;
                for (int d = 0; d < draws; ++d)
                    outs.push_back(NewComputeOut(e.dev, patches * kMaxPointsPerPatch, patches * kMaxIndicesPerPatch,
                                                 MTLResourceStorageModePrivate));
                id<MTLTexture> rt = Target(e.dev);
                const float place[4] = {Cols(patches), domain == kTriangle ? 1.0f : 0.0f, 0, 0};
                uint32_t ppo = getenv("MESH_TESS_PPO") ? uint32_t(atoi(getenv("MESH_TESS_PPO"))) : kObjectThreads;
                Prestitch pre;
                if (const char* ps = getenv("MESH_TESS_PRESTITCH")) pre.max_tris = uint32_t(atoi(ps));
                // one scratch slice per draw of the command buffer, their headers zeroed before each
                const uint32_t slice_cap = std::max<uint32_t>(16, patches * std::min<uint32_t>(pre.max_tris, 8192) * 3);
                const size_t slice = (kMeshScratchHeaderBytes + (size_t)slice_cap * 2 + 255) & ~size_t(255);
                pre.scratch_cap = slice_cap;
                id<MTLBuffer> scratch = [e.dev newBufferWithLength:slice * draws * kReps options:MTLResourceStorageModeShared];
                MeshParams params = MakeParams(c, mp.max_v, ppo, pre);
                double ms[3][3];
                uint32_t mode_tris = 0;
                for (int run = 0; run < 3; ++run) {
                    for (int mode = 0; mode < 3; ++mode) {
                        std::vector<double> frames;
                        for (int frame = 0; frame < 20; ++frame) {
                            id<MTLCommandBuffer> cb = [e.q commandBuffer];
                            for (int k = 0; k < draws * kReps; ++k)
                                memset((uint8_t*)scratch.contents + k * slice, 0, kMeshScratchHeaderBytes);
                            // kReps frames per command buffer: the GPU stays busy (its clock up) between them
                            for (int rep = 0; rep < kReps; ++rep) {
                                if (mode == 1) { // compute: the tessellator kernels of every draw, then the draws
                                    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
                                    for (int d = 0; d < draws; ++d) {
                                        EncodeCompute(e, enc, c, factors, &outs[d], feedback);
                                        [enc memoryBarrierWithScope:MTLBarrierScopeBuffers];
                                    }
                                    [enc endEncoding];
                                }
                                id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:Pass(rt)];
                                [r setCullMode:MTLCullModeNone];
                                if (mode == 0) {
                                    [r setRenderPipelineState:hw];
                                    [r setVertexBytes:place length:sizeof(place) atIndex:kPlaceSlot];
                                    [r setTessellationFactorBuffer:factors offset:0 instanceStride:0];
                                    for (int d = 0; d < draws; ++d)
                                        [r drawPatches:1 patchStart:0 patchCount:patches patchIndexBuffer:nil
                                            patchIndexBufferOffset:0 instanceCount:1 baseInstance:0];
                                } else if (mode == 1) {
                                    [r setRenderPipelineState:pull];
                                    [r setVertexBytes:place length:sizeof(place) atIndex:kPlaceSlot];
                                    for (int d = 0; d < draws; ++d) {
                                        [r setVertexBuffer:outs[d].points offset:0 atIndex:kDomainSlot];
                                        [r drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexType:MTLIndexTypeUInt32
                                                     indexBuffer:outs[d].indices indexBufferOffset:0
                                                  indirectBuffer:outs[d].result indirectBufferOffset:0];
                                    }
                                } else {
                                    [r setRenderPipelineState:mp.pso];
                                    [r setObjectBytes:&params length:sizeof(params) atIndex:kMeshParamsSlot];
                                    [r setObjectBuffer:mfb offset:0 atIndex:kMeshFeedbackSlot];
                                    [r setObjectBuffer:factors offset:0 atIndex:kMeshFactorsSlot];
                                    [r setMeshBytes:&params length:sizeof(params) atIndex:kMeshParamsSlot];
                                    [r setMeshBuffer:mfb offset:0 atIndex:kMeshFeedbackSlot];
                                    [r setMeshBuffer:factors offset:0 atIndex:kMeshFactorsSlot];
                                    [r setMeshBytes:place length:sizeof(place) atIndex:kPlaceSlot];
                                    for (int d = 0; d < draws; ++d) {
                                        const size_t so = (size_t)(rep * draws + d) * slice;
                                        [r setObjectBuffer:scratch offset:so atIndex:kMeshScratchSlot];
                                        [r setMeshBuffer:scratch offset:so atIndex:kMeshScratchSlot];
                                        [r drawMeshThreadgroups:MTLSizeMake(ObjectGroups(patches, ppo), 1, 1)
                                            threadsPerObjectThreadgroup:MTLSizeMake(kObjectThreads, 1, 1)
                                              threadsPerMeshThreadgroup:MTLSizeMake(kMeshThreads, 1, 1)];
                                    }
                                }
                                [r endEncoding];
                            }
                            [cb commit];
                            [cb waitUntilCompleted];
                            if (cb.error) {
                                fprintf(stderr, "FAIL bench command buffer: %s\n", cb.error.localizedDescription.UTF8String);
                                return 1;
                            }
                            frames.push_back(GpuMs(cb) / kReps);
                            if (mode == 2 && run == 0 && frame == 0 && !getenv("MESH_TESS_PPO")) { // as the renderer: patches per object from the feedback
                                ppo = PatchesPerObject(*(const MeshFeedback*)mfb.contents);
                                params.patches_per_object = ppo;
                                memset(mfb.contents, 0, sizeof(MeshFeedback));
                            }
                        }
                        std::sort(frames.begin(), frames.end());
                        ms[mode][run] = frames[frames.size() / 2];
                    }
                }
                const MeshFeedback* m = (const MeshFeedback*)mfb.contents;
                mode_tris = m->patches ? m->triangles / m->patches : 0;
                double med[3];
                for (int mode = 0; mode < 3; ++mode) {
                    std::sort(ms[mode], ms[mode] + 3);
                    med[mode] = ms[mode][1];
                }
                printf("%-6s %-16s %6.0f %9.3f %9.3f %9.3f %12u%s\n", domain == kTriangle ? "tri" : "quad",
                       part == kInteger ? "integer" : "fractional_odd", f, med[0], med[1], med[2], mode_tris,
                       m->dropped_patches || m->dropped_groups ? " (DROPPED)" : "");
            }
        }
    }
    return 0;
}

// A real domain shader's pull MSL: the mesh function compiles, the pipeline builds, one draw of 64
// patches (pseudo-random factors, its resources unbound but for the tessellator's) completes.
int RealDs(const Env& e, const char* path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string raw = ss.str();
    if (raw.empty()) {
        printf("FAIL %s: empty\n", path);
        return 1;
    }
    // PATH.info (gcn_test --tess-set): domain (1 tri, 2 quad), spacing (0 equal, 1 fractional odd, 2 even),
    // clockwise, point mode; the renderer's mapping (ps4_gnm_draw.mm CompileMeshDs)
    unsigned domain = 1, spacing = 1, cw = 1, points = 0;
    if (FILE* f = fopen((std::string(path) + ".info").c_str(), "r")) {
        if (fscanf(f, "%u %u %u %u", &domain, &spacing, &cw, &points) != 4) domain = 1;
        fclose(f);
    }
    const bool quad = domain == 2;
    MeshConfig cfg;
    cfg.domain = quad ? kQuad : kTriangle;
    cfg.partitioning = spacing == 1 ? kFractionalOdd : spacing == 2 ? kFractionalEven : kInteger;
    cfg.output = cw ? kTrianglesCw : kTrianglesCcw;
    // as FinalMslStr: invariant positions
    std::string ds = raw;
    for (size_t at = 0; (at = ds.find("[[position]]", at)) != std::string::npos; at += 23)
        ds.replace(at, 12, "[[position, invariant]]");
    std::string why;
    const MeshPipe mp = MakeMeshPipe(e, ds, cfg, nil, &why);
    if (!mp.pso) {
        printf("FAIL %s: %s\n", path, why.c_str());
        return 1;
    }
    Case c;
    c.name = path;
    c.domain = cfg.domain;
    c.partitioning = cfg.partitioning;
    c.output = cfg.output;
    for (int p = 0; p < 64; ++p)
        for (int k = 0; k < (quad ? 6 : 4); ++k) c.factors.push_back(0.5f + Rand01() * 20.0f);
    id<MTLBuffer> factors = FactorBuffer(e.dev, c);
    id<MTLBuffer> feedback = [e.dev newBufferWithLength:sizeof(MeshFeedback) options:MTLResourceStorageModeShared];
    memset(feedback.contents, 0, sizeof(MeshFeedback));
    id<MTLBuffer> zeros = [e.dev newBufferWithLength:1 << 20 options:MTLResourceStorageModeShared];
    memset(zeros.contents, 0, 1 << 20);
    const MeshParams params = MakeParams(c, mp.max_v, kObjectThreads, Prestitch{});
    id<MTLBuffer> scratch = Scratch(e.dev, 64 * kMaxIndicesPerPatch);
    id<MTLCommandBuffer> cb = [e.q commandBuffer];
    id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:Pass(Target(e.dev))];
    [r setRenderPipelineState:mp.pso];
    for (uint32_t s = 0; s < 20; ++s) [r setMeshBuffer:zeros offset:0 atIndex:s]; // the shader's own slots: zeros
    [r setObjectBytes:&params length:sizeof(params) atIndex:kMeshParamsSlot];
    [r setObjectBuffer:feedback offset:0 atIndex:kMeshFeedbackSlot];
    [r setObjectBuffer:factors offset:0 atIndex:kMeshFactorsSlot];
    [r setMeshBytes:&params length:sizeof(params) atIndex:kMeshParamsSlot];
    [r setMeshBuffer:feedback offset:0 atIndex:kMeshFeedbackSlot];
    [r setMeshBuffer:factors offset:0 atIndex:kMeshFactorsSlot];
    [r setObjectBuffer:scratch offset:0 atIndex:kMeshScratchSlot];
    [r setMeshBuffer:scratch offset:0 atIndex:kMeshScratchSlot];
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:NO];
    id<MTLTexture> tex = [e.dev newTextureWithDescriptor:td];
    for (uint32_t s = 0; s < 16; ++s) [r setMeshTexture:tex atIndex:s];
    id<MTLSamplerState> samp = [e.dev newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]];
    for (uint32_t s = 0; s < 8; ++s) [r setMeshSamplerState:samp atIndex:s];
    [r drawMeshThreadgroups:MTLSizeMake(ObjectGroups(64, kObjectThreads), 1, 1)
        threadsPerObjectThreadgroup:MTLSizeMake(kObjectThreads, 1, 1)
          threadsPerMeshThreadgroup:MTLSizeMake(kMeshThreads, 1, 1)];
    [r endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    const MeshFeedback* fb = (const MeshFeedback*)feedback.contents;
    const bool ok = !cb.error && fb->dropped_groups == 0 && fb->dropped_patches == 0 && fb->triangles > 0;
    printf("%s real domain shader %s (%s): max_v %u, %u triangles in %u mesh groups, %u patches%s%s\n", ok ? "ok" : "FAIL",
           path, quad ? "quad" : "tri", mp.max_v, fb->triangles, fb->groups, fb->patches, cb.error ? ": " : "",
           cb.error ? cb.error.localizedDescription.UTF8String : "");
    return ok ? 0 : 1;
}

// ---- --frame: a captured frame's tessellated draws as mesh draws, frames in flight (the OOM question)
struct FrameDraw {
    uint32_t domain, partitioning, output, patches;
    size_t factor_off; // in the shared factor buffer
};

// PS4_GNM_TESS_DUMP format (ps4_gnm_draw.mm TessDump; tess_multi.mm Load): head {magic 'TSSD', 1, draws,
// feedbacks}, then per draw instance MultiParams (8 words), {feedback id, factor bytes, 0, 0}, factors,
// counts (patches x 8), offsets (patches x 8), Result.
bool LoadFrame(const char* path, std::vector<FrameDraw>* draws, std::vector<uint8_t>* factors) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    uint32_t head[4];
    bool ok = fread(head, sizeof(head), 1, f) == 1 && head[0] == 0x44535354u && head[1] == 1;
    for (uint32_t i = 0; ok && i < head[2]; ++i) {
        uint32_t p[8], meta[4];
        ok = fread(p, sizeof(p), 1, f) == 1 && fread(meta, sizeof(meta), 1, f) == 1;
        if (!ok) break;
        const uint32_t fbytes = p[3] * (p[0] == kQuad ? 12u : 8u);
        ok = meta[1] == fbytes && p[3] > 0;
        if (!ok) break;
        FrameDraw d{p[0], p[1], p[2], p[3], (factors->size() + 255) & ~size_t(255)};
        factors->resize(d.factor_off + fbytes);
        ok = fread(factors->data() + d.factor_off, 1, fbytes, f) == fbytes &&
             fseek(f, (long)p[3] * 16 + (long)sizeof(Result), SEEK_CUR) == 0;
        draws->push_back(d);
    }
    fclose(f);
    return ok && !draws->empty();
}

id<MTLRenderPipelineState> TrivialPipeline(const Env& e, std::string* desc);
int g_frame_failed = 0; // --scan: failed command buffers of the FrameBench calls so far

struct FrameBenchArgs {
    const char* path = nullptr;
    int frames = 60, cbs = 4, inflight = 0;
    uint32_t max_v = kMeshDefaultMaxVertices, groups = 0;
    int ballast_mb = 0;
    int ppo = 0;          // patches per object threadgroup (0: from the feedback, as the renderer)
    int draws = 0;        // the frame's first draws only (0: all)
    bool raster = true;   // false: no fragment function, rasterization off
    int rt = 1920;        // target width (16:9)
    bool enc_per_draw = false;
    int culled = 0; // 1: only the all-culled draws, 2: all but them
    int only = -1;  // bisect: draw index (after the filters) to keep alone
    bool scan = false; // bisect: each draw alone, 4 command buffers each; the failing draws listed
    bool payload_front = false; // MeshConfig::payload_front (PS4_GNM_MESH_PAYLOAD=front)
};

int FrameBench(const Env& e0, const FrameBenchArgs& a) {
    Env e = e0;
    if (a.payload_front) {
        std::string why;
        if (!MakeKernels(e.dev, &e.k, &why, true)) {
            fprintf(stderr, "FAIL kernels (payload front): %s\n", why.c_str());
            return 1;
        }
    }
    if (const char* of = getenv("MESH_BENCH_OBJECT")) { // bisect: an object function of its own (file: MSL with ps4_tess_object)
        std::ifstream in(of);
        std::stringstream ss;
        ss << in.rdbuf();
        NSError* err = nil;
        id<MTLLibrary> lib = [e.dev newLibraryWithSource:@(ss.str().c_str()) options:nil error:&err];
        e.k.object = lib ? [lib newFunctionWithName:@"ps4_tess_object"] : nil;
        if (!e.k.object) {
            fprintf(stderr, "FAIL object file %s: %s\n", of, err ? err.localizedDescription.UTF8String : "no ps4_tess_object");
            return 1;
        }
        printf("object function: %s\n", of);
    } else if (getenv("MESH_BENCH_SUB")) { // the object function from the rewritten kernel text
        MTLCompileOptions* opts = [MTLCompileOptions new];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        opts.fastMathEnabled = NO;
#pragma clang diagnostic pop
        NSError* err = nil;
        id<MTLLibrary> lib = [e.dev newLibraryWithSource:@(BenchSub(KernelSource()).c_str()) options:opts error:&err];
        e.k.object = lib ? [lib newFunctionWithName:@"ps4_tess_object"] : nil;
        if (!e.k.object) {
            fprintf(stderr, "FAIL rewritten kernels: %s\n", err ? err.localizedDescription.UTF8String : "no object function");
            return 1;
        }
        printf("rewrites: %s\n", getenv("MESH_BENCH_SUB"));
    }
    std::vector<FrameDraw> draws;
    std::vector<uint8_t> fbytes;
    if (!LoadFrame(a.path, &draws, &fbytes)) {
        fprintf(stderr, "FAIL frame %s: not a PS4_GNM_TESS_DUMP file\n", a.path);
        return 1;
    }
    if (a.culled) { // bisect: only (1) or none of (2) the draws whose patches all have a factor <= 0 (culled)
        std::vector<FrameDraw> keep;
        for (const FrameDraw& d : draws) {
            const __fp16* f = (const __fp16*)(fbytes.data() + d.factor_off);
            const uint32_t nf = d.patches * (d.domain == kQuad ? 6 : 4);
            bool all_culled = true;
            for (uint32_t i = 0; i < nf && all_culled; ++i) all_culled = !((float)f[i] > 0.0f);
            if (all_culled == (a.culled == 1)) keep.push_back(d);
        }
        draws.swap(keep);
        if (draws.empty()) {
            fprintf(stderr, "FAIL no draws left\n");
            return 1;
        }
    }
    if (a.draws > 0 && (size_t)a.draws < draws.size()) draws.resize(a.draws);
    if (a.only >= 0 && (size_t)a.only < draws.size()) draws = {draws[a.only]};
    if (a.scan) {
        FrameBenchArgs one = a;
        one.scan = false;
        one.frames = 4;
        one.cbs = 1;
        one.inflight = 1;
        int bad = 0;
        for (size_t i = 0; i < draws.size(); ++i) {
            one.only = (int)i;
            one.culled = 0;
            one.draws = 0;
            const FrameDraw& d = draws[i];
            const __fp16* f = (const __fp16*)(fbytes.data() + d.factor_off);
            const uint32_t nf = d.patches * (d.domain == kQuad ? 6 : 4);
            float lo = 1e9f, hi = -1e9f;
            for (uint32_t k = 0; k < nf; ++k) lo = std::min(lo, (float)f[k]), hi = std::max(hi, (float)f[k]);
            fflush(stdout);
            const int saved = dup(1);
            fflush(stdout);
            if (freopen("/dev/null", "w", stdout)) {}
            const int failed_before = g_frame_failed;
            FrameBench(e0, one);
            fflush(stdout);
            dup2(saved, 1);
            close(saved);
            const int fails = g_frame_failed - failed_before;
            if (fails) {
                bad++;
                fprintf(stderr, "scan: draw %zu (%u patches, factors %.3f..%.3f, domain %u part %u out %u): %d of 4 failed\n", i,
                        d.patches, lo, hi, d.domain, d.partitioning, d.output, fails);
            }
        }
        fprintf(stderr, "scan: %d of %zu draws failed alone\n", bad, draws.size());
        return 0;
    }
    uint64_t patches = 0;
    for (const FrameDraw& d : draws) patches += d.patches;
    id<MTLBuffer> factors = [e.dev newBufferWithBytes:fbytes.data() length:std::max<size_t>(256, fbytes.size())
                                              options:MTLResourceStorageModeShared];
    // the pipelines: one per (domain, partitioning, output), the domain shader with 5 float4 outputs
    char vstr[16];
    snprintf(vstr, sizeof(vstr), "%u", a.max_v);
    setenv("MESH_TESS_MAX_V", vstr, 1);
    const std::string ds = PullDs(4, false);
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, MeshPipe> pipes;
    for (const FrameDraw& d : draws) {
        auto k = std::make_tuple(d.domain, d.partitioning, d.output);
        if (pipes.count(k)) continue;
        MeshConfig cfg;
        cfg.domain = d.domain;
        cfg.partitioning = d.partitioning;
        cfg.output = d.output == kPoints ? kTrianglesCw : d.output;
        cfg.payload_front = a.payload_front;
        std::string why;
        MeshPipe mp = MakeMeshPipe(e, ds, cfg, a.raster ? e.frag : nil, &why, a.groups);
        if (!mp.pso) {
            fprintf(stderr, "FAIL frame mesh pipeline: %s\n", why.c_str());
            return 1;
        }
        if (getenv("MESH_BENCH_TRIVIAL_PIPE")) { // bisect: the trivial object + mesh pipeline under this host code
            std::string desc;
            mp.pso = TrivialPipeline(e, &desc);
            if (!mp.pso) return 1;
            printf("trivial pipeline: %s\n", desc.c_str());
        }
        pipes[k] = mp;
    }
    // other memory, resident on the queue as the game's residency sets make it
    NSMutableArray<id<MTLBuffer>>* ballast = [NSMutableArray new];
    id<MTLResidencySet> rs = nil;
    if (a.ballast_mb > 0) {
        MTLResidencySetDescriptor* rd = [MTLResidencySetDescriptor new];
        rd.initialCapacity = (NSUInteger)(a.ballast_mb / 64 + 1);
        NSError* err = nil;
        rs = [e.dev newResidencySetWithDescriptor:rd error:&err];
        if (!rs) {
            fprintf(stderr, "FAIL residency set: %s\n", err ? err.localizedDescription.UTF8String : "?");
            return 1;
        }
        for (int mb = 0; mb < a.ballast_mb; mb += 64) {
            id<MTLBuffer> b = [e.dev newBufferWithLength:64ull << 20 options:MTLResourceStorageModePrivate];
            if (!b) break;
            [ballast addObject:b];
            [rs addAllocation:b];
        }
        [rs commit];
        [rs requestResidency];
        [e.q addResidencySet:rs];
        id<MTLCommandBuffer> cb = [e.q commandBuffer]; // touch every page once
        id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
        for (id<MTLBuffer> b in ballast) [bl fillBuffer:b range:NSMakeRange(0, b.length) value:1];
        [bl endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    id<MTLBuffer> fb = [e.dev newBufferWithLength:sizeof(MeshFeedback) options:MTLResourceStorageModeShared];
    memset(fb.contents, 0, sizeof(MeshFeedback));
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                  width:a.rt height:a.rt * 9 / 16 mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModePrivate;
    id<MTLTexture> rt = [e.dev newTextureWithDescriptor:td];
    printf("frame %s: %zu draw instances, %llu patches, %zu pipelines; frames %d, %d command buffers a frame, in flight %s%d, "
           "max_v %u, declared groups %u, ballast %d MiB, ppo %d, raster %d, target %d, encoder per draw %d, payload %s; device "
           "allocated %.0f MiB of %.0f MiB working set\n",
           a.path, draws.size(), (unsigned long long)patches, pipes.size(), a.frames, a.cbs, a.inflight ? "<= " : "unbounded ",
           a.inflight, a.max_v, a.groups, a.ballast_mb, a.ppo, a.raster, a.rt, a.enc_per_draw, a.payload_front ? "front" : "back", e.dev.currentAllocatedSize / 1048576.0,
           e.dev.recommendedMaxWorkingSetSize / 1048576.0);
    dispatch_semaphore_t slots = dispatch_semaphore_create(a.inflight > 0 ? a.inflight : 1 << 20);
    dispatch_group_t all = dispatch_group_create();
    // the completion handlers' state (blocks capture these pointers)
    struct Tally {
        std::mutex mu;
        std::map<std::string, int> errors;
        std::vector<double> gpu_ms;
        std::atomic<int> in_flight{0}, most{0}, failed{0}, ok_cbs{0};
    };
    auto tally = std::make_unique<Tally>();
    Tally* t = tally.get();
    auto& errors = t->errors;
    auto& gpu_ms = t->gpu_ms;
    auto& in_flight = t->in_flight;
    auto& most = t->most;
    auto& failed = t->failed;
    auto& ok_cbs = t->ok_cbs;
    uint32_t scratch_cap = 1u << 16;
    const double t0 = CFAbsoluteTimeGetCurrent();
    for (int frame = 0; frame < a.frames; ++frame) {
        @autoreleasepool {
            const MeshFeedback* f = (const MeshFeedback*)fb.contents;
            const uint32_t ppo = a.ppo > 0 ? uint32_t(a.ppo) : PpoFor(*f, a.groups);
            while (scratch_cap < f->scratch_needed && scratch_cap < (1u << 24)) scratch_cap <<= 1;
            const size_t per = (kMeshScratchHeaderBytes + (size_t)scratch_cap * 2 + 255) & ~size_t(255);
            const size_t n = draws.size();
            for (int c = 0; c < a.cbs; ++c) {
                const size_t lo = n * c / a.cbs, hi = n * (c + 1) / a.cbs;
                if (lo == hi) continue;
                // the draws' scratch: fresh memory each command buffer (the renderer's upload arena)
                id<MTLBuffer> scratch = [e.dev newBufferWithLength:per * (hi - lo) options:MTLResourceStorageModeShared];
                if (!scratch) {
                    fprintf(stderr, "FAIL scratch allocation\n");
                    return 1;
                }
                for (size_t i = 0; i < hi - lo; ++i) memset((uint8_t*)scratch.contents + i * per, 0, kMeshScratchHeaderBytes);
                dispatch_semaphore_wait(slots, DISPATCH_TIME_FOREVER);
                id<MTLCommandBuffer> cb = [e.q commandBuffer];
                MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.colorAttachments[0].texture = rt;
                rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> r = nil;
                for (size_t i = lo; i < hi; ++i) {
                    if (!r) {
                        r = [cb renderCommandEncoderWithDescriptor:rp];
                        [r setCullMode:MTLCullModeNone];
                        [r setObjectBuffer:fb offset:0 atIndex:kMeshFeedbackSlot];
                        [r setMeshBuffer:fb offset:0 atIndex:kMeshFeedbackSlot];
                    }
                    const FrameDraw& d = draws[i];
                    const MeshPipe& mp = pipes[std::make_tuple(d.domain, d.partitioning, d.output)];
                    MeshParams m{};
                    m.domain = d.domain;
                    m.partitioning = d.partitioning;
                    m.output = d.output == kPoints ? kTrianglesCw : d.output;
                    m.patch_count = d.patches;
                    m.patches_per_object = ppo;
                    m.max_v = mp.max_v;
                    m.max_p = MeshMaxPrimitives(mp.max_v);
                    m.scratch_capacity = scratch_cap;
                    m.prestitch_max = kMeshDefaultPrestitchMax;
                    const float place[4] = {Cols(d.patches), d.domain == kTriangle ? 1.0f : 0.0f, 0, 0};
                    [r setRenderPipelineState:mp.pso];
                    if (getenv("MESH_BENCH_TRIVIAL_PIPE")) {
                        const uint32_t tg = getenv("TRIV_GROUPS") ? uint32_t(atoi(getenv("TRIV_GROUPS"))) : 14u;
                        [r setObjectBytes:&tg length:4 atIndex:0];
                        [r setObjectBuffer:fb offset:0 atIndex:1];
                        if (getenv("MESH_BENCH_NO_BINDS")) goto draw;
                    }
                    [r setObjectBytes:&m length:sizeof(m) atIndex:kMeshParamsSlot];
                    [r setMeshBytes:&m length:sizeof(m) atIndex:kMeshParamsSlot];
                    [r setObjectBuffer:factors offset:d.factor_off atIndex:kMeshFactorsSlot];
                    [r setMeshBuffer:factors offset:d.factor_off atIndex:kMeshFactorsSlot];
                    [r setMeshBytes:place length:sizeof(place) atIndex:kPlaceSlot];
                    [r setObjectBuffer:scratch offset:(i - lo) * per atIndex:kMeshScratchSlot];
                    [r setMeshBuffer:scratch offset:(i - lo) * per atIndex:kMeshScratchSlot];
                draw:
                    [r drawMeshThreadgroups:MTLSizeMake(ObjectGroups(d.patches, ppo), 1, 1)
                        threadsPerObjectThreadgroup:MTLSizeMake(kObjectThreads, 1, 1)
                          threadsPerMeshThreadgroup:MTLSizeMake(kMeshThreads, 1, 1)];
                    if (a.enc_per_draw) {
                        [r endEncoding];
                        r = nil;
                    }
                }
                if (r) [r endEncoding];
                dispatch_group_enter(all);
                const int now = ++in_flight;
                for (int m = most.load(); now > m && !most.compare_exchange_weak(m, now);) {}
                [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
                    --t->in_flight;
                    {
                        std::lock_guard<std::mutex> g(t->mu);
                        if (done.status == MTLCommandBufferStatusError) {
                            ++t->failed;
                            NSError* err = done.error;
                            std::string k = err ? std::string(err.localizedDescription.UTF8String) + " (code " +
                                                      std::to_string((long)err.code) + ")"
                                                : "error without NSError";
                            ++t->errors[k];
                        } else {
                            ++t->ok_cbs;
                            t->gpu_ms.push_back((done.GPUEndTime - done.GPUStartTime) * 1000.0);
                        }
                    }
                    dispatch_semaphore_signal(slots);
                    dispatch_group_leave(all);
                }];
                [cb commit];
            }
        }
    }
    dispatch_group_wait(all, DISPATCH_TIME_FOREVER);
    const double wall = (CFAbsoluteTimeGetCurrent() - t0) * 1000.0;
    std::sort(gpu_ms.begin(), gpu_ms.end());
    const MeshFeedback* f = (const MeshFeedback*)fb.contents;
    printf("result: command buffers ok %d failed %d (most in flight %d); GPU ms per command buffer median %.3f p90 %.3f; "
           "wall %.1f ms per frame; most groups per patch %u, dropped patches %u groups %u, scratch needed %u of %u\n",
           ok_cbs.load(), failed.load(), most.load(), gpu_ms.empty() ? 0.0 : gpu_ms[gpu_ms.size() / 2],
           gpu_ms.empty() ? 0.0 : gpu_ms[gpu_ms.size() * 9 / 10], wall / a.frames, f->max_groups_per_patch,
           f->dropped_patches, f->dropped_groups, f->scratch_needed, scratch_cap);
    for (const auto& [k, v] : errors) printf("  error x%d: %s\n", v, k.c_str());
    g_frame_failed += failed.load();
    if (rs) [e.q removeResidencySet:rs];
    return 0;
}

// ---- --trivial: a minimal object + mesh pipeline (no tessellator) with the same shape: does the driver fail
// command buffers of object threadgroups by itself? Env: TRIV_PAYLOAD (payload words, default 1057 as
// kMeshPayloadBytes), TRIV_GROUPS (mesh threadgroups per object threadgroup), TRIV_TG (object threadgroups per draw),
// TRIV_DRAWS (draws per command buffer), TRIV_CBS (command buffers, one in flight), TRIV_TGMEM (object threadgroup
// ushorts, default 1024), TRIV_VERTS (mesh vertices declared, default 128), TRIV_MESHTG (mesh threadgroup floats, 0).
id<MTLRenderPipelineState> TrivialPipeline(const Env& e, std::string* desc) {
    auto env = [](const char* k, int d) { return getenv(k) ? atoi(getenv(k)) : d; };
    const int words = env("TRIV_PAYLOAD", 1057), groups = env("TRIV_GROUPS", 14), tgmem = env("TRIV_TGMEM", 1024),
              verts = env("TRIV_VERTS", 128), meshtg = env("TRIV_MESHTG", 0), ostack = env("TRIV_OSTACK", 0),
              mstack = env("TRIV_MSTACK", 0), zero_every = env("TRIV_ZERO_EVERY", 0), atomics = env("TRIV_ATOMICS", 0);
    // TRIV_SIG: 1 the tessellator object stage's buffers 20-23 declared and read (bisect), 2 only buffer 20 (48-byte
    // constant), 3 only the device buffers 21-23
    const int sigm = env("TRIV_SIG", 0);
    std::string sig, sig_use;
    if (sigm == 1 || sigm == 2) {
        sig += "constant uint4* p20 [[buffer(20)]], ";
        sig_use += " + (p20[1].x > 0xfffffff0u ? 1u : 0u)";
    }
    if (sigm == 1 || sigm == 3) {
        sig += "device atomic_uint* p21 [[buffer(21)]], const device half* p22 [[buffer(22)]], device atomic_uint* p23 [[buffer(23)]], ";
        sig_use += " + (float(p22[tg]) > 60000.0 ? 1u : 0u) + (atomic_load_explicit(&p21[7], memory_order_relaxed) > 0xfffffff0u ? 1u : 0u)"
                   " + (atomic_load_explicit(&p23[3], memory_order_relaxed) > 0xfffffff0u ? 1u : 0u)";
    }
    // a per-thread array indexed by a runtime value: private (stack) memory, as a large spilled state
    auto stack = [](int n, const char* seed) {
        if (!n) return std::string("    const float stk = 0.0;\n");
        const std::string N = std::to_string(n);
        return "    float a[" + N + "];\n    a[0] = float(" + seed + ");\n    for (uint i = 1; i < " + N +
               "u; ++i) a[i] = a[i - 1] * 1.0001 + float(i ^ " + seed + ");\n" +
               "    const float stk = a[(" + seed + " * 7u) % " + N + "u] > 1e30 ? 1.0 : 0.0;\n";
    };
    std::string src = "#include <metal_stdlib>\nusing namespace metal;\n";
    src += "struct Payload { uint w[" + std::to_string(words) + "]; };\n";
    src += "struct V { float4 pos [[position]]; float4 c0; float4 c1; float4 c2; float4 c3; float4 c4; };\n";
    src += "using M = metal::mesh<V, void, " + std::to_string(verts) + ", " + std::to_string(2 * verts) + ", topology::triangle>;\n";
    src += "[[object]] void obj(object_data Payload& p [[payload]], mesh_grid_properties grid, constant uint& groups [[buffer(0)]],\n"
           "    device atomic_uint* fb [[buffer(1)]], " + sig +
           "uint tid [[thread_index_in_threadgroup]], uint tg [[threadgroup_position_in_grid]]) {\n" +
           stack(ostack, "groups") +
           (atomics ? "    atomic_fetch_max_explicit(&fb[0], tid + tg, memory_order_relaxed);\n"
                      "    atomic_fetch_add_explicit(&fb[1], 1u, memory_order_relaxed);\n"
                      "    const uint at = atomic_fetch_add_explicit(&fb[2], 3u, memory_order_relaxed);\n"
                      "    atomic_store_explicit(&fb[4 + (at % 1024u)], tid, memory_order_relaxed);\n" : "") +
           "    threadgroup ushort s[" + std::to_string(tgmem) + "];\n"
           "    for (uint i = tid; i < " + std::to_string(tgmem) + "u; i += 32u) s[i] = ushort(i + tg);\n"
           "    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
           "    for (uint i = tid; i < " + std::to_string(words) + "u; i += 32u) p.w[i] = s[i % " + std::to_string(tgmem) + "u];\n"
           "    const uint n = " + (zero_every ? "(tg % " + std::to_string(zero_every) + "u == 0u) ? 0u : groups" : std::string("groups")) +
           sig_use + ";\n"
           "    if (tid == 0) grid.set_threadgroups_per_grid(uint3(n + uint(stk), 1, 1));\n}\n";
    src += "[[mesh]] void msh(M m, const object_data Payload& p [[payload]], uint tid [[thread_index_in_threadgroup]],\n"
           "    uint tg [[threadgroup_position_in_grid]]) {\n" + stack(mstack, "tg");
    if (meshtg) src += "    threadgroup float t[" + std::to_string(meshtg) + "];\n    t[tid % " + std::to_string(meshtg) + "u] = float(tid);\n    threadgroup_barrier(mem_flags::mem_threadgroup);\n";
    src += "    if (tid == 0) m.set_primitive_count(1);\n"
           "    if (tid < 3) { V v; float k = float(p.w[tg % " + std::to_string(words) + "u] & 1u)" + (meshtg ? " + t[0]" : "") + ";\n"
           "        v.pos = float4(float(tid & 1u) * 0.01, float(tid >> 1) * 0.01, 0.5, 1.0 + k * 0.0 + stk);\n"
           "        v.c0 = v.c1 = v.c2 = v.c3 = v.c4 = float4(k); m.set_vertex(tid, v); m.set_index(tid, tid); }\n}\n";
    src += "fragment float4 frag2(V in [[stage_in]]) { return in.c0; }\n";
    NSError* err = nil;
    id<MTLLibrary> lib = [e.dev newLibraryWithSource:@(src.c_str())
                                             options:getenv("TRIV_OPTS_OURS") ? ps4gnm::ShaderCompileOptions(src.c_str()) : nil
                                               error:&err];
    if (!lib) {
        fprintf(stderr, "FAIL trivial library: %s\n", err.localizedDescription.UTF8String);
        return nil;
    }
    MTLMeshRenderPipelineDescriptor* d = [MTLMeshRenderPipelineDescriptor new];
    d.objectFunction = getenv("TRIV_OBJ_OURS") ? e.k.object : [lib newFunctionWithName:@"obj"]; // bisect: the tessellator's
    d.meshFunction = [lib newFunctionWithName:@"msh"];
    d.fragmentFunction = [lib newFunctionWithName:@"frag2"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    d.payloadMemoryLength = (NSUInteger)words * 4;
    d.maxTotalThreadsPerObjectThreadgroup = 32;
    d.maxTotalThreadsPerMeshThreadgroup = 128;
    if (getenv("TRIV_DECLARE")) d.maxTotalThreadgroupsPerMeshGrid = (NSUInteger)atoi(getenv("TRIV_DECLARE"));
    id<MTLRenderPipelineState> pso = [e.dev newRenderPipelineStateWithMeshDescriptor:d options:MTLPipelineOptionNone
                                                                          reflection:nil error:&err];
    if (!pso) {
        fprintf(stderr, "FAIL trivial pipeline: %s\n", err.localizedDescription.UTF8String);
        return nil;
    }
    char buf[256];
    snprintf(buf, sizeof(buf), "payload %d words, %d mesh groups per object threadgroup, object tg mem %d ushorts, %d vertices, "
             "mesh tg floats %d, stack floats object %d mesh %d, zero-group threadgroup every %d, atomics %d, our object %d, our "
             "options %d, declared %s",
             words, groups, tgmem, verts, meshtg, ostack, mstack, zero_every, atomics, getenv("TRIV_OBJ_OURS") != nullptr,
             getenv("TRIV_OPTS_OURS") != nullptr,
             getenv("TRIV_DECLARE") ? getenv("TRIV_DECLARE") : "-");
    *desc = buf;
    return pso;
}

int Trivial(const Env& e) {
    auto env = [](const char* k, int d) { return getenv(k) ? atoi(getenv(k)) : d; };
    const int groups = env("TRIV_GROUPS", 14), tgs = env("TRIV_TG", 2), draws = env("TRIV_DRAWS", 32), cbs = env("TRIV_CBS", 200);
    std::string desc;
    id<MTLRenderPipelineState> pso = TrivialPipeline(e, &desc);
    if (!pso) return 1;
    id<MTLTexture> rt = Target(e.dev);
    id<MTLBuffer> fbuf = [e.dev newBufferWithLength:4096 * 4 options:MTLResourceStorageModeShared];
    int ok = 0, failed = 0;
    std::string why;
    for (int c = 0; c < cbs; ++c) {
        @autoreleasepool {
            id<MTLCommandBuffer> cb = [e.q commandBuffer];
            MTLRenderPassDescriptor* rp = Pass(rt);
            id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:rp];
            [r setRenderPipelineState:pso];
            const uint32_t g = (uint32_t)groups;
            [r setObjectBytes:&g length:4 atIndex:0];
            [r setObjectBuffer:fbuf offset:0 atIndex:1];
            for (int k = 0; k < draws; ++k)
                [r drawMeshThreadgroups:MTLSizeMake(tgs, 1, 1) threadsPerObjectThreadgroup:MTLSizeMake(32, 1, 1)
                    threadsPerMeshThreadgroup:MTLSizeMake(128, 1, 1)];
            [r endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.error) {
                ++failed;
                why = cb.error.localizedDescription.UTF8String;
            } else {
                ++ok;
            }
        }
    }
    printf("trivial: %s; %d object threadgroups x %d draws per command buffer: command buffers ok %d failed %d%s%s\n",
           desc.c_str(), tgs, draws, ok, failed, failed ? ": " : "", why.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        Env e;
        e.dev = MTLCreateSystemDefaultDevice();
        if (!e.dev) {
            printf("no Metal device\n");
            return 77;
        }
        std::string why;
        if (!MakeKernels(e.dev, &e.k, &why) || !e.k.object) {
            fprintf(stderr, "FAIL kernels: %s\n", why.c_str());
            return 1;
        }
        e.q = [e.dev newCommandQueue];
        NSError* err = nil;
        id<MTLLibrary> fl = [e.dev newLibraryWithSource:@(kFrag) options:nil error:&err];
        e.frag = [fl newFunctionWithName:@"frag"];
        if (!e.frag) {
            fprintf(stderr, "FAIL fragment: %s\n", err.localizedDescription.UTF8String);
            return 1;
        }
        std::vector<const char*> real;
        bool bench = false;
        int draws = 12, patches = 19;
        FrameBenchArgs fa;
        for (int i = 1; i < argc; ++i) {
            if (!strcmp(argv[i], "--bench")) bench = true;
            else if (!strcmp(argv[i], "--draws") && i + 1 < argc) draws = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--patches") && i + 1 < argc) patches = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--ds") && i + 1 < argc) real.push_back(argv[++i]);
            else if (!strcmp(argv[i], "--frame") && i + 1 < argc) fa.path = argv[++i];
            else if (!strcmp(argv[i], "--frames") && i + 1 < argc) fa.frames = std::max(1, atoi(argv[++i]));
            else if (!strcmp(argv[i], "--cbs") && i + 1 < argc) fa.cbs = std::max(1, atoi(argv[++i]));
            else if (!strcmp(argv[i], "--inflight") && i + 1 < argc) fa.inflight = std::max(0, atoi(argv[++i]));
            else if (!strcmp(argv[i], "--max-v") && i + 1 < argc) fa.max_v = uint32_t(atoi(argv[++i]));
            else if (!strcmp(argv[i], "--groups") && i + 1 < argc) fa.groups = uint32_t(atoi(argv[++i]));
            else if (!strcmp(argv[i], "--ballast") && i + 1 < argc) fa.ballast_mb = std::max(0, atoi(argv[++i]));
            else if (!strcmp(argv[i], "--ppo") && i + 1 < argc) fa.ppo = std::max(0, atoi(argv[++i]));
            else if (!strcmp(argv[i], "--first") && i + 1 < argc) fa.draws = std::max(0, atoi(argv[++i]));
            else if (!strcmp(argv[i], "--no-raster")) fa.raster = false;
            else if (!strcmp(argv[i], "--rt") && i + 1 < argc) fa.rt = std::max(16, atoi(argv[++i]));
            else if (!strcmp(argv[i], "--enc-per-draw")) fa.enc_per_draw = true;
            else if (!strcmp(argv[i], "--only-culled")) fa.culled = 1;
            else if (!strcmp(argv[i], "--only") && i + 1 < argc) fa.only = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--scan")) fa.scan = true;
            else if (!strcmp(argv[i], "--payload-front")) fa.payload_front = true;
            else if (!strcmp(argv[i], "--no-culled")) fa.culled = 2;
            else if (!strcmp(argv[i], "--factors") && i + 1 < argc) { // comma separated
                g_bench_factors.clear();
                for (char* t = strtok(argv[++i], ","); t; t = strtok(nullptr, ",")) g_bench_factors.push_back((float)atof(t));
            }
        }
        for (int i = 1; i < argc; ++i) {
            if (!strcmp(argv[i], "--trivial")) return Trivial(e);
            if (!strcmp(argv[i], "--kernel-source")) { // the kernels' MSL (bisect inputs for MESH_BENCH_OBJECT)
                fputs(KernelSource(), stdout);
                return 0;
            }
        }
        if (fa.path) return FrameBench(e, fa);
        if (bench) return Bench(e, draws, patches);
        int failures = 0;
        if (!real.empty()) {
            for (const char* p : real) failures += RealDs(e, p);
            return failures ? 1 : 0;
        }
        ps4gnm::Metal4Backend m4;
        std::string m4_why;
        const bool have_m4 = m4.Init(e.dev, &m4_why);
        if (!have_m4) printf("Metal 4 part skipped: %s\n", m4_why.c_str());

        // PS4_GNM_MESH_PAYLOAD: parse, GPU gate, and the two layouts' text
        {
            int bad = 0;
            bad += ParseMeshPayload(nullptr) != MeshPayload::Auto; // default: auto
            bad += ParseMeshPayload("") != MeshPayload::Auto;
            bad += ParseMeshPayload("back") != MeshPayload::Back;
            bad += ParseMeshPayload("front") != MeshPayload::Front;
            bad += ParseMeshPayload("auto") != MeshPayload::Auto;
            bad += ParseMeshPayload("Front") != MeshPayload::Auto; // unknown: the default
            bad += ParseMeshPayload("1") != MeshPayload::Auto;
            // the default's family gate: front only on Apple7 without Apple9 (M1/M2)
            bad += !MeshPayloadFront(ParseMeshPayload(nullptr), true, false); // M1/M2
            bad += MeshPayloadFront(ParseMeshPayload(nullptr), true, true);   // M3, M4, M5
            bad += MeshPayloadFront(ParseMeshPayload(nullptr), false, false); // not Apple7
            bad += MeshPayloadFront(ParseMeshPayload("back"), true, false);   // back forces back on M1/M2
            bad += MeshPayloadFront(MeshPayload::Back, true, false);
            bad += !MeshPayloadFront(MeshPayload::Front, true, true);
            bad += !MeshPayloadFront(MeshPayload::Front, false, false);
            bad += !MeshPayloadFront(MeshPayload::Auto, true, false);  // M1/M2
            bad += MeshPayloadFront(MeshPayload::Auto, true, true);    // M3 and later
            bad += MeshPayloadFront(MeshPayload::Auto, false, false);  // not Apple
            const std::string back = KernelSource(false), front = KernelSource(true);
            const std::string order_back = "    uint entries[kMaxMeshGroups];\n    uint scratch[32];\n";
            const std::string order_front = "    uint scratch[32];\n    uint entries[kMaxMeshGroups];\n";
            bad += back.find(order_back) == std::string::npos || back.find(order_front) != std::string::npos;
            bad += front.find(order_front) == std::string::npos || front.find(order_back) != std::string::npos;
            bad += back.size() != front.size();
            std::string mb, mf, w;
            MeshConfig c0, c1;
            c1.payload_front = true;
            bad += !MakeMeshSource(PullDs(0, false), c0, &mb, &w) || !MakeMeshSource(PullDs(0, false), c1, &mf, &w);
            bad += mb.find(order_back) == std::string::npos || mf.find(order_front) == std::string::npos;
            printf("%s mesh payload layouts (parse, gate, kernel and mesh text)\n", bad ? "FAIL" : "ok");
            failures += bad;
        }

        // MakeMeshSource refuses what the mesh stage cannot run
        {
            std::string out, w;
            MeshConfig pts;
            pts.output = kPoints;
            const bool a = MakeMeshSource(PullDs(0, false), pts, &out, &w);
            const bool b = MakeMeshSource("vertex float4 main0()\n{\n    return 0;\n}\n", MeshConfig{}, &out, &w);
            std::string clash = PullDs(0, false);
            clash.replace(clash.find("[[buffer(3)]]"), 13, "[[buffer(21)]]");
            const bool c = MakeMeshSource(clash, MeshConfig{}, &out, &w);
            printf("%s mesh source refusals (points, not a pull variant, slot clash)\n", !a && !b && !c ? "ok" : "FAIL");
            if (a || b || c) failures++;
        }

        const std::string ds = PullDs(0, false);
        id<MTLRenderPipelineState> pull = PullPipeline(e, ds);
        if (!pull) return 1;
        Env ef = e; // the payload's front layout (PS4_GNM_MESH_PAYLOAD=front): its own object function
        if (!MakeKernels(e.dev, &ef.k, &why, true)) {
            fprintf(stderr, "FAIL kernels (payload front): %s\n", why.c_str());
            return 1;
        }
        for (int front = 0; front < 2; ++front)
        for (const Case& c : Cases()) {
            const Env& le = front ? ef : e;
            MeshConfig cfg;
            cfg.domain = c.domain;
            cfg.partitioning = c.partitioning;
            cfg.output = c.output;
            cfg.capture = true;
            cfg.payload_front = front != 0;
            if (front) printf("payload front: ");
            const MeshPipe mp = MakeMeshPipe(le, ds, cfg, e.frag, &why);
            if (!mp.pso) {
                printf("FAIL %s: %s\n", c.name, why.c_str());
                failures++;
                continue;
            }
            // the object stage pre-stitches all, none, the small patches, or runs out of scratch
            // (those threadgroups stitch in the mesh stage)
            const Prestitch modes[4] = {{kMeshDefaultPrestitchMax, 1u << 26, "pre-stitch default"},
                                        {0, 1u << 26, "no pre-stitch"},
                                        {40, 1u << 26, "pre-stitch <= 40 triangles"},
                                        {kMeshDefaultPrestitchMax, 300, "scratch of 300"}};
            for (const Prestitch& pre : modes) failures += CompareCase(le, have_m4 ? &m4 : nullptr, c, ds, mp, pull, pre);
        }
        // large outputs: fewer points per mesh threadgroup; an instance index argument
        {
            const std::string big = PullDs(12, true);
            id<MTLRenderPipelineState> bpull = PullPipeline(e, big);
            if (!bpull) return 1;
            for (const Case& c : Cases()) {
                if (c.partitioning != kFractionalEven || c.output != kTrianglesCcw) continue;
                MeshConfig cfg;
                cfg.domain = c.domain;
                cfg.partitioning = c.partitioning;
                cfg.output = c.output;
                cfg.capture = true;
                const MeshPipe mp = MakeMeshPipe(e, big, cfg, e.frag, &why);
                if (!mp.pso || mp.max_v >= kMeshMaxVertices) {
                    printf("FAIL %s (13 outputs): %s (max_v %u)\n", c.name, mp.pso ? "max_v not lowered" : why.c_str(),
                           mp.max_v);
                    failures++;
                    continue;
                }
                failures += CompareCase(e, nullptr, c, big, mp, bpull, Prestitch{});
            }
        }
        printf("%s\n", failures ? "FAILED" : "all ok");
        return failures ? 1 : 0;
    }
}
