// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
//
// Compute tessellator: the D3D11 fixed-function tessellator (which GCN implements) as Metal
// compute kernels, for backends without hardware tessellation (Metal 4 has none). The kernels
// are a port of Microsoft's D3D11 tessellator reference (CHWTessellator, see the MIT notice in
// ps4_gnm_tessellator.mm).
//
// Per tessellated draw (one HS instance), after the HS wrote its factors:
//   1. ps4_tess_count   one thread per patch: domain point and index count       -> counts
//   2. ps4_tess_offsets one thread: per-patch bases (patches past the capacity are dropped and
//                     reported), the indexed indirect draw arguments            -> offsets, result,
//                     and the needs (atomic max)                                -> feedback
//   3. ps4_tess_emit    one thread per patch: domain points and indices           -> points, indices
// with a dispatch barrier between them, then an indexed indirect draw of `result.draw` over
// `indices` (uint32) with the pull variant of the domain shader, which reads
// points[vertex_id] = (u, v, w, as_type<float>(patch)) (quads: w = 0).
//
// Mesh tessellator (PS4_GNM_TESS=mesh; object + mesh stages, no patch draws needed): per draw one
// object + mesh draw replaces count / offsets / emit and the indirect draw.
//   object stage  ps4_tess_object, one thread per patch (kObjectThreads patches per threadgroup at
//                 most): the patch's factors processed as the tessellator does, its units (one
//                 stitch each: an edge of a ring, the center) packed in order into mesh threadgroups
//                 of at most max_v points and MeshMaxPrimitives(max_v) triangles -> the payload;
//                 a patch of at most prestitch_max triangles also stitched (point indices of the
//                 patch, storage order) into the draw's scratch
//   mesh stage    the domain shader's mesh function (MakeMeshSource, from its pull variant): the
//                 threadgroup's triangles (read from the scratch, or else each thread stitches every
//                 kMeshThreads-th unit, only the triangles in the threadgroup's range kept), its
//                 points numbered locally (a hash),
//                 each point placed (closed form, the tessellator's own fixed point math) and run
//                 through the domain shader once; triangles out in the tessellator's order and winding.
// Culled patches (a zero / NaN edge factor) make no threadgroup. The output is the compute
// tessellator's: the same domain points bit for bit, the same triangles (tests/gnm_metal_test/
// mesh_tessellator.mm). Points output (point mode) is not supported (MakeMeshSource fails).
#ifndef PS4_GNM_TESSELLATOR_H
#define PS4_GNM_TESSELLATOR_H

#import <Metal/Metal.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ps4gnm_tess {

// Buffer slots of the kernels.
enum : uint32_t {
    kParamsSlot = 0,  // Params (bytes)
    kFactorsSlot = 1, // the HS's MTLTriangleTessellationFactorsHalf / MTLQuadTessellationFactorsHalf per patch
    kCountsSlot = 2,  // uint2 per patch: points, indices
    kOffsetsSlot = 3, // uint2 per patch: point base, index base (0xffffffff: dropped)
    kResultSlot = 4,  // Result
    kPointsSlot = 5,  // float4 per domain point
    kIndicesSlot = 6, // uint32 per index (point indices, the draw's base already added)
    kFeedbackSlot = 7, // Feedback, kept across draws: the largest needs seen (atomic max)
};

enum Domain : uint32_t { kTriangle = 0, kQuad = 1 };
// D3D11_TESSELLATOR_PARTITIONING
enum Partitioning : uint32_t { kInteger = 0, kPow2 = 1, kFractionalOdd = 2, kFractionalEven = 3 };
// D3D11_TESSELLATOR_OUTPUT_PRIMITIVE (lines only exist for isolines, which Metal cannot run)
enum Output : uint32_t { kPoints = 0, kTrianglesCw = 2, kTrianglesCcw = 3 };

// Threads of the one threadgroup of ps4_tess_offsets (at most; its threadgroup arrays hold 1024).
constexpr uint32_t kOffsetsThreads = 1024;
// The threadgroup width for ps4_tess_offsets over patch_count patches.
inline uint32_t OffsetsThreads(uint32_t patch_count, uint32_t pso_max) {
    uint32_t n = 32;
    while (n < patch_count && n < kOffsetsThreads) n <<= 1;
    return n < pso_max ? n : pso_max;
}

// The most points / indices one patch can produce (D3D11 MAX_POINT_COUNT / MAX_INDEX_COUNT).
constexpr uint32_t kMaxPointsPerPatch = 65 * 65;
constexpr uint32_t kMaxIndicesPerPatch = 64 * 64 * 2 * 3;

