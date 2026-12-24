// SPDX-License-Identifier: GPL-2.0-or-later
//
// PS4_GNM_TESS_MULTI (ps4_gnm_tess_multi.h): the compute tessellator's kernels of many draw instances as one count,
// one offsets and one emit dispatch must write the same bytes as the per-draw kernels. Both run through
// Metal4Backend as the renderer runs them with PS4_GNM_TESS_BATCH=1 + PS4_GNM_TESS_BATCH_KERNELS=1: per draw a
// deferred group whose "HS" (a copy kernel standing in for it) writes the draw's factors, then either the three
// per-draw kernels in the group (the reference) or a DeferTessJob (the batch's jobs run at the flush). The outputs of
// every draw (counts, offsets, result, every point and index slot) and every pipeline's feedback are compared byte
// for byte; a third arm hands each job over outside a group (RunTessJob, at once).
//
//   tess_multi                synthetic draws: both domains, all partitionings, cw / ccw / points, culled and NaN
//                             factors, factors over 64, patches from 0 to 1500 (more than one scan run per thread),
//                             capacities that drop patches, pipelines shared by several draws; flushes every 1, 7, 40
//                             groups and once per round
//   tess_multi --replay FILE  the draw instances of a frame captured with PS4_GNM_TESS_DUMP=FILE (real inputs); also
//                             checks that the reference reproduces what the game's kernels wrote (counts, offsets,
//                             result)
// Exit 77: no Metal 4.
#import <Metal/Metal.h>

#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "ps4_gnm_backend_metal4.h"
#include "ps4_gnm_tess_multi.h"
#include "ps4_gnm_tessellator.h"

using namespace ps4gnm_tess;

namespace {

const char* const kHsStandIn = R"MSL(
#include <metal_stdlib>
using namespace metal;
// the HS stand-in: writes the draw's factors (n words) as an HS writes them
kernel void hs_copy(const device uint* src [[buffer(0)]], device uint* dst [[buffer(1)]], constant uint& n [[buffer(2)]],
                    uint id [[thread_position_in_grid]]) {
    if (id < n) dst[id] = src[id];
}
)MSL";

struct Draw {
    MultiParams p{};
    uint32_t feedback_id = 0;
    std::vector<uint8_t> factors; // patch_count * (tri 8 | quad 12) bytes
    // captured outputs (replay): what the game's kernels wrote
    std::vector<uint8_t> counts, offsets, result;
};

uint32_t FactorBytes(const MultiParams& p) { return p.patch_count * (p.domain == kQuad ? 12u : 8u); }
size_t Up(size_t n) { return (n + 255) & ~size_t(255); }

void Done(void* ctx, const ps4gnm::GnmCompletion& c) { static_cast<std::atomic<int>*>(ctx)->store(c.failed ? -1 : 1); }

// One arm's buffers for a round of draws: one shared buffer, sub-allocated
struct Arena {
    id<MTLBuffer> buf = nil;
    struct Slot {
        size_t src, factors, counts, offsets, result, points, indices;
    };
    std::vector<Slot> slots;
    size_t feedback = 0, size = 0;
    void Plan(const std::vector<const Draw*>& ds, uint32_t feedbacks) {
        size_t at = 0;
        slots.clear();
        for (const Draw* d : ds) {
            Slot s;
            const size_t fb = Up(std::max<size_t>(FactorBytes(d->p), 4));
            s.src = at, at += fb;
            s.factors = at, at += fb;
            s.counts = at, at += Up(std::max<size_t>((size_t)d->p.patch_count * 8, 8));
            s.offsets = at, at += Up(std::max<size_t>((size_t)d->p.patch_count * 8, 8));
            s.result = at, at += Up(sizeof(Result));
            s.points = at, at += Up((size_t)d->p.point_capacity * 16);
            s.indices = at, at += Up((size_t)d->p.index_capacity * 4);
            slots.push_back(s);
        }
        feedback = at, at += Up((size_t)feedbacks * sizeof(Feedback));
        size = at;
    }
    bool Make(id<MTLDevice> dev, ps4gnm::Metal4Backend& be, const std::vector<const Draw*>& ds) {
        buf = [dev newBufferWithLength:size options:MTLResourceStorageModeShared];
        if (!buf) return false;
        uint8_t* b = (uint8_t*)buf.contents;
        memset(b, 0xCD, size);
        memset(b + feedback, 0, size - feedback);
        for (size_t i = 0; i < ds.size(); ++i) memcpy(b + slots[i].src, ds[i]->factors.data(), ds[i]->factors.size());
        be.MakeResident(buf, ps4gnm::GnmResidencyClass::Builtin);
        return true;
    }
};

enum class Arm { Reference, Multi, Immediate };

// Runs one round of draws through the backend; flush_every: DeferFlush after that many groups (0: at the end only)
bool RunArm(ps4gnm::Metal4Backend& be, const Kernels& k, id<MTLComputePipelineState> hs, Arm arm,
            const std::vector<const Draw*>& ds, uint32_t feedbacks, size_t flush_every, Arena& a) {
    using namespace ps4gnm;
    static uint64_t seq = 0;
    a.Plan(ds, feedbacks);
    if (!a.Make(be.Device(), be, ds)) return false;
    const uint64_t base = a.buf.gpuAddress;
    be.BeginCmd(GnmCmdTarget::Main, @"tess_multi", false);
    be.UseTarget(GnmCmdTarget::Main);
    be.BeginCompute(false);
    for (size_t i = 0; i < ds.size(); ++i) {
        const Draw& d = *ds[i];
        const Arena::Slot& s = a.slots[i];
        const size_t fb_off = a.feedback + (size_t)d.feedback_id * sizeof(Feedback);
        const bool group = arm != Arm::Immediate && be.DeferBegin();
        if (arm != Arm::Immediate && !group) {
            fprintf(stderr, "FAIL DeferBegin refused\n");
            return false;
        }
        be.Barrier(kGnmStageDispatch, kGnmStageDispatch, kGnmScopeBuffers); // after the LS (phase 1 = the HS)
        const uint32_t words = FactorBytes(d.p) / 4;
        be.SetComputePipeline(hs);
        be.BindBuffer(GnmStage::Compute, 0, a.buf, s.src);
        be.BindBuffer(GnmStage::Compute, 1, a.buf, s.factors);
        be.BindBytes(GnmStage::Compute, 2, &words, sizeof(words));
        if (words) be.DispatchThreads(MTLSizeMake(words, 1, 1), MTLSizeMake(64, 1, 1));
        if (arm == Arm::Reference) { // ps4_gnm_draw.mm's per-draw kernels
            Params tp;
            memcpy(&tp, &d.p, sizeof(tp));
            be.Barrier(kGnmStageDispatch, kGnmStageDispatch, kGnmScopeBuffers);
            be.BindBytes(GnmStage::Compute, kParamsSlot, &tp, sizeof(tp));
            be.BindBuffer(GnmStage::Compute, kFactorsSlot, a.buf, s.factors);
            be.BindBuffer(GnmStage::Compute, kCountsSlot, a.buf, s.counts);
            be.BindBuffer(GnmStage::Compute, kOffsetsSlot, a.buf, s.offsets);
            be.BindBuffer(GnmStage::Compute, kResultSlot, a.buf, s.result);
            be.BindBuffer(GnmStage::Compute, kPointsSlot, a.buf, s.points);
            be.BindBuffer(GnmStage::Compute, kIndicesSlot, a.buf, s.indices);
            be.BindBuffer(GnmStage::Compute, kFeedbackSlot, a.buf, fb_off);
            be.SetComputePipeline(k.count);
            if (d.p.patch_count) be.DispatchThreads(MTLSizeMake(d.p.patch_count, 1, 1), MTLSizeMake(64, 1, 1));
            be.Barrier(kGnmStageDispatch, kGnmStageDispatch, kGnmScopeBuffers);
            be.SetComputePipeline(k.offsets);
            const uint32_t scan = OffsetsThreads(d.p.patch_count, (uint32_t)k.offsets.maxTotalThreadsPerThreadgroup);
            be.DispatchThreads(MTLSizeMake(scan, 1, 1), MTLSizeMake(scan, 1, 1));
            be.Barrier(kGnmStageDispatch, kGnmStageDispatch, kGnmScopeBuffers);
            be.SetComputePipeline(k.emit);
            if (d.p.patch_count) be.DispatchThreads(MTLSizeMake(d.p.patch_count, 1, 1), MTLSizeMake(64, 1, 1));
        } else {
            GnmBackend::TessJobCmd c{};
            c.job.p = d.p;
            c.job.factors = base + s.factors;
            c.job.counts = base + s.counts;
            c.job.offsets = base + s.offsets;
            c.job.result = base + s.result;
            c.job.points = base + s.points;
            c.job.indices = base + s.indices;
            c.job.feedback = base + fb_off;
            c.offsets_tg = OffsetsThreads(d.p.patch_count, (uint32_t)k.offsets_multi.maxTotalThreadsPerThreadgroup);
            c.pso[0] = (__bridge void*)k.count_multi;
            c.pso[1] = (__bridge void*)k.offsets_multi;
            c.pso[2] = (__bridge void*)k.emit_multi;
            be.DeferTessJob(c);
        }
        if (group) be.DeferEnd();
        if (flush_every && (i + 1) % flush_every == 0) be.DeferFlush();
    }
    be.EndEncoder();
    std::atomic<int> done{0};
    be.Commit(++seq, Done, &done);
    for (int i = 0; i < 20000 && !done.load(); ++i) usleep(1000);
    be.Evict(a.buf, seq);
    if (done.load() != 1) {
        fprintf(stderr, "FAIL command buffer %s\n", done.load() ? "failed" : "did not complete");
        return false;
    }
    return true;
}