// One capacity (points or indices) of a compute tessellation, per pipeline, never shrinking but once.
// have: the capacity so far (0: none yet); need: the most one draw of the pipeline needed so far (the GPU-written
// Feedback; 0 = not reported yet); lo / hi: the floor and ceiling (lo is the default floor, e.g. 64 Ki points).
// Without fit: the power of two from max(have, lo) up to need. With fit (PS4_GNM_TESS_FIT=1), once a need was
// reported: twice the need rounded up to a power of two, at least fit_lo; the default floor taken before the first
// report is given up once (*fitted turns true), then the capacity only grows again. Spider-Man's tessellated draws
// need ~3 triangles per patch, so the 64 Ki points + 256 Ki indices floor held ~2 MiB per draw instance (~200 MiB of
// upload arena a frame) for a few KiB used.
inline uint32_t FitCapacity(uint32_t have, uint32_t need, uint32_t lo, uint32_t hi, bool fit, uint32_t fit_lo,
                            bool* fitted) {
    auto pow2_up = [hi](uint64_t v, uint32_t from) {
        uint64_t c = from;
        while (c < v && c < hi) c <<= 1;
        return (uint32_t)(c < hi ? c : hi);
    };
    if (!fit || need == 0) {
        if (fit && *fitted) return have; // (a pipeline whose feedback was reset: keep what it had)
        return pow2_up(need, have > lo ? have : lo);
    }
    const uint32_t want = pow2_up((uint64_t)need * 2, fit_lo);
    if (!*fitted) {
        *fitted = true;
        return want; // the one shrink from the default floor
    }
    return want > have ? want : have;
}

struct Params {
    uint32_t domain;         // Domain
    uint32_t partitioning;   // Partitioning
    uint32_t output;         // Output
    uint32_t patch_count;
    uint32_t point_capacity; // float4s at kPointsSlot
    uint32_t index_capacity; // uint32s at kIndicesSlot
    uint32_t base_instance;  // the draw's base instance
    uint32_t pad;
};

struct Result {
    uint32_t draw[5];        // MTLDrawIndexedPrimitivesIndirectArguments
    uint32_t dropped;        // patches that did not fit the capacities
    uint32_t needed_points;  // what all patches need
    uint32_t needed_indices;
};

// What the draws of one pipeline needed at most: the caller grows its capacities from it.
struct Feedback {
    uint32_t max_points;
    uint32_t max_indices;
};

struct Kernels {
    id<MTLComputePipelineState> count = nil;
    id<MTLComputePipelineState> offsets = nil;
    id<MTLComputePipelineState> emit = nil;
    // PS4_GNM_TESS_MULTI (ps4_gnm_tess_multi.h): the same over a table of draws' jobs (buffer 0 jobs, 1 header)
    id<MTLComputePipelineState> count_multi = nil;
    id<MTLComputePipelineState> offsets_multi = nil;
    id<MTLComputePipelineState> emit_multi = nil;
    id<MTLFunction> object = nil; // the mesh tessellator's object function
};

// ---- mesh tessellator
// Buffer slots of the object and mesh stages (the mesh stage's other slots are the domain shader's).
enum : uint32_t {
    kMeshParamsSlot = 20,   // MeshParams (bytes)
    kMeshFeedbackSlot = 21, // MeshFeedback, kept across draws (atomics)
    kMeshFactorsSlot = 22,  // the HS's factors, as kFactorsSlot
    kMeshScratchSlot = 23,  // the pre-stitch scratch of the draw (kMeshScratchHeaderBytes, then ushorts)
};
constexpr uint32_t kObjectThreads = 32;  // threads per object threadgroup (one SIMD group)
constexpr uint32_t kMeshThreads = 128;   // threads per mesh threadgroup
constexpr uint32_t kMaxMeshGroups = 1024; // mesh threadgroups per object threadgroup (Metal's limit)

struct MeshParams {
    uint32_t domain;
    uint32_t partitioning;
    uint32_t output;
    uint32_t patch_count;
    uint32_t patches_per_object; // PatchesPerObject
    uint32_t max_v;              // the mesh function's MeshConfig::max_v
    uint32_t max_p;              // MeshMaxPrimitives(max_v)
    uint32_t base_instance;
    uint32_t scratch_capacity; // point indices (ushorts) after the scratch's header
    uint32_t prestitch_max;    // patches of at most this many triangles are pre-stitched (0: none)
    uint32_t pad[2];
};

// The scratch's header: a counter the object stage bumps (zero before the draw), padding.
constexpr uint32_t kMeshScratchHeaderBytes = 16;
// Pre-stitch (PS4_GNM_MESH_PRESTITCH overrides): the object stage stitches the triangles of patches
// with at most this many (one thread per patch, its connectivity walked once) into the draw's
// scratch, and their mesh threadgroups read them; other patches (and threadgroups whose patches did
// not fit the scratch) are stitched by the mesh threadgroups' threads (each walks the patch's
// connectivity, stitching every kMeshThreads-th unit). Bench (mesh_tessellator --bench, 11 draws x
// 27 patches): pre-stitching is 4-9x faster at every factor (the mesh stage's walk, once per mesh
// threadgroup, kept few threadgroups in flight), so the default is every patch (64 x 64 x 2).
constexpr uint32_t kMeshDefaultPrestitchMax = 8192;