struct Tally {
    uint64_t draws = 0, bytes = 0, differ = 0, captured_differ = 0, patches = 0, dropped_draws = 0, indices = 0;
};

// ref vs other: every output byte of every draw, the feedback; captured: the game's outputs vs ref
bool Compare(const char* what, const std::vector<const Draw*>& ds, uint32_t feedbacks, const Arena& ref,
             const Arena& other, bool captured, Tally* t) {
    const uint8_t* r = (const uint8_t*)ref.buf.contents;
    const uint8_t* o = (const uint8_t*)other.buf.contents;
    bool ok = true;
    int told = 0;
    for (size_t i = 0; i < ds.size(); ++i) {
        const Draw& d = *ds[i];
        const Arena::Slot& s = ref.slots[i];
        const Arena::Slot& q = other.slots[i];
        struct Part {
            const char* name;
            size_t a, b, n;
        } parts[] = {
            {"counts", s.counts, q.counts, (size_t)d.p.patch_count * 8},
            {"offsets", s.offsets, q.offsets, (size_t)d.p.patch_count * 8},
            {"result", s.result, q.result, sizeof(Result)},
            {"points", s.points, q.points, (size_t)d.p.point_capacity * 16},
            {"indices", s.indices, q.indices, (size_t)d.p.index_capacity * 4},
        };
        for (const Part& p : parts) {
            t->bytes += p.n;
            if (memcmp(r + p.a, o + p.b, p.n)) {
                t->differ++;
                ok = false;
                if (told++ < 5) fprintf(stderr, "FAIL %s draw %zu: %s differ\n", what, i, p.name);
            }
        }
        if (captured && !d.counts.empty()) {
            const bool same = !memcmp(r + s.counts, d.counts.data(), d.counts.size()) &&
                              !memcmp(r + s.offsets, d.offsets.data(), d.offsets.size()) &&
                              !memcmp(r + s.result, d.result.data(), d.result.size());
            if (!same) {
                t->captured_differ++;
                ok = false;
                if (told++ < 5) fprintf(stderr, "FAIL draw %zu: the reference does not reproduce the captured outputs\n", i);
            }
        }
        const Result* res = (const Result*)(r + s.result);
        t->draws++;
        t->patches += d.p.patch_count;
        t->dropped_draws += res->dropped != 0;
        t->indices += res->draw[0];
    }
    if (memcmp(r + ref.feedback, o + other.feedback, (size_t)feedbacks * sizeof(Feedback))) {
        t->differ++;
        ok = false;
        fprintf(stderr, "FAIL %s: feedback differs\n", what);
    }
    return ok;
}

// Rounds of at most ~192 MiB per arm; per round: the reference, then each multi flush pattern, then immediate.
int RunAll(ps4gnm::Metal4Backend& be, const Kernels& k, id<MTLComputePipelineState> hs, const std::vector<Draw>& draws,
           uint32_t feedbacks, bool captured, const std::vector<size_t>& flushes) {
    Tally t;
    std::vector<Tally> per(flushes.size() + 1);
    int failures = 0;
    size_t i = 0;
    while (i < draws.size()) {
        std::vector<const Draw*> round;
        size_t bytes = 0;
        while (i < draws.size()) {
            const Draw& d = draws[i];
            const size_t n = (size_t)d.p.point_capacity * 16 + (size_t)d.p.index_capacity * 4 + d.factors.size() * 2 + 4096;
            if (!round.empty() && bytes + n > (192u << 20)) break;
            round.push_back(&d), bytes += n, ++i;
        }
        Arena ref;
        if (!RunArm(be, k, hs, Arm::Reference, round, feedbacks, 0, ref)) return 1;
        Tally rt;
        // (the reference against itself: counts the round's draws and checks the captured outputs)
        if (!Compare("reference", round, feedbacks, ref, ref, captured, &rt)) failures++;
        t.draws += rt.draws, t.patches += rt.patches, t.dropped_draws += rt.dropped_draws, t.indices += rt.indices;
        t.captured_differ += rt.captured_differ;
        for (size_t f = 0; f <= flushes.size(); ++f) {
            Arena other;
            const bool imm = f == flushes.size();
            if (!RunArm(be, k, hs, imm ? Arm::Immediate : Arm::Multi, round, feedbacks, imm ? 0 : flushes[f], other)) return 1;
            const std::string what = imm ? std::string("immediate") : "multi flush " + std::to_string(flushes[f]);
            if (!Compare(what.c_str(), round, feedbacks, ref, other, false, &per[f])) failures++;
        }
    }
    for (size_t f = 0; f <= flushes.size(); ++f) {
        const bool imm = f == flushes.size();
        printf("%s %-18s %llu draws: %.1f MiB compared, %llu parts differ\n", per[f].differ ? "FAIL" : "ok",
               imm ? "immediate" : ("multi, flush " + (flushes[f] ? std::to_string(flushes[f]) : std::string("end"))).c_str(),
               (unsigned long long)per[f].draws, per[f].bytes / 1048576.0, (unsigned long long)per[f].differ);
    }
    printf("%llu draws, %llu patches, %llu indices drawn, %llu draws dropped patches%s\n", (unsigned long long)t.draws,
           (unsigned long long)t.patches, (unsigned long long)t.indices, (unsigned long long)t.dropped_draws,
           captured ? (", captured outputs reproduced by the reference: " +
                       std::string(t.captured_differ ? std::to_string(t.captured_differ) + " draws differ" : "all"))
                          .c_str()
                    : "");
    return failures;
}