struct MeshFeedback {
    uint32_t max_groups_per_patch; // atomic max over the draws
    uint32_t dropped_patches;      // patches whose groups did not fit an object threadgroup's payload
    uint32_t dropped_groups;       // mesh threadgroups over max_v points (the packing's bound failed)
    uint32_t triangles;            // statistics (wrap): triangles, patches, mesh threadgroups
    uint32_t patches;
    uint32_t groups;
    uint32_t scratch_needed; // atomic max over the draws: scratch ushorts one draw's pre-stitch needed
    uint32_t pad;
};

// The payload's bytes (MTLMeshRenderPipelineDescriptor.payloadMemoryLength).
constexpr uint32_t kMeshPayloadBytes = 4 + 4 * kMaxMeshGroups + 4 * kObjectThreads;

// The most points one mesh threadgroup holds: Metal limits a mesh threadgroup's vertices to 256 and
// their bytes to 32 KiB, so a domain shader with large outputs gets 128 or 64 (the caller tries
// kMeshMaxVertices first and halves while the pipeline is refused).
constexpr uint32_t kMeshMaxVertices = 256;
// The renderer's start (PS4_GNM_MESH_MAX_V overrides): smaller threadgroups run more at once per core.
constexpr uint32_t kMeshDefaultMaxVertices = 128; // bench (mesh_tessellator --bench): best of 64..256 at factors 1..64
inline uint32_t MeshMaxPrimitives(uint32_t max_v) { return 2 * max_v; }

struct MeshConfig {
    uint32_t domain = kTriangle;
    uint32_t partitioning = kInteger;
    uint32_t output = kTrianglesCw;
    uint32_t max_v = kMeshMaxVertices;
    // tests: every triangle's domain points (MeshPoint, float4 x 3) to buffer(26) at an index
    // from the atomic counter buffer(25)[0], while below buffer(25)[1]
    bool capture = false;
    // the payload's per-patch scratch offsets before its mesh threadgroup entries (MeshPayloadFront):
    // must match the object function's (MakeKernels payload_front)
    bool payload_front = false;
};

// PS4_GNM_MESH_PAYLOAD: the layout of the mesh tessellator's payload (object stage -> mesh stage).
// back: {first_patch, entries[1024], scratch[32]}, as before. front: {first_patch, scratch[32],
// entries[1024]}. On M1/M2 (GPU family Apple7 without Apple9) the object stage's per-thread stores to the
// payload's tail fail command buffers with "Insufficient Memory" (kIOGPUCommandBufferCallbackErrorOutOfMemory),
// more often the more object threadgroups a draw has (mesh_tessellator --frame/--scan on the M2: 50 % of
// command buffers of 32 real draws; 0 with front). auto (default; unset, empty or unknown): front on M1/M2,
// back elsewhere, so M3 and later keep the old text byte for byte.
enum class MeshPayload { Back, Front, Auto };
inline MeshPayload ParseMeshPayload(const char* text) {
    if (!text || !*text) return MeshPayload::Auto;
    const std::string t = text;
    return t == "front" ? MeshPayload::Front : t == "back" ? MeshPayload::Back : MeshPayload::Auto;
}
// apple7 = supportsFamily(MTLGPUFamilyApple7), apple9 = supportsFamily(MTLGPUFamilyApple9).
inline bool MeshPayloadFront(MeshPayload p, bool apple7, bool apple9) {
    return p == MeshPayload::Front || (p == MeshPayload::Auto && apple7 && !apple9);
}

// The mesh function `main0` (with the tessellator) from the pull variant of a domain shader
// (gcn_tess_shader_set.vs_pull_msl after the renderer's own text passes): its entry point becomes
// spvTessDS(arguments, domain point), which the mesh function calls once per local point. The
// mesh function binds the domain shader's resources at their slots (bound for the vertex stage:
// Metal 4 shares the vertex stage's argument table with the object and mesh stages) and the
// kMesh*Slot buffers. MeshConfig::capture: buffers 25 (counter, capacity) and 26 (points). False (why): the shader cannot run as a mesh function (point output, a
// vertex-only input, a clash with the kMesh*Slot slots).
bool MakeMeshSource(const std::string& ds_pull, const MeshConfig& cfg, std::string* out, std::string* why);

// Patches per object threadgroup so that the most mesh threadgroups one patch needed so far fit
// the payload (kObjectThreads, halved as needed, at least 1).
uint32_t PatchesPerObject(const MeshFeedback& fb);

// The kernels' MSL, with the object function (for tests and diagnostics); payload_front: MeshConfig::payload_front.
const char* KernelSource(bool payload_front = false);
// Compiles the kernels (IEEE float math: the reference's clamps rely on NaN semantics).
bool MakeKernels(id<MTLDevice> device, Kernels* out, std::string* why, bool payload_front = false);

} // namespace ps4gnm_tess

#endif