std::vector<Draw> Synthetic(uint32_t* feedbacks) {
    std::mt19937 rng(1224);
    auto pick = [&](std::initializer_list<uint32_t> l) { return *(l.begin() + rng() % l.size()); };
    std::vector<Draw> out;
    const uint32_t sizes[] = {0, 1, 2, 3, 31, 64, 65, 100, 257, 1023, 1024, 1025, 1500};
    *feedbacks = 7;
    for (int n = 0; n < 160; ++n) {
        Draw d;
        d.p.domain = n % 3 == 2 ? kQuad : kTriangle;
        d.p.partitioning = n % 4;
        d.p.output = pick({kTrianglesCw, kTrianglesCcw, kTrianglesCw, kPoints});
        d.p.patch_count = n < 13 ? sizes[n] : pick({1, 4, 9, 27, 50, 120, 300});
        d.p.point_capacity = pick({64, 1024, 1u << 14, 1u << 16});
        d.p.index_capacity = pick({256, 4096, 1u << 16, 1u << 18});
        d.p.base_instance = n;
        d.feedback_id = rng() % *feedbacks;
        const uint32_t nf = d.p.domain == kQuad ? 6 : 4;
        std::vector<__fp16> f((size_t)d.p.patch_count * nf);
        const int style = n % 5; // 0 small integers, 1 fractions, 2 mixed with culled / NaN / huge, 3 large, 4 ones
        for (auto& v : f) {
            float x;
            switch (style) {
            case 0: x = (float)(1 + rng() % 8); break;
            case 1: x = 1.0f + (rng() % 1000) / 100.0f; break;
            case 2: {
                const uint32_t r = rng() % 20;
                x = r == 0 ? 0.0f : r == 1 ? NAN : r == 2 ? 100.0f : r == 3 ? -1.0f : 0.5f + (rng() % 600) / 10.0f;
                break;
            }
            case 3: x = 16.0f + (rng() % 4900) / 100.0f; break;
            default: x = 1.0f; break;
            }
            v = (__fp16)x;
        }
        d.factors.resize(f.size() * 2);
        memcpy(d.factors.data(), f.data(), d.factors.size());
        out.push_back(std::move(d));
    }
    return out;
}

bool Load(const char* path, std::vector<Draw>* out, uint32_t* feedbacks) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    uint32_t head[4];
    bool ok = fread(head, sizeof(head), 1, f) == 1 && head[0] == 0x44535354u && head[1] == 1;
    for (uint32_t i = 0; ok && i < head[2]; ++i) {
        Draw d;
        uint32_t meta[4];
        ok = fread(&d.p, sizeof(d.p), 1, f) == 1 && fread(meta, sizeof(meta), 1, f) == 1;
        if (!ok) break;
        d.feedback_id = meta[0];
        ok = meta[1] == FactorBytes(d.p) && d.feedback_id < head[3];
        d.factors.resize(meta[1]);
        d.counts.resize((size_t)d.p.patch_count * 8);
        d.offsets.resize((size_t)d.p.patch_count * 8);
        d.result.resize(sizeof(Result));
        ok = ok && fread(d.factors.data(), 1, d.factors.size(), f) == d.factors.size() &&
             fread(d.counts.data(), 1, d.counts.size(), f) == d.counts.size() &&
             fread(d.offsets.data(), 1, d.offsets.size(), f) == d.offsets.size() &&
             fread(d.result.data(), 1, d.result.size(), f) == d.result.size();
        out->push_back(std::move(d));
    }
    fclose(f);
    *feedbacks = head[3];
    return ok && !out->empty();
}

} // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) {
            printf("no Metal device\n");
            return 77;
        }
        ps4gnm::Metal4Backend be;
        std::string why;
        if (!be.Init(dev, &why)) {
            printf("no Metal 4: %s\n", why.c_str());
            return 77;
        }
        Kernels k;
        if (!MakeKernels(dev, &k, &why) || !k.count_multi || !k.offsets_multi || !k.emit_multi) {
            fprintf(stderr, "FAIL kernels: %s\n", why.c_str());
            return 1;
        }
        NSError* err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:@(kHsStandIn) options:nil error:&err];
        id<MTLComputePipelineState> hs =
            lib ? [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"hs_copy"] error:&err] : nil;
        if (!hs) {
            fprintf(stderr, "FAIL hs_copy: %s\n", err ? err.localizedDescription.UTF8String : "?");
            return 1;
        }
        std::vector<Draw> draws;
        uint32_t feedbacks = 0;
        bool captured = false;
        if (argc == 3 && !strcmp(argv[1], "--replay")) {
            if (!Load(argv[2], &draws, &feedbacks)) {
                fprintf(stderr, "FAIL cannot read the dump %s\n", argv[2]);
                return 1;
            }
            captured = true;
            printf("replay %s: %zu draw instances, %u pipelines\n", argv[2], draws.size(), feedbacks);
        } else {
            draws = Synthetic(&feedbacks);
        }
        const int failures = RunAll(be, k, hs, draws, feedbacks, captured, {1, 7, 40, 0});
        printf("tess_multi: %s\n", failures ? "FAILED" : "PASS");
        return failures ? 1 : 0;
    }
}
