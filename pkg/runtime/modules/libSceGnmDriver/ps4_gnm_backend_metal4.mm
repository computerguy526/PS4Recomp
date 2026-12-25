// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - the Metal 4 renderer backend (ps4_gnm_backend_metal4.h).
#include <execinfo.h>
#include "ps4_gnm_backend_metal4.h"

#include <thread>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <chrono>

namespace ps4gnm {

// What this backend advertises: a capability only once the renderer makes
// everything it touches resident. Every operation is implemented (Tasks 2.2-4.1). Clears: render
// targets, presenter textures and built-ins (Task 2.4). Compute and copies: also the guest windows,
// the upload arena, the guest page table, the guest memory dispatch slots and the detile / DMA
// buffers (Task 3.3). Draws: the renderer's own textures too (Task 4.2), checked by every
// renderer-level host test on Metal 4 with PS4_GNM_RESIDENCY_CHECK=1 (Task 4.3).
// Backend tests drive the backend directly.
// The second queue (kGnmCapAsyncCompute) since Task 10.2.1.
const uint32_t kMetal4BackendCaps = kGnmCapAll | kGnmCapAsyncCompute | kGnmCapMeshDraws;

// The visibility of the renderer's barriers (encoder starts, the renderer's own barriers, the
// barriers between copies and dispatches of one encoder): guest memory is reached through several
// no-copy buffers over the same pages (a 64 MiB window and a buffer spanning windows), i.e. at more
// than one GPU virtual address, and MTL4VisibilityOptionResourceAlias is what makes aliased virtual
// addresses consistent (MTL4CommandEncoder.h). On the M1 Pro the difference is not observable
// (gnm_residency_test TestAliasedViews passes even with execution-only barriers), so this follows
// the header rather than a measurement (docs/metal4-backend.md).
constexpr MTL4VisibilityOptions kGuestVisibility = MTL4VisibilityOptionDevice | MTL4VisibilityOptionResourceAlias;

std::unique_ptr<GnmBackend> MakeMetal4Backend() { return std::make_unique<Metal4Backend>(); }

static double HostSeconds() { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * 1e-9; }

static bool EnvOn(const char* name) {
    const char* v = getenv(name);
    return v && !strcmp(v, "1");
}

static bool EnvOff(const char* name) {
    const char* v = getenv(name);
    return v && !strcmp(v, "0");
}

static MTLLoadAction LoadOf(GnmLoad l) {
    return l == GnmLoad::Clear ? MTLLoadActionClear : l == GnmLoad::DontCare ? MTLLoadActionDontCare : MTLLoadActionLoad;
}
static MTLStoreAction StoreOf(GnmStore s) {
    return s == GnmStore::MultisampleResolve ? MTLStoreActionMultisampleResolve : MTLStoreActionStore;
}

// Every stage an earlier encoder may have run work in.
// the stages before the rasterizer: vertex, and object + mesh (DrawMesh)
constexpr MTLStages kGeomStages = MTLStageVertex | MTLStageObject | MTLStageMesh;
constexpr MTLStages kAllStages = kGeomStages | MTLStageFragment | MTLStageDispatch | MTLStageBlit;

// How long the destructor waits for outstanding commit feedback before it reports a GPU that
// never finishes (destroying the state the feedback handlers use would be a use after free).
constexpr auto kFeedbackDrainTimeout = std::chrono::seconds(10);

Metal4Backend::Metal4Backend() {
    ops_.buffer = OpBuffer;
    ops_.buffer_offset = OpBufferOffset;
    ops_.bytes = OpBytes;
    ops_.texture = OpTexture;
    ops_.sampler = OpSampler;
    ops_.use = OpUse;
}

// A GPU that never finishes is FATAL here after kFeedbackDrainTimeout: the destructor waits for every commit
// feedback before the members its handlers use die. That includes a
// queue-level wait for an event nobody signals any more (QueueWait issues it at once, e.g. a guest
// memory chain's closing wait): a process that destroys its backend then aborts at exit after
// 10 s instead of returning. The game leaves through _exit and is not affected.
Metal4Backend::~Metal4Backend() {
    // Command buffers still being recorded are dropped, not committed.
    for (TargetState& x : t_) {
        if (x.renc) DecideStores(x);
        if (x.renc) [x.renc endEncoding];
        if (x.cenc) [x.cenc endEncoding];
        if (x.cb) [x.cb endCommandBuffer];
    }
    const long long secs = (long long)std::chrono::duration_cast<std::chrono::seconds>(kFeedbackDrainTimeout).count();
    {
        std::unique_lock<std::mutex> lk(seq_mu_);
        if (!feedback_cv_.wait_for(lk, kFeedbackDrainTimeout, [&] { return feedback_pending_ == 0; })) {
            fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend destroyed with the feedback of %llu commits outstanding "
                            "after %lld s (a GPU hang?)\n", (unsigned long long)feedback_pending_, secs);
            abort();
        }
    }
    // Queue operations issued after the last commit (the timeline signal, deferred signals) may
    // still be pending after its feedback: one more signal runs after all of them.
    for (id<MTL4CommandQueue> q : {queue_, async_queue_}) {
        if (!q) continue;
        id<MTLSharedEvent> drained = [dev_ newSharedEvent];
        [q signalEvent:drained value:1];
        if (![drained waitUntilSignaledValue:1 timeoutMS:(uint64_t)secs * 1000]) {
            fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend destroyed with queue operations still pending after %lld s "
                            "(a GPU hang?)\n", secs);
            abort();
        }
    }
    // The command queues go first: they use feedback_q_ without holding a reference to it.
    queue_ = nil;
    async_queue_ = nil;
    feedback_q_ = nullptr;
}

bool Metal4Backend::Init(id<MTLDevice> dev, std::string* why) {
    dev_ = dev;
    if (![dev supportsFamily:MTLGPUFamilyMetal4]) {
        if (why) *why = "the GPU does not support MTLGPUFamilyMetal4";
        return false;
    }
    // a pool per work item: CommitDoneFn and the fence actions it runs autorelease (the failure
    // path's error description among them), and the worker of a busy queue may not drain its own
    feedback_q_ = dispatch_queue_create(
        "gnm.mtl4.feedback",
        dispatch_queue_attr_make_with_autorelease_frequency(
            dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0),
            DISPATCH_AUTORELEASE_FREQUENCY_WORK_ITEM));
    MTL4CommandQueueDescriptor* qd = [MTL4CommandQueueDescriptor new];
    qd.label = @"gnm";
    // Ownership of the feedback queue (measured on macOS 27: the dispatch queue's retain count):
    // feedbackQueue is declared assign, yet the descriptor releases the queue when it is freed,
    // and the command queue made from it holds no reference. So the descriptor gets a +1 of its
    // own, which its release consumes, and feedback_q_ (strong) keeps the dispatch queue alive
    // until the destructor has released queue_. Probed with the macOS 27.0 SDK. Should a later SDK
    // stop releasing it, this +1 is one dispatch queue leaked per backend, never an over-release:
    // gnm_backend_cmd_test (TestFeedbackQueueFreed) then fails.
    // The second queue's descriptor (AsyncCompute) gets its own +1 the same way.
    NSError* err = nil;
    for (int q = 0; q < 2; ++q) {
        MTL4CommandQueueDescriptor* d = q ? [MTL4CommandQueueDescriptor new] : qd;
        if (q) d.label = @"gnm async compute";
        (void)CFBridgingRetain(feedback_q_);
        d.feedbackQueue = feedback_q_;
        id<MTL4CommandQueue> made = [dev newMTL4CommandQueueWithDescriptor:d error:&err];
        d = nil;
        qd = nil;
        if (!made) {
            if (why) *why = err ? err.localizedDescription.UTF8String : "newMTL4CommandQueueWithDescriptor failed";
            return false;
        }
        (q ? async_queue_ : queue_) = made;
    }
    side_queue_ = [dev newCommandQueue];
    side_queue_.label = @"gnm side (Metal 3)";
    timeline_ = [dev newSharedEvent];
    timeline_.label = @"gnm timeline";
    async_timeline_ = [dev newSharedEvent];
    async_timeline_.label = @"gnm async compute timeline";
    if (!res_.Init(dev, why)) return false;
    for (int c = 0; c < kGnmResidencyClasses; ++c) {
        [queue_ addResidencySet:res_.Set((GnmResidencyClass)c)];
        [async_queue_ addResidencySet:res_.Set((GnmResidencyClass)c)];
    }
    MTL4ArgumentTableDescriptor* ad = [MTL4ArgumentTableDescriptor new];
    ad.maxBufferBindCount = 31;
    ad.maxTextureBindCount = 128;
    ad.maxSamplerStateBindCount = 16;
    for (auto& t : t_)
        for (auto& tab : t.table) {
            tab = [dev newArgumentTableWithDescriptor:ad error:&err];
            if (!tab) {
                if (why) *why = err ? err.localizedDescription.UTF8String : "newArgumentTableWithDescriptor failed";
                return false;
            }
        }
    full_barriers_ = EnvOn("PS4_GNM_MTL4_FULL_BARRIERS");
    no_barriers_ = EnvOn("PS4_GNM_MTL4_NO_BARRIERS");
    check_residency_ = EnvOn("PS4_GNM_RESIDENCY_CHECK");
    res_.TrackRemoved(check_residency_); // the ASSERT line says whether (and when) a resource left its set
    // driver ordering rules (ps4_gnm_residency.h): PS4_GNM_RES_SAFE=0 / PS4_GNM_RES_FRAME_COMMIT=0 restore the old order
    res_.SetSafe(!EnvOff("PS4_GNM_RES_SAFE"));
    res_.SetFrameBatch(!EnvOff("PS4_GNM_RES_FRAME_COMMIT"));
    res_.SetJournal(check_residency_);
    if (!ParseResTrim(getenv("PS4_GNM_RES_TRIM"), &trim_frames_)) {
        fprintf(stderr, "[gnm-draw] FATAL: PS4_GNM_RES_TRIM='%s': use 0 (off) or the idle frames before a trim, 2..36000\n",
                getenv("PS4_GNM_RES_TRIM"));
        abort();
    }
    if (trim_frames_) {
        touch_cache_ = std::make_unique<ResTouchCache>();
        res_.SetTrimClasses((1u << (int)GnmResidencyClass::Guest) | (1u << (int)GnmResidencyClass::Texture));
        fprintf(stderr, "[gnm-restrim] on: guest windows and textures unused for %u frames leave their residency set "
                        "(PS4_GNM_RES_TRIM)\n", trim_frames_);
    }
    res_watch_ = check_residency_ || trim_frames_;
    trim_t0_ = HostSeconds();
    return true;
}

// The allocator sizes are counted where they change on this thread: after a part's recording
// (Submit), after its reset (Recycle) and for a new allocator (AcquirePart). Unsigned arithmetic:
// a smaller size subtracts.
void Metal4Backend::NoteAllocatorSize(Part& p) {
    const uint64_t now = p.alloc.allocatedSize;
    alloc_bytes_.fetch_add(now - p.bytes, std::memory_order_relaxed);
    p.bytes = now;
}

// After its reset an allocator still holds the largest part it ever recorded. One over the trim
// threshold is kept on the large list (a few large parts per frame need one) or, the list full,
// it or the largest one listed is released; then
// free allocators beyond the recent in-flight peak are released, the largest first. Only parts
// of completed seqs are touched: a busy allocator is never released.
void Metal4Backend::Recycle() {
    const uint64_t done = CompletedSeq();
    const uint64_t limit = TrimThreshold();
    while (!busy_.empty() && busy_.front().second <= done) {
        Part p = std::move(busy_.front().first);
        busy_.pop_front();
        busy_popped_++;
        [p.alloc reset];
        p.keep.clear(); // the GPU is done with what the part's encoders used
        NoteAllocatorSize(p);
        resets_.fetch_add(1, std::memory_order_relaxed);
        if (p.bytes <= limit) {
            free_small_.push_back(std::move(p));
        } else if (free_large_.size() < kTrimLargeKeep) {
            free_large_.push_back(std::move(p));
        } else {
            // the list is full: the largest of the list and this one goes, so a pathological
            // part's allocator does not stay for good while smaller ones are released
            size_t big = 0;
            for (size_t i = 1; i < free_large_.size(); ++i)
                if (free_large_[i].bytes > free_large_[big].bytes) big = i;
            if (free_large_[big].bytes > p.bytes) std::swap(free_large_[big], p);
            ReleasePart(p);
            released_at_reset_++;
        }
    }
    const size_t keep = std::max(peak_cur_, peak_prev_) + kTrimPeakMargin;
    while (allocators_.load(std::memory_order_relaxed) > keep && !(free_small_.empty() && free_large_.empty())) {
        std::vector<Part>& from = free_large_.empty() ? free_small_ : free_large_;
        size_t big = 0;
        for (size_t i = 1; i < from.size(); ++i)
            if (from[i].bytes > from[big].bytes) big = i;
        std::swap(from[big], from.back());
        ReleasePart(from.back());
        from.pop_back();
    }
    while (!chunks_busy_.empty() && chunks_busy_.front().last_seq <= done) {
        chunks_free_.push_back(chunks_busy_.front().buf);
        chunks_busy_.pop_front();
    }
    res_.Retire(done);
}

void Metal4Backend::ReleasePart(Part& p) {
    alloc_bytes_.fetch_sub(p.bytes, std::memory_order_relaxed);
    allocators_.fetch_sub(1, std::memory_order_relaxed);
    released_.fetch_add(1, std::memory_order_relaxed);
    p = Part{};
}

void Metal4Backend::NoteFreshSize(uint64_t bytes) {
    size_ring_[size_samples_ % kTrimSizeSamples] = bytes;
    ++size_samples_;
    // the median of the samples so far, every 32 samples (and for each of the first 32)
    if (size_samples_ > 32 && size_samples_ % 32) return;
    const size_t n = (size_t)std::min<uint64_t>(size_samples_, kTrimSizeSamples);
    std::copy(size_ring_.begin(), size_ring_.begin() + n, size_scratch_.begin());
    std::nth_element(size_scratch_.begin(), size_scratch_.begin() + n / 2, size_scratch_.begin() + n);
    size_median_ = size_scratch_[n / 2];
}

// A part is predicted to have a render pass when the last part submitted on its target had one,
// or (Main) a part near its position in the previous frame had one. One predicted to have a
// render pass takes a large free allocator, else the smallest small one; a compute part takes the
// smallest small one, else a new allocator, never a large one (it would keep it large). A compute
// part predicted as render costs a large allocator for one seq; a render part predicted as
// compute grows a small allocator, which its reset then moves to the large list or releases.
Metal4Backend::Part Metal4Backend::AcquirePart(GnmCmdTarget t) {
    Recycle();
    auto take = [](std::vector<Part>& from, bool smallest) {
        size_t k = from.size() - 1;
        if (smallest)
            for (size_t i = 0; i + 1 < from.size(); ++i)
                if (from[i].bytes < from[k].bytes) k = i;
        std::swap(from[k], from.back());
        Part p = std::move(from.back());
        from.pop_back();
        p.rendered = false;
        return p;
    };
    // Main: a render part at this position of the previous frame or up to kFrameSlack positions
    // around it (a frame's parts shift by a few from frame to frame), or a render predecessor
    bool render = last_rendered_[(int)t];
    if (t == GnmCmdTarget::Main)
        for (size_t i = frame_idx_ > kFrameSlack ? frame_idx_ - kFrameSlack : 0;
             !render && i <= frame_idx_ + kFrameSlack && i < frame_prev_n_; ++i)
            render = frame_prev_[i] != 0;
    if (render && !free_large_.empty()) return take(free_large_, false);
    if (!free_small_.empty()) return take(free_small_, true);
    // none free for its class: a new allocator (a compute part never takes a large one, it would
    // keep it large)
    Part p;
    p.cb = [dev_ newCommandBuffer];
    p.alloc = [dev_ newCommandAllocator];
    if (!p.cb || !p.alloc) {
        fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend: %s returned nil (%llu allocators alive)\n",
                p.cb ? "newCommandAllocator" : "newCommandBuffer",
                (unsigned long long)allocators_.load(std::memory_order_relaxed));
        abort();
    }
    p.fresh = true;
    allocators_.fetch_add(1, std::memory_order_relaxed);
    created_.fetch_add(1, std::memory_order_relaxed);
    NoteAllocatorSize(p);
    return p;
}

void Metal4Backend::OpenGroup(int q) {
    std::lock_guard<std::mutex> lk(evict_mu_);
    open_queues_ |= uint8_t(1u << q);
}

void Metal4Backend::MakeResident(id<MTLAllocation> a, GnmResidencyClass c) {
    {
        std::lock_guard<std::mutex> lk(evict_mu_);
        // held again: the waiting removals are cancelled
        pending_evicts_.erase(std::remove_if(pending_evicts_.begin(), pending_evicts_.end(),
                                             [a](const PendingEvict& e) { return e.a == a; }),
                              pending_evicts_.end());
    }
    res_.Add(a, c);
}

void Metal4Backend::Evict(id<MTLAllocation> a, uint64_t after_seq) {
    {
        std::lock_guard<std::mutex> lk(evict_mu_);
        if (open_queues_) {
            pending_evicts_.push_back({a, after_seq, open_queues_});
            return;
        }
    }
    res_.Remove(a, after_seq);
}

void Metal4Backend::BeginPart(GnmCmdTarget t, NSString* label) {
    OpenGroup(QueueOf(t));
    TargetState& x = t_[(int)t];
    // textures that left a table slot while no part was open (HoldSlot): the new part keeps them
    std::vector<id> carry = std::move(x.part.keep);
    x.part = AcquirePart(t);
    x.part.keep.insert(x.part.keep.end(), carry.begin(), carry.end());
    x.cb = x.part.cb;
    [x.cb beginCommandBufferWithAllocator:x.part.alloc];
    x.cb.label = label;
    x.work = false;
    if (trim_frames_) TouchSlots(x, QueueOf(t));
}

// PS4_GNM_RES_TRIM: a table keeps its slots across parts, encoders and frames, and a dispatch whose
// binds the renderer skipped as already made reads what a slot holds (TargetState::slot_tex): what the
// target's tables hold counts as used by every part (group) they are open in.
void Metal4Backend::TouchSlots(TargetState& x, int q) {
    const uint32_t gen = submits_[q].load(std::memory_order_relaxed);
    for (int st = 0; st < 3; ++st) {
        for (const void* b : x.slot_buf[st])
            if (b && !touch_cache_->Seen(b, open_seq())) res_.TouchKnown(b, frame_no_, q, gen);
        for (id t : x.slot_tex[st])
            if (t && !touch_cache_->Seen((__bridge const void*)t, open_seq()))
                res_.Touch((id<MTLAllocation>)t, frame_no_, q, gen);
    }
}

// PS4_GNM_RES_TRIM: every 4th frame, allocations idle for trim_frames_ whose groups were all
// submitted leave their set once the last submitted seq completed (GnmResidency::Trim); every 10 s
// a [gnm-restrim] line.
void Metal4Backend::TrimFrame() {
    if ((frame_no_ & 3) == 0) {
        const uint32_t gen[2] = {submits_[0].load(std::memory_order_relaxed), submits_[1].load(std::memory_order_relaxed)};
        if (res_.Trim(frame_no_, trim_frames_, gen, last_seq_)) touch_cache_->Invalidate();
    }
    const double now = HostSeconds();
    if (now - trim_log_t_ < 10.0) return;
    const double dt = trim_log_t_ ? now - trim_log_t_ : 0;
    const GnmResidency::TrimStats ts = res_.TrimInfo();
    if (dt > 0)
        fprintf(stderr, "[gnm-restrim] t=%.0f trimmed %llu (%.0f MiB) resident %.0f MiB; per s: trims %.1f, put back %.1f; "
                        "touch cache hit %.0f %%\n",
                now - trim_t0_, (unsigned long long)ts.trimmed_now, ts.trimmed_bytes / 1048576.0,
                res_.AllocatedSize() / 1048576.0, (ts.trims - trim_log_trims_) / dt, (ts.readds - trim_log_readds_) / dt,
                100.0 * touch_cache_->hits / std::max<uint64_t>(1, touch_cache_->hits + touch_cache_->misses));
    trim_log_t_ = now;
    trim_log_trims_ = ts.trims;
    trim_log_readds_ = ts.readds;
}

// encoder_status: Metal 4 has no per-encoder status (MTL4CommandBufferOptions holds only a log
// state); the renderer warns once at startup that PS4_GNM_ENCODER_STATUS is Metal 3 only.
void Metal4Backend::BeginCmd(GnmCmdTarget t, NSString* label, bool) { BeginPart(t, label); }

// On Metal's feedback queue (serial; both queues use it). A seq is done when it is final and every
// part's feedback arrived. Completions of one queue run in seq order: a seq done before an earlier
// one of its queue waits for it; the other queue's seqs do not hold it. fed_ covers every seq
// about to be delivered whose earlier seqs (both queues) are delivered too, before the first
// completion runs. Each completion runs before this commit stops counting as pending, so the
// destructor never returns while one may still run.
void Metal4Backend::OnFeedback(uint64_t gid, id<MTL4CommitFeedback> fb) {
    std::unique_lock<std::mutex> serial(feedback_mu_); // released before this commit stops counting as pending
    ready_.clear();
    {
        std::lock_guard<std::mutex> lk(seq_mu_);
        SeqRec& r = recs_[gid];
        r.done++;
        if (fb.error && !r.error) r.error = fb.error;
        r.failed |= fb.error != nil;
        if (fb.GPUStartTime > 0 && (r.start == 0 || fb.GPUStartTime < r.start)) r.start = fb.GPUStartTime;
        r.end = std::max(r.end, (double)fb.GPUEndTime);
        for (std::deque<uint64_t>& order : order_)
            while (!order.empty()) {
                auto it = recs_.find(order.front());
                if (!it->second.final || it->second.done < it->second.parts) break;
                ready_.push_back(std::move(it->second));
                recs_.erase(it);
                order.pop_front();
            }
        // every seq up to final_seq_ is final; one not delivered is at the front of its queue's order
        uint64_t fed = final_seq_;
        for (const std::deque<uint64_t>& order : order_)
            if (!order.empty()) fed = std::min(fed, recs_[order.front()].seq - 1);
        fed_.store(std::max(fed, fed_.load(std::memory_order_relaxed)), std::memory_order_release);
    }
    // outside seq_mu_: a callback may commit, wait or take the renderer's locks
    for (SeqRec& r : ready_) {
        if (!r.fn) continue;
        GnmCompletion c;
        c.seq = r.seq;
        c.failed = r.failed;
        c.gpu_start = r.start;
        c.gpu_end = r.end;
        c.error = r.error; // r keeps it alive during the call
        r.fn(r.ctx, c);
    }
    ready_.clear(); // releases the errors
    serial.unlock(); // the destructor may free the backend once feedback_pending_ reaches 0
    std::lock_guard<std::mutex> lk(seq_mu_);
    if (--feedback_pending_ == 0) feedback_cv_.notify_all();
}

// Ends and commits the open command buffers of queue q as one more part of its open seq, the upload
// one first (its copies run before the main command buffer's work: one commit array is executed in
// order); with_main = false leaves the main command buffer open (CommitUpload). The queue signals
// deferred by QueueSignal for the committed targets follow the commit. final: the seq's last part,
// numbered seq: q's timeline is signalled with it after the part, the parts, bytes chunks and
// evictions waiting for the number get it, and its completion runs when every part's feedback
// arrived. An open upload compute encoder is ended here; other encoders must have been ended by the
// caller (FATAL otherwise: ending one here would leave the renderer's encoder state stale).
void Metal4Backend::Submit(int q, bool final, uint64_t seq, bool with_main, GnmCompletionFn fn, void* ctx) {
    static const GnmCmdTarget kTargets[2][2] = {{GnmCmdTarget::Upload, GnmCmdTarget::Main},
                                                {GnmCmdTarget::AsyncCompute, GnmCmdTarget::AsyncCompute}};
    const int nt = q ? 1 : 2;
    Group& g = grp_[q];
    id<MTL4CommandBuffer> list[2];
    NSUInteger n = 0;
    bool committed[3] = {false, false, false};
    for (int i = 0; i < nt; ++i) {
        const GnmCmdTarget t = kTargets[q][i];
        TargetState& x = t_[(int)t];
        if (!x.cb || (t == GnmCmdTarget::Main && !with_main)) continue;
        if (t == GnmCmdTarget::Upload && x.cenc) { // hoisted pre-passes share one (as Metal3Backend::CommitUpload)
            const GnmCmdTarget prev = Target();
            UseTarget(t);
            EndEncoder();
            UseTarget(prev);
        }
        if (x.renc || x.cenc) {
            fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend: a commit with an open encoder (%s target)\n",
                    t == GnmCmdTarget::Main ? "main" : t == GnmCmdTarget::Upload ? "upload" : "async compute");
            abort();
        }
        [x.cb endCommandBuffer];
        list[n++] = x.cb;
        NoteAllocatorSize(x.part);
        if (x.part.fresh) {
            if (!x.part.rendered) NoteFreshSize(x.part.bytes); // the estimate is of compute-only parts
            x.part.fresh = false;
        }
        last_rendered_[(int)t] = x.part.rendered;
        if (t == GnmCmdTarget::Main && frame_idx_ < kFrameParts) frame_cur_[frame_idx_++] = x.part.rendered;
        g.busy_at.push_back(busy_popped_ + busy_.size());
        busy_.emplace_back(std::move(x.part), UINT64_MAX);
        x.cb = nil;
        x.part = Part{};
        x.work = false; // nothing recorded on this target until its next part
        committed[(int)t] = true;
    }
    // the in-flight peak the trim keeps allocators for (Recycle)
    peak_cur_ = std::max(peak_cur_, busy_.size());
    if (++peak_submits_ >= kTrimPeakWindow) {
        peak_prev_ = peak_cur_;
        peak_cur_ = busy_.size();
        peak_submits_ = 0;
    }
    uint64_t gid;
    {
        std::lock_guard<std::mutex> lk(seq_mu_);
        // quiesced for exit (GnmQuiesce): checked under seq_mu_, so WaitGpuIdle counts every commit made before it
        if (GnmQuiesce().load(std::memory_order_acquire)) {
            if (n) dropped_commits_.fetch_add(1, std::memory_order_relaxed);
            for (int t = 0; t < 3; ++t)
                if (committed[t]) t_[t].signals.clear();
            if (final) last_seq_ = seq;
            g.gid = 0;
            return;
        }
        if (!g.gid) g.gid = ++next_gid_;
        gid = g.gid;
        SeqRec& r = recs_[gid];
        if (n) {
            r.parts++;
            feedback_pending_++;
        }
        if (final) {
            r.final = true;
            r.seq = seq;
            r.fn = fn;
            r.ctx = ctx;
            order_[q].push_back(gid);
            final_seq_ = seq;
        }
    }
    if (final) {
        std::lock_guard<std::mutex> lk(flight_mu_);
        flight_.push_back({seq, q});
    }
    res_.Commit(); // every allocation the parts use is in a set before the queue sees them
    id<MTL4CommandQueue> queue = Queue(q);
    if (n) {
        MTL4CommitOptions* opts = [MTL4CommitOptions new];
        [opts addFeedbackHandler:^(id<MTL4CommitFeedback> fb) { OnFeedback(gid, fb); }];
        [queue commit:list count:n options:opts];
        commits_.fetch_add(1, std::memory_order_relaxed);
        if (!final) split_commits_.fetch_add(1, std::memory_order_relaxed);
    }
    for (int t = 0; t < 3; ++t) {
        if (!committed[t]) continue;
        for (auto& [ev, v] : t_[t].signals) [queue signalEvent:ev value:v];
        t_[t].signals.clear();
    }
    if (!final) return;
    [queue signalEvent:(q ? async_timeline_ : timeline_) value:seq];
    last_seq_ = seq;
    submits_[q].fetch_add(1, std::memory_order_relaxed); // the uses recorded for this group are now <= seq
    for (size_t at : g.busy_at) busy_[at - busy_popped_].second = seq;
    g.busy_at.clear();
    for (Chunk& c : g.chunks) {
        c.last_seq = seq;
        chunks_busy_.push_back(c);
    }
    g.chunks.clear();
    if (g.chunk_dirty) g.chunk.last_seq = seq;
    g.chunk_dirty = false;
    g.gid = 0;
    // evictions that waited for this seq's number
    std::lock_guard<std::mutex> lk(evict_mu_);
    open_queues_ &= uint8_t(~(1u << q));
    size_t keep = 0;
    for (PendingEvict& e : pending_evicts_) {
        if (e.queues & (1u << q)) {
            e.after = std::max(e.after, seq);
            e.queues &= uint8_t(~(1u << q));
        }
        if (!e.queues) {
            res_.Remove(e.a, e.after);
            continue;
        }
        if (&pending_evicts_[keep] != &e) pending_evicts_[keep] = std::move(e);
        keep++;
    }
    pending_evicts_.resize(keep);
}

// A split inside the open seq (a signal that must follow recorded work, a wait that must not hold
// it back): commits every open command buffer of the current queue and opens new ones on the same
// targets. On the first queue only with Main current: the renderer issues queue-level events on
// Main (RequireMainTarget) or AsyncCompute, and a split on Upload would also commit Main, which may
// have its render encoder open while an upload encoder records (FATAL in Submit, far from the
// cause), where Metal 3 touches the upload command buffer only.
void Metal4Backend::Split() {
    if (cur_ == GnmCmdTarget::Upload) {
        fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend: a queue-level event splits the seq on the Upload target "
                        "(events are issued on Main only)\n");
        abort();
    }
    if (cur_ == GnmCmdTarget::AsyncCompute) {
        TargetState& a = t_[(int)GnmCmdTarget::AsyncCompute];
        NSString* label = a.cb.label;
        Submit(1, false, 0, false, nullptr, nullptr);
        BeginPart(GnmCmdTarget::AsyncCompute, label);
        return;
    }
    NSString* labels[2] = {t_[0].cb.label, t_[1].cb.label};
    const bool open[2] = {t_[0].cb != nil, t_[1].cb != nil};
    Submit(0, false, 0, true, nullptr, nullptr);
    for (int t = 0; t < 2; ++t)
        if (open[t]) BeginPart((GnmCmdTarget)t, labels[t]);
}

void Metal4Backend::CommitUpload() {
    if (t_[(int)GnmCmdTarget::Upload].cb) Submit(0, false, 0, false, nullptr, nullptr);
}

void Metal4Backend::Commit(uint64_t seq, GnmCompletionFn done, void* ctx) {
    if (seq <= last_seq_) {
        fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend::Commit of seq %llu, after seq %llu\n", (unsigned long long)seq,
                (unsigned long long)last_seq_);
        abort();
    }
    // every seq ends with a committed command buffer: its feedback is the seq's completion
    if (!t_[(int)GnmCmdTarget::Main].cb) BeginPart(GnmCmdTarget::Main, nil);
    Submit(0, true, seq, true, done, ctx);
}

void Metal4Backend::CommitAsync(uint64_t seq, GnmCompletionFn done, void* ctx) {
    if (seq <= last_seq_) {
        fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend::CommitAsync of seq %llu, after seq %llu\n",
                (unsigned long long)seq, (unsigned long long)last_seq_);
        abort();
    }
    if (!t_[(int)GnmCmdTarget::AsyncCompute].cb) BeginPart(GnmCmdTarget::AsyncCompute, nil);
    Submit(1, true, seq, false, done, ctx);
}

uint64_t Metal4Backend::CompletedSeq() const {
    const uint64_t t[2] = {timeline_.signaledValue, async_timeline_.signaledValue};
    uint64_t done;
    {
        std::lock_guard<std::mutex> lk(flight_mu_);
        while (!flight_.empty() && flight_.front().seq <= t[flight_.front().q]) {
            flight_done_ = std::max(flight_done_, flight_.front().seq);
            flight_.pop_front();
        }
        // with nothing in flight, every seq a timeline reached is complete
        if (flight_.empty()) flight_done_ = std::max(flight_done_, std::max(t[0], t[1]));
        done = flight_done_;
    }
    return std::max(done, fed_.load(std::memory_order_acquire));
}

// Waits for the first uncompleted seq up to `need` on its own queue's timeline, then the next.
bool Metal4Backend::WaitForRoom(uint64_t committed, uint64_t max_outstanding, double timeout_ms) {
    if (committed < max_outstanding) return true;
    const uint64_t need = committed - max_outstanding + 1;
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double, std::milli>(timeout_ms);
    for (;;) {
        if (CompletedSeq() >= need) return true;
        Flight f{0, 0};
        bool any;
        {
            std::lock_guard<std::mutex> lk(flight_mu_);
            any = !flight_.empty();
            if (any) f = flight_.front();
        }
        if (!any) return CompletedSeq() >= need; // every committed seq completed meanwhile
        const double left = std::chrono::duration<double, std::milli>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) return false;
        if (![(f.q ? async_timeline_ : timeline_) waitUntilSignaledValue:f.seq timeoutMS:(uint64_t)std::max(1.0, left)])
            return CompletedSeq() >= need;
    }
}

// Queue-level events exist only between command buffers. A signal with no work recorded in the
// current part is issued right here (every earlier part is committed); after recorded work it waits
// for that part's commit (Submit, or the split BeforeWork makes when work starts again). A wait
// after recorded work or a pending signal commits the part first (a split), so the work so far
// does not wait. On Main, work recorded on the open Upload command buffer comes first, as on
// Metal 3 (which commits the upload command buffer before the main one, where the event is
// encoded): UploadFirst commits it before a signal or a wait. A wait holds the whole queue: upload
// work recorded after it waits too, while on Metal 3 only the main command buffer does.
void Metal4Backend::QueueSignal(id<MTLSharedEvent> ev, uint64_t value) {
    TargetState& x = Cur();
    if (x.work) {
        x.signals.emplace_back(ev, value); // after this part's commit, which includes the uploads
        return;
    }
    UploadFirst();
    [Queue(QueueOf(cur_)) signalEvent:ev value:value];
}

void Metal4Backend::QueueWait(id<MTLSharedEvent> ev, uint64_t value) {
    TargetState& x = Cur();
    if (x.work || !x.signals.empty()) Split(); // the uploads too
    else UploadFirst();
    [Queue(QueueOf(cur_)) waitForEvent:ev value:value];
}

// The current target is Main and Upload holds recorded work or signals: commit Upload alone (a
// split commit of the open seq) and open its next part.
void Metal4Backend::UploadFirst() {
    TargetState& u = t_[(int)GnmCmdTarget::Upload];
    if (cur_ != GnmCmdTarget::Main || !u.cb || (!u.work && u.signals.empty())) return;
    NSString* label = u.cb.label;
    Submit(0, false, 0, false, nullptr, nullptr);
    BeginPart(GnmCmdTarget::Upload, label);
}

void Metal4Backend::NoteFrameEnd() {
    static uint64_t frames = 0;
    if (++frames % 600 == 0 && defer_items_)
        fprintf(stderr, "[gnm-batch] deferred dispatches: %llu in %llu flushes, %llu barriers saved (since start)\n",
                (unsigned long long)defer_items_, (unsigned long long)defer_flushes_,
                (unsigned long long)defer_barriers_saved_);
    if (frames % 600 == 0 && tess_jobs_)
        fprintf(stderr, "[gnm-batch] tessellator jobs: %llu in %llu tables (3 dispatches each; since start)\n",
                (unsigned long long)tess_jobs_, (unsigned long long)tess_tables_);
    if (pass_times_.On()) {
        PassTimes::Report r;
        const double now = (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        if (pass_times_.Frame(now, now * 1e3,
                              [this](uint32_t first, uint32_t n, uint64_t* ns) { return ReadTimestamps(first, n, ns); }, &r))
            PassTimes::Print(r, stderr);
    }
    frame_prev_ = frame_cur_;
    frame_prev_n_ = frame_idx_;
    frame_idx_ = 0;
    res_.NoteFrame(); // due residency removals go with the next commit (PS4_GNM_RES_FRAME_COMMIT)
    frame_no_++;
    if (trim_frames_) TrimFrame();
    if (check_residency_ && frames % 600 == 0) {
        const uint64_t v = res_.JournalViolations();
        if (v) fprintf(stderr, "[gnm-draw] ASSERT residency: %llu commits removed and added one allocation\n", (unsigned long long)v);
    }
}

bool Metal4Backend::WaitGpuIdle(double timeout_ms) {
    // bounded also when a crashed thread holds seq_mu_ (the exit path after a crash)
    const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds((int64_t)(timeout_ms * 1000));
    std::unique_lock<std::mutex> lk(seq_mu_, std::defer_lock);
    while (!lk.try_lock()) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return feedback_cv_.wait_until(lk, end, [&] { return feedback_pending_ == 0; });
}

GnmBackendStats Metal4Backend::Stats() const {
    GnmBackendStats s;
    s.dropped_commits = dropped_commits_.load(std::memory_order_relaxed);
    s.commits = commits_.load(std::memory_order_relaxed);
    s.split_commits = split_commits_.load(std::memory_order_relaxed);
    s.allocators = allocators_.load(std::memory_order_relaxed);
    s.allocators_created = created_.load(std::memory_order_relaxed);
    s.allocators_released = released_.load(std::memory_order_relaxed);
    s.allocator_resets = resets_.load(std::memory_order_relaxed);
    s.allocator_bytes = alloc_bytes_.load(std::memory_order_relaxed);
    s.residency_asserts = residency_asserts_.load(std::memory_order_relaxed);
    s.resident = res_.Count();
    s.resident_textures = res_.Count(GnmResidencyClass::Texture);
    s.resident_bytes = res_.AllocatedSize();
    s.unstored = unstored_.load(std::memory_order_relaxed);
    return s;
}

// Signals waiting for the work recorded so far are issued after that work's commit: if work is
// about to start again on this target, that commit happens now (a split of the seq).
void Metal4Backend::BeforeWork() {
    TargetState& x = Cur();
    if (!x.signals.empty()) Split();
    Cur().work = true;
}

// PS4_GNM_RESIDENCY_CHECK=1: a resource the GPU will touch that is in no residency set. On Metal 4
// its writes are lost and its reads may fault or return stale data without an error (probe P4; the
// cold-only command buffer timeouts of Task 3.3), so this is a bug of the caller that made it (a
// creation path without MakeResident, or an Evict too early). Resident means for the whole of the
// seq being recorded: a resource evicted after an earlier seq leaves its set when that seq
// completes, maybe while this one runs. The holder of the encoder's state.
void Metal4Backend::CheckResident(id<MTLResource> r, const char* what) {
    if (!r || res_.ResidentFor(r, open_seq())) return;
    residency_asserts_.fetch_add(1, std::memory_order_relaxed);
    if (!reported_.insert((__bridge const void*)r).second) return;
    // which allocation should hold it (a view's root texture), and whether that left its set: when,
    // or never in one (a creation path without MakeResident)
    const id<MTLAllocation> base = GnmResidency::Base((id<MTLAllocation>)r);
    const void* key = base ? (__bridge const void*)base : (__bridge const void*)r;
    GnmResidency::RemovedInfo ri;
    char why[160];
    uint64_t idle_since = 0;
    if (res_.TrimmedAt(key, &idle_since))
        snprintf(why, sizeof(why), "trimmed (PS4_GNM_RES_TRIM; unused since frame %llu, now %llu) and not touched",
                 (unsigned long long)idle_since, (unsigned long long)frame_no_);
    else if (res_.WasRemoved(key, &ri))
        snprintf(why, sizeof(why), "removed (after seq %llu, retired at completed %llu)", (unsigned long long)ri.after_seq,
                 (unsigned long long)ri.completed_seq);
    else if (res_.Contains((id<MTLAllocation>)r))
        snprintf(why, sizeof(why), "removal due before this seq");
    else
        snprintf(why, sizeof(why), "never in a set");
    const TargetState& x = Cur();
    NSString* el = x.cenc ? x.cenc.label : x.renc ? x.renc.label : nil;
    const char* enc = el.length ? el.UTF8String : "-";
    const char* label = r.label.length ? r.label.UTF8String : nullptr;
    if (label) fprintf(stderr, "[gnm-residency] ASSERT %s %s not resident\n", what, label);
    else if ([r conformsToProtocol:@protocol(MTLBuffer)])
        fprintf(stderr, "[gnm-residency] ASSERT %s buffer 0x%llx (%llu bytes) not resident\n", what,
                (unsigned long long)((id<MTLBuffer>)r).gpuAddress, (unsigned long long)((id<MTLBuffer>)r).length);
    else
        fprintf(stderr, "[gnm-residency] ASSERT %s texture %p (%lux%lu fmt %lu) not resident\n", what,
                (__bridge const void*)r, (unsigned long)((id<MTLTexture>)r).width,
                (unsigned long)((id<MTLTexture>)r).height, (unsigned long)((id<MTLTexture>)r).pixelFormat);
    fprintf(stderr, "[gnm-residency]   root %p: %s; open seq %llu, target %d, encoder %s\n", key, why,
            (unsigned long long)open_seq(), (int)cur_, enc);
}

bool Metal4Backend::BeginRender(const GnmPassDesc& d) {
    if (res_watch_) {
        for (int i = 0; i < 8; ++i) {
            NoteUse(d.color[i].tex, "attachment");
            if (d.color[i].store == GnmStore::MultisampleResolve) NoteUse(d.color[i].resolve, "resolve attachment");
        }
        NoteUse(d.depth.tex, "attachment");
        NoteUse(d.stencil.tex, "attachment");
        if (d.visibility) NoteUse(d.visibility, "visibility result buffer");
    }
    BeforeWork();
    TargetState& x = Cur();
    MTL4RenderPassDescriptor* rp = [MTL4RenderPassDescriptor new];
    for (int i = 0; i < 8; ++i) {
        const GnmAttachment& a = d.color[i];
        if (!a.tex) continue;
        MTLRenderPassColorAttachmentDescriptor* c = rp.colorAttachments[i];
        c.texture = a.tex;
        c.slice = a.slice;
        c.loadAction = LoadOf(a.load);
        if (a.load == GnmLoad::Clear) c.clearColor = d.clear_color[i];
        c.storeAction = StoreOf(a.store);
        if (a.store == GnmStore::MultisampleResolve) c.resolveTexture = a.resolve;
    }
    if (d.depth.tex) {
        rp.depthAttachment.texture = d.depth.tex;
        rp.depthAttachment.slice = d.depth.slice;
        rp.depthAttachment.loadAction = LoadOf(d.depth.load);
        if (d.depth.load == GnmLoad::Clear) rp.depthAttachment.clearDepth = d.clear_depth;
        rp.depthAttachment.storeAction = StoreOf(d.depth.store);
    }
    if (d.stencil.tex) {
        rp.stencilAttachment.texture = d.stencil.tex;
        rp.stencilAttachment.slice = d.stencil.slice;
        rp.stencilAttachment.loadAction = LoadOf(d.stencil.load);
        if (d.stencil.load == GnmLoad::Clear) rp.stencilAttachment.clearStencil = d.clear_stencil;
        rp.stencilAttachment.storeAction = StoreOf(d.stencil.store);
    }
    rp.renderTargetArrayLength = d.array_length;
    if (d.width) rp.renderTargetWidth = d.width;
    if (d.height) rp.renderTargetHeight = d.height;
    if (d.default_samples) rp.defaultRasterSampleCount = d.default_samples;
    if (d.num_sample_positions) [rp setSamplePositions:d.sample_positions count:d.num_sample_positions];
    if (d.visibility) {
        rp.visibilityResultBuffer = d.visibility;
        rp.visibilityResultType = MTLVisibilityResultTypeReset; // as Metal 3: reset when the encoder is made
    }
    x.tracked = x.unwritten = 0;
    if (d.tracks_writes) { // EndEncoder says what is stored
        for (int i = 0; i < 8; ++i) {
            if (!d.color[i].tex || d.color[i].store != GnmStore::Store) continue;
            rp.colorAttachments[i].storeAction = MTLStoreActionUnknown;
            x.tracked |= 1u << i;
            if (d.color[i].load == GnmLoad::Load) x.unwritten |= 1u << i;
        }
        if (d.depth.tex) {
            rp.depthAttachment.storeAction = MTLStoreActionUnknown;
            x.tracked |= PassUse::kDepth;
            if (d.depth.load == GnmLoad::Load) x.unwritten |= PassUse::kDepth;
        }
        if (d.stencil.tex) {
            rp.stencilAttachment.storeAction = MTLStoreActionUnknown;
            x.tracked |= PassUse::kStencil;
            if (d.stencil.load == GnmLoad::Load) x.unwritten |= PassUse::kStencil;
        }
    }
    x.renc = [x.cb renderCommandEncoderWithDescriptor:rp];
    x.part.rendered = true;
    if (!x.renc) return false; // as Metal3Backend: no encoder, no serial change
    for (int i = 0; i < 8; ++i) {
        Keep(x, d.color[i].tex);
        if (d.color[i].store == GnmStore::MultisampleResolve) Keep(x, d.color[i].resolve);
    }
    Keep(x, d.depth.tex);
    Keep(x, d.stencil.tex);
    if (d.label) x.renc.label = d.label;
    if (pass_times_.Sampling()) PassStart(d.label ? d.label.UTF8String : "render");
    // the vertex stage's table serves the object and mesh stages too (DrawMesh: the domain shader's
    // bindings, made for the vertex stage)
    [x.renc setArgumentTable:x.table[(int)GnmStage::Vertex]
                    atStages:MTLRenderStageVertex | MTLRenderStageObject | MTLRenderStageMesh];
    [x.renc setArgumentTable:x.table[(int)GnmStage::Fragment] atStages:MTLRenderStageFragment];
    // what Metal 3 orders between encoders by itself: everything before (render, compute, copies) first
    const bool early = early_vertex_[(int)cur_].Begin(g_gpu_opt.On(kGpuOptEarlyVertex) && !no_barriers_);
    if (early) { // its vertex work only after the compute, copies and vertex work before (Draw does the rest)
        [x.renc barrierAfterQueueStages:kAllStages & ~MTLStageFragment beforeStages:kGeomStages | MTLStageFragment
                      visibilityOptions:kGuestVisibility];
        [x.renc barrierAfterQueueStages:MTLStageFragment beforeStages:MTLStageFragment
                      visibilityOptions:kGuestVisibility];
    } else if (!no_barriers_)
        [x.renc barrierAfterQueueStages:kAllStages beforeStages:kGeomStages | MTLStageFragment
                      visibilityOptions:kGuestVisibility];
    NoteEncoderOpened(GnmEncoder::Render);
    return true;
}

// Requirement: these encoder-start barriers are also what orders guest windows that alias (several
// no-copy buffers over the same guest memory, docs/gnm-ordering.md, "Aliasing guest windows"). The
// renderer orders them itself only on Metal 3 (AccessFence / WaitAccessFence, which Metal4Backend
// defines to do nothing, for this reason): a barrier model that narrows or skips these barriers
// (per-object tracking, a barrier only when something is known pending) must still order an access
// through one window after in-flight accesses through another window over the same bytes (a read
// after writes, a write after writes and reads). gnm_backend_alias_test checks it on this backend
// (its ordered tries pass here only through these barriers).

// Copies are on a compute encoder (Metal 4 has no blit encoder). It starts with a barrier after
// every stage of earlier encoders: what Metal 3 orders between encoders by itself.
void Metal4Backend::BeginCopies() {
    BeforeWork();
    TargetState& x = Cur();
    x.cenc = [x.cb computeCommandEncoder];
    if (!x.cenc) {
        NoteEncoderOpened(GnmEncoder::None);
        return;
    }
    [x.cenc setArgumentTable:x.table[(int)GnmStage::Compute]];
    if (!no_barriers_)
        [x.cenc barrierAfterQueueStages:kAllStages beforeStages:MTLStageDispatch | MTLStageBlit
                      visibilityOptions:kGuestVisibility];
    x.serial = false;
    x.copied = x.dispatched = false;
    NoteEncoderOpened(GnmEncoder::Copy);
    if (pass_times_.Sampling()) PassStart("copy");
}

// A compute encoder starts like a copy encoder: a barrier after every stage of earlier encoders.
// serial: a barrier after every dispatch, the Metal 3 serial dispatch type (the renderer passes
// true when PS4_GNM_SERIAL_COMPUTE is set, to any value, and for uploads).
void Metal4Backend::BeginCompute(bool serial) {
    BeforeWork();
    TargetState& x = Cur();
    x.cenc = [x.cb computeCommandEncoder];
    if (!x.cenc) {
        NoteEncoderOpened(GnmEncoder::None);
        return;
    }
    [x.cenc setArgumentTable:x.table[(int)GnmStage::Compute]];
    if (!no_barriers_)
        [x.cenc barrierAfterQueueStages:kAllStages beforeStages:MTLStageDispatch | MTLStageBlit
                      visibilityOptions:kGuestVisibility];
    x.serial = serial;
    x.copied = x.dispatched = false;
    NoteEncoderOpened(GnmEncoder::Compute);
    if (pass_times_.Sampling()) PassStart("compute");
}

void Metal4Backend::SetComputePipeline(id<MTLComputePipelineState> p) {
    TargetState& x = Cur();
    x.cpso = p;
    [x.cenc setComputePipelineState:p];
}

// ---- dispatch batching (ps4_gnm_dispatch_batch.h)
bool Metal4Backend::DeferBegin() {
    TargetState& x = Cur();
    if (!defer_on_ || !x.cenc || x.serial || full_barriers_ || no_barriers_) {
        static int told = 0;
        if (told++ < 5)
            fprintf(stderr, "[gnm-batch] refused: on %d cenc %d serial %d full %d none %d (target %d)\n", (int)defer_on_,
                    x.cenc != nil, (int)x.serial, (int)full_barriers_, (int)no_barriers_, (int)cur_);
        return false;
    }
    x.defer.Begin();
    return true;
}

void Metal4Backend::DeferEnd() { Cur().defer.End(); }

// PS4_GNM_TESS_MULTI: the job waits for the flush while its group records (else at once, RunTessJob)
void Metal4Backend::DeferTessJob(const TessJobCmd& c) {
    TargetState& x = Cur();
    if (!Recording(x)) return RunTessJob(c);
    BeforeCommand();
    x.tess_jobs.Add(c.job, c.offsets_tg);
    x.tess_phase = std::max(x.tess_phase, x.defer.Phase());
    for (int i = 0; i < 3; ++i) x.tess_pso[i] = c.pso[i];
}

void Metal4Backend::FlushDeferred(TargetState& x) {
    if (x.defer.Empty() && x.tess_jobs.Empty()) return;
    if (x.defer.Recording()) { // PS4_GNM_TESS_CHECK: a flush inside a draw's group (an encoder ended in its middle)
        static const bool check = [] {
            const char* e = getenv("PS4_GNM_TESS_CHECK");
            return e && strcmp(e, "0") != 0;
        }();
        static std::atomic<uint64_t> n{0};
        const uint64_t k = n.fetch_add(1) + 1;
        if (check && (k <= 4 || (k & (k - 1)) == 0)) {
            fprintf(stderr, "[gnm-batch] TESS CHECK flush while a group records (%llu so far), target %d\n",
                    (unsigned long long)k, (int)cur_);
            if (k <= 4) {
                void* bt[24];
                backtrace_symbols_fd(bt, backtrace(bt, 24), 2);
            }
        }
    }
    if (!x.cenc) { // cannot happen: EndEncoder flushes first
        fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend: deferred dispatches without a compute encoder\n");
        abort();
    }
    struct W {
        Metal4Backend* m;
        TargetState& x;
        id<MTL4ArgumentTable> t;
        void Pso(id<MTLComputePipelineState> p) { [x.cenc setComputePipelineState:p]; }
        void Buf(int i, uint64_t v) { [t setAddress:v atIndex:i]; }
        void Tex(int i, uint64_t v) {
            MTLResourceID r;
            r._impl = v;
            [t setTexture:r atIndex:i];
        }
        void Samp(int i, uint64_t v) {
            MTLResourceID r;
            r._impl = v;
            [t setSamplerState:r atIndex:i];
        }
        void Dispatch(const ps4gnm_batch::Item<id<MTLComputePipelineState>>& it) {
            m->BeforeDispatch(x);
            const MTLSize sz = MTLSizeMake(it.size[0], it.size[1], it.size[2]);
            const MTLSize tg = MTLSizeMake(it.tpt[0], it.tpt[1], it.tpt[2]);
            if (it.kind == ps4gnm_batch::Kind::Threads) [x.cenc dispatchThreads:sz threadsPerThreadgroup:tg];
            else [x.cenc dispatchThreadgroups:sz threadsPerThreadgroup:tg];
            m->AfterDispatch(x);
        }
        void Barrier() {
            m->EncoderBarrier(x);
        }
    } w{this, x, x.table[(int)GnmStage::Compute]};
    size_t jobs = 0;
    if (!x.tess_jobs.Empty()) { // the batch's tessellator jobs: count | offsets | emit, after every HS of the batch
        const uint32_t ph = x.tess_phase;
        id<MTLComputePipelineState> pso[3];
        for (int i = 0; i < 3; ++i) pso[i] = (__bridge id<MTLComputePipelineState>)x.tess_pso[i];
        jobs = x.tess_jobs.Size();
        for (const ps4gnm_tess::MultiList::Table& t : x.tess_jobs.Tables(ps4gnm_tess::kMultiTableJobs)) {
            const uint64_t a = BytesAddress(t.bytes.data(), t.bytes.size());
            ps4gnm_batch::Slots s = x.mirror;
            s.SetBuf(0, a + sizeof(ps4gnm_tess::MultiHeader));
            s.SetBuf(1, a);
            const uint64_t grid[3] = {t.threads, 1, 1}, w64[3] = {64, 1, 1};
            const uint64_t groups_n[3] = {t.jobs, 1, 1}, wtg[3] = {t.offsets_tg, 1, 1};
            if (t.threads) x.defer.Append(ph + 1, pso[0], ps4gnm_batch::Kind::Threads, grid, w64, s);
            x.defer.Append(ph + 2, pso[1], ps4gnm_batch::Kind::Groups, groups_n, wtg, s);
            if (t.threads) x.defer.Append(ph + 3, pso[2], ps4gnm_batch::Kind::Threads, grid, w64, s);
            tess_tables_++;
        }
        tess_jobs_ += jobs;
        x.tess_jobs.Clear();
        x.tess_phase = 0;
    }
    const size_t items = x.defer.Items(), groups = x.defer.Groups();
    static int told = 0;
    if (told < 8 && getenv("PS4_GNM_TESS_BATCH")) {
        told++;
        fprintf(stderr, "[gnm-batch] flush: %zu dispatches in %zu groups (target %d)%s\n", items, groups, (int)cur_,
                jobs ? (", " + std::to_string(jobs) + " tessellator jobs").c_str() : "");
    }
    const uint32_t barriers = x.defer.Replay(x.mirror, x.cpso, w);
    defer_flushes_++;
    defer_items_ += items;
    if (groups > barriers) defer_barriers_saved_ += groups - barriers;
}

// A barrier between the dispatch and blit stages of the open compute encoder; nothing ran since.
void Metal4Backend::EncoderBarrier(TargetState& x) {
    [x.cenc barrierAfterEncoderStages:MTLStageDispatch | MTLStageBlit beforeEncoderStages:MTLStageDispatch | MTLStageBlit
                    visibilityOptions:kGuestVisibility];
    x.copied = x.dispatched = false;
}

// Copies and dispatches inside one compute encoder are separated by barriers (the spec's
// synchronisation rule; Metal 3's blit encoder orders dependent copies by itself): before a
// dispatch if a copy ran since the last barrier, before a copy if anything ran. Dispatches after
// dispatches are ordered by the renderer's Barrier calls (or a serial encoder), as on Metal 3.
void Metal4Backend::BeforeDispatch(TargetState& x) {
    if (x.copied) EncoderBarrier(x);
}
void Metal4Backend::BeforeCopy(TargetState& x) {
    if (!defer_keep_) FlushDeferred(x);
    if (x.copied || x.dispatched) EncoderBarrier(x);
}

// After a dispatch: a serial encoder's barrier, or the debug mode's (PS4_GNM_MTL4_FULL_BARRIERS).
void Metal4Backend::AfterDispatch(TargetState& x) {
    x.dispatched = true;
    if (x.serial || full_barriers_) EncoderBarrier(x);
}

void Metal4Backend::SetTessellationFactorBuffer(id<MTLBuffer>, uint64_t, uint64_t) {
    fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend::SetTessellationFactorBuffer: Metal 4 has no hardware tessellation\n");
    abort();
}

void Metal4Backend::DrawPatches(uint32_t, uint32_t, uint32_t, id<MTLBuffer>, uint64_t, uint32_t, uint32_t) {
    fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend::DrawPatches: Metal 4 has no hardware tessellation\n");
    abort();
}

// The mesh tessellator's draw: ordered as Draw orders a draw (the early-vertex wait covers the
// object and mesh stages, which read what the vertex stage would).
void Metal4Backend::DrawMesh(uint32_t object_groups, uint32_t object_threads, uint32_t mesh_threads) {
    BeforeCommand();
    TargetState& x = Cur();
    if (early_vertex_[(int)cur_].TakeWait())
        [x.renc barrierAfterQueueStages:MTLStageFragment beforeStages:kGeomStages visibilityOptions:kGuestVisibility];
    [x.renc drawMeshThreadgroups:MTLSizeMake(object_groups, 1, 1)
        threadsPerObjectThreadgroup:MTLSizeMake(object_threads, 1, 1)
          threadsPerMeshThreadgroup:MTLSizeMake(mesh_threads, 1, 1)];
    if (full_barriers_)
        [x.renc barrierAfterEncoderStages:kGeomStages | MTLStageFragment
                      beforeEncoderStages:kGeomStages | MTLStageFragment
                        visibilityOptions:MTL4VisibilityOptionDevice];
}

void Metal4Backend::Dispatch(MTLSize groups, MTLSize tpt) {
    BeforeCommand();
    TargetState& x = Cur();
    if (Recording(x)) {
        const uint64_t g[3] = {groups.width, groups.height, groups.depth}, t[3] = {tpt.width, tpt.height, tpt.depth};
        x.defer.Dispatch(x.cpso, ps4gnm_batch::Kind::Groups, g, t, x.mirror);
        return;
    }
    if (!defer_keep_) FlushDeferred(x);
    BeforeDispatch(x);
    [x.cenc dispatchThreadgroups:groups threadsPerThreadgroup:tpt];
    AfterDispatch(x);
}

void Metal4Backend::DispatchThreads(MTLSize threads, MTLSize tpt) {
    BeforeCommand();
    TargetState& x = Cur();
    if (Recording(x)) {
        const uint64_t g[3] = {threads.width, threads.height, threads.depth}, t[3] = {tpt.width, tpt.height, tpt.depth};
        x.defer.Dispatch(x.cpso, ps4gnm_batch::Kind::Threads, g, t, x.mirror);
        return;
    }
    if (!defer_keep_) FlushDeferred(x);
    BeforeDispatch(x);
    [x.cenc dispatchThreads:threads threadsPerThreadgroup:tpt];
    AfterDispatch(x);
}

// The arguments (3 uint32) at gpuAddress + off: Metal 4 takes an address (4-byte aligned, which
// DrawEncode / EncodeCs check for guest arguments); args must be resident.
void Metal4Backend::DispatchIndirect(id<MTLBuffer> args, uint64_t off, MTLSize tpt) {
    BeforeCommand();
    if (res_watch_) NoteUse(args, "indirect buffer");
    TargetState& x = Cur();
    FlushDeferred(x); // never deferred (its arguments may be written by work before it)
    BeforeDispatch(x);
    [x.cenc dispatchThreadgroupsWithIndirectBuffer:args.gpuAddress + off threadsPerThreadgroup:tpt];
    AfterDispatch(x);
}

// Inside a compute (or copy) encoder: after / before stages as given (dispatch and blit only;
// none given: both). scope is ignored: device visibility orders all memory. Nothing without an
// open encoder (encoder starts have their own barrier).
void Metal4Backend::Barrier(uint32_t after, uint32_t before, uint8_t) {
    TargetState& x = Cur();
    if (Recording(x)) {
        x.defer.Barrier();
        return;
    }
    if (x.cenc && !defer_keep_) FlushDeferred(x);
    if (x.cenc) {
        const MTLStages s = MTLStageDispatch | MTLStageBlit;
        const MTLStages a = (MTLStages)after & s, b = (MTLStages)before & s;
        [x.cenc barrierAfterEncoderStages:a ? a : s beforeEncoderStages:b ? b : s
                        visibilityOptions:kGuestVisibility];
        if (a == s && b == s) x.copied = x.dispatched = false; // a full one orders everything before it
    } else if (x.renc) {
        // inside a render pass: vertex / fragment stages as given (none given: vertex), as the
        // rect list's capture -> expansion barrier (vertex -> vertex)
        const MTLStages s = MTLStageVertex | MTLStageFragment;
        const MTLStages a = (MTLStages)after & s, b = (MTLStages)before & s;
        [x.renc barrierAfterEncoderStages:a ? a : MTLStageVertex beforeEncoderStages:b ? b : MTLStageVertex
                        visibilityOptions:kGuestVisibility];
    }
}

// ---- copies and fills on the open copy (compute) encoder, each ordered after the encoder's
// earlier work (BeforeCopy)
void Metal4Backend::CopyTexture(id<MTLTexture> src, id<MTLTexture> dst) {
    BeforeCommand();
    if (res_watch_) NoteUse(src, "copy source"), NoteUse(dst, "copy destination");
    TargetState& x = Cur();
    Keep(x, src);
    Keep(x, dst);
    BeforeCopy(x);
    [x.cenc copyFromTexture:src toTexture:dst];
    x.copied = true;
}

void Metal4Backend::CopyBuffer(id<MTLBuffer> src, uint64_t src_off, id<MTLBuffer> dst, uint64_t dst_off, uint64_t n) {
    BeforeCommand();
    if (res_watch_) NoteUse(src, "copy source"), NoteUse(dst, "copy destination");
    TargetState& x = Cur();
    BeforeCopy(x);
    [x.cenc copyFromBuffer:src sourceOffset:src_off toBuffer:dst destinationOffset:dst_off size:n];
    x.copied = true;
}

void Metal4Backend::FillBuffer(id<MTLBuffer> dst, uint64_t off, uint64_t n, uint8_t value) {
    BeforeCommand();
    if (res_watch_) NoteUse(dst, "copy destination");
    TargetState& x = Cur();
    BeforeCopy(x);
    [x.cenc fillBuffer:dst range:NSMakeRange(off, n) value:value];
    x.copied = true;
}

void Metal4Backend::CopyTextureSlices(id<MTLTexture> src, uint32_t src_slice, id<MTLTexture> dst,
                           uint32_t dst_level, uint32_t slices) {
    BeforeCommand();
    if (res_watch_) NoteUse(src, "copy source"), NoteUse(dst, "copy destination");
    TargetState& x = Cur();
    Keep(x, src);
    Keep(x, dst);
    BeforeCopy(x);
    [x.cenc copyFromTexture:src sourceSlice:src_slice sourceLevel:0 toTexture:dst destinationSlice:0
            destinationLevel:dst_level sliceCount:slices levelCount:1];
    x.copied = true;
}

void Metal4Backend::CopyTextureRegion(id<MTLTexture> src, uint32_t src_slice, uint32_t src_level, MTLOrigin src_origin,
                                      MTLSize size, id<MTLTexture> dst, uint32_t dst_slice, uint32_t dst_level,
                                      MTLOrigin dst_origin) {
    BeforeCommand();
    if (res_watch_) NoteUse(src, "copy source"), NoteUse(dst, "copy destination");
    TargetState& x = Cur();
    Keep(x, src);
    Keep(x, dst);
    BeforeCopy(x);
    [x.cenc copyFromTexture:src sourceSlice:src_slice sourceLevel:src_level sourceOrigin:src_origin sourceSize:size
                  toTexture:dst destinationSlice:dst_slice destinationLevel:dst_level destinationOrigin:dst_origin];
    x.copied = true;
}

void Metal4Backend::CopyTextureToBuffer(id<MTLTexture> src, MTLSize size, id<MTLBuffer> dst, uint64_t row_bytes,
                                        uint64_t dst_off, uint32_t src_slice, MTLOrigin origin) {
    BeforeCommand();
    if (res_watch_) NoteUse(src, "copy source"), NoteUse(dst, "copy destination");
    TargetState& x = Cur();
    Keep(x, src);
    BeforeCopy(x);
    [x.cenc copyFromTexture:src sourceSlice:src_slice sourceLevel:0 sourceOrigin:origin
                 sourceSize:size toBuffer:dst destinationOffset:dst_off destinationBytesPerRow:row_bytes
   destinationBytesPerImage:0];
    x.copied = true;
}

bool Metal4Backend::CopyDepthPlane(bool to_texture, id<MTLBuffer> buf, uint64_t off, uint64_t row_bytes,
                                   uint64_t image_bytes, MTLSize size, id<MTLTexture> tex, uint32_t slice, bool stencil) {
    BeforeCommand();
    if (res_watch_) NoteUse(buf, "depth plane buffer"), NoteUse(tex, "depth plane texture");
    TargetState& x = Cur();
    Keep(x, tex);
    BeforeCopy(x);
    const MTLBlitOption opt = tex.pixelFormat == MTLPixelFormatDepth32Float_Stencil8
                                  ? (stencil ? MTLBlitOptionStencilFromDepthStencil : MTLBlitOptionDepthFromDepthStencil)
                                  : MTLBlitOptionNone;
    if (to_texture)
        [x.cenc copyFromBuffer:buf sourceOffset:off sourceBytesPerRow:row_bytes sourceBytesPerImage:image_bytes
                    sourceSize:size toTexture:tex destinationSlice:slice destinationLevel:0
             destinationOrigin:MTLOriginMake(0, 0, 0) options:opt];
    else
        [x.cenc copyFromTexture:tex sourceSlice:slice sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:size toBuffer:buf destinationOffset:off destinationBytesPerRow:row_bytes
        destinationBytesPerImage:image_bytes options:opt];
    x.copied = true;
    return true;
}

void Metal4Backend::CopyBufferToTexture(id<MTLBuffer> src, uint64_t src_off, uint64_t row_bytes, uint64_t image_bytes,
                                        MTLSize size, id<MTLTexture> dst, uint32_t slice, uint32_t level, MTLOrigin origin) {
    BeforeCommand();
    if (res_watch_) NoteUse(src, "copy source"), NoteUse(dst, "copy destination");
    TargetState& x = Cur();
    Keep(x, dst);
    BeforeCopy(x);
    [x.cenc copyFromBuffer:src sourceOffset:src_off sourceBytesPerRow:row_bytes sourceBytesPerImage:image_bytes
                sourceSize:size toTexture:dst destinationSlice:slice destinationLevel:level destinationOrigin:origin];
    x.copied = true;
}

void Metal4Backend::SetRenderPipeline(id<MTLRenderPipelineState> p) { [Cur().renc setRenderPipelineState:p]; }
void Metal4Backend::SetDepthStencil(id<MTLDepthStencilState> d) { [Cur().renc setDepthStencilState:d]; }

void Metal4Backend::SetVisibilityResultMode(MTLVisibilityResultMode mode, uint64_t offset) {
    [Cur().renc setVisibilityResultMode:mode offset:offset];
}

// Metal 4 takes buffers by address, and an index buffer with its length (index_length: the bytes
// readable at index_offset; reads past it return 0). Every buffer must be resident.
void Metal4Backend::Draw(const GnmDraw& d) {
    BeforeCommand();
    if (res_watch_) {
        if (d.kind == GnmDrawKind::Indexed || d.kind == GnmDrawKind::IndexedIndirect) NoteUse(d.index_buffer, "index buffer");
        if (d.kind == GnmDrawKind::Indirect || d.kind == GnmDrawKind::IndexedIndirect)
            NoteUse(d.indirect_buffer, "indirect buffer");
    }
    TargetState& x = Cur();
    if (early_vertex_[(int)cur_].TakeWait())
        [x.renc barrierAfterQueueStages:MTLStageFragment beforeStages:MTLStageVertex visibilityOptions:kGuestVisibility];
    switch (d.kind) {
    case GnmDrawKind::Direct:
        [x.renc drawPrimitives:d.prim vertexStart:d.vertex_start vertexCount:d.count instanceCount:d.instances
                  baseInstance:d.base_instance];
        break;
    case GnmDrawKind::Indexed:
        [x.renc drawIndexedPrimitives:d.prim indexCount:d.count indexType:d.index_type
                          indexBuffer:d.index_buffer.gpuAddress + d.index_offset indexBufferLength:d.index_length
                        instanceCount:d.instances baseVertex:d.base_vertex baseInstance:d.base_instance];
        break;
    case GnmDrawKind::Indirect:
        [x.renc drawPrimitives:d.prim indirectBuffer:d.indirect_buffer.gpuAddress + d.indirect_offset];
        break;
    case GnmDrawKind::IndexedIndirect:
        [x.renc drawIndexedPrimitives:d.prim indexType:d.index_type indexBuffer:d.index_buffer.gpuAddress + d.index_offset
                    indexBufferLength:d.index_length indirectBuffer:d.indirect_buffer.gpuAddress + d.indirect_offset];
        break;
    }
    if (full_barriers_)
        [x.renc barrierAfterEncoderStages:kGeomStages | MTLStageFragment
                      beforeEncoderStages:kGeomStages | MTLStageFragment
                        visibilityOptions:MTL4VisibilityOptionDevice];
}

// GPU timestamps: a precise one where the open encoder is (after its earlier work), else between the
// open part's encoders.
bool Metal4Backend::Timestamp(uint32_t index) {
    if (index >= kTimestampSlots) return false;
    if (!timestamps_ && !timestamp_hz_) { // first: make the heap
        MTL4CounterHeapDescriptor* d = [MTL4CounterHeapDescriptor new];
        d.type = MTL4CounterHeapTypeTimestamp;
        d.count = kTimestampSlots;
        timestamps_ = [dev_ newCounterHeapWithDescriptor:d error:nil];
        timestamp_hz_ = [dev_ queryTimestampFrequency];
        if (!timestamps_ || !timestamp_hz_) {
            fprintf(stderr, "[gnm-draw] Metal4Backend: no GPU timestamp heap; timestamps off\n");
            timestamps_ = nil;
            timestamp_hz_ = ~0ull; // tried
        }
    }
    if (!timestamps_) return false;
    TargetState& x = Cur();
    if (x.cenc) FlushDeferred(x);
    if (x.renc)
        [x.renc writeTimestampWithGranularity:MTL4TimestampGranularityPrecise
                                   afterStage:MTLRenderStageVertex | MTLRenderStageObject | MTLRenderStageMesh |
                                              MTLRenderStageFragment
                                     intoHeap:timestamps_
                                      atIndex:index];
    else if (x.cenc)
        [x.cenc writeTimestampWithGranularity:MTL4TimestampGranularityPrecise intoHeap:timestamps_ atIndex:index];
    else if (x.cb)
        [x.cb writeTimestampIntoHeap:timestamps_ atIndex:index];
    else
        return false;
    return true;
}

// PS4_GNM_PASS_TIMES: a timestamp at the start of the encoder just opened (after its start barrier)
// and one at its end (after all its work); both precise, in the encoder.
void Metal4Backend::PassStart(const char* label) {
    pass_slot_ = pass_times_.Start([this](uint32_t i) { return Timestamp(i); });
    if (pass_slot_ != ~0u) pass_label_ = label;
}

void Metal4Backend::PassEnd() {
    pass_times_.End(pass_slot_, pass_label_.c_str(), [this](uint32_t i) { return Timestamp(i); });
    pass_slot_ = ~0u;
}

bool Metal4Backend::ReadTimestamps(uint32_t first, uint32_t n, uint64_t* ns) {
    if (!timestamps_ || first + n > kTimestampSlots) return false;
    NSData* data = [timestamps_ resolveCounterRange:NSMakeRange(first, n)];
    if (!data || data.length < n * sizeof(MTL4TimestampHeapEntry)) return false;
    const MTL4TimestampHeapEntry* e = (const MTL4TimestampHeapEntry*)data.bytes;
    for (uint32_t i = 0; i < n; ++i)
        ns[i] = (uint64_t)((long double)e[i].timestamp * 1e9L / (long double)timestamp_hz_);
    [timestamps_ invalidateCounterRange:NSMakeRange(first, n)];
    return true;
}

// setBytes: Metal 4 has none. The bytes go into a 256 KiB shared chunk (resident, Builtin) at a
// 256-byte aligned offset, and the table gets their address. A chunk is reused once the last seq
// that used it completed (Recycle); the GPU reads them when the draw runs, so they stay unchanged
// until then.
constexpr size_t kBytesChunk = 256u << 10;
constexpr size_t kBytesAlign = 256; // constant buffer offset alignment
uint64_t Metal4Backend::BytesAddress(const void* p, size_t n) {
    if (n > kBytesChunk) {
        fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend: BindBytes of %zu bytes (a chunk holds %zu; Metal's setBytes "
                        "limit is 4 KiB)\n", n, kBytesChunk);
        abort();
    }
    Group& g = grp_[QueueOf(cur_)];
    size_t off = (g.chunk_used + kBytesAlign - 1) & ~(kBytesAlign - 1);
    if (!g.chunk.buf || off + n > kBytesChunk) {
        if (g.chunk.buf) {
            // used by the open seq: free after it (Submit); else after the seq that used it last
            if (g.chunk_dirty) g.chunks.push_back(g.chunk);
            else chunks_busy_.push_back(g.chunk);
        }
        id<MTLBuffer> b = nil;
        if (!chunks_free_.empty()) {
            b = chunks_free_.back();
            chunks_free_.pop_back();
        } else {
            b = [dev_ newBufferWithLength:kBytesChunk options:MTLResourceStorageModeShared];
            b.label = @"gnm bytes arena";
            res_.Add(b, GnmResidencyClass::Builtin);
        }
        g.chunk = Chunk{b, 0};
        off = 0;
    }
    memcpy((uint8_t*)g.chunk.buf.contents + off, p, n);
    g.chunk_used = off + n;
    g.chunk_dirty = true;
    return g.chunk.buf.gpuAddress + off;
}

// The store actions a pass that tracks its writes left open: what it loaded and did not write stays
// as it is in memory (the tiles hold the same, and a draw of the pass may be sampling it there).
void Metal4Backend::DecideStores(TargetState& x) {
    if (!x.tracked) return;
    const uint32_t ds = x.tracked & (PassUse::kDepth | PassUse::kStencil);
    if ((x.unwritten & ds) != ds) x.unwritten &= ~ds; // both planes or none
    const auto action = [&](uint32_t bit) {
        if (!(x.unwritten & bit)) return MTLStoreActionStore;
        unstored_.fetch_add(1, std::memory_order_relaxed);
        return MTLStoreActionDontCare;
    };
    for (uint32_t i = 0; i < 8; ++i)
        if (x.tracked & 1u << i) [x.renc setColorStoreAction:action(1u << i) atIndex:i];
    if (ds & PassUse::kDepth) [x.renc setDepthStoreAction:action(PassUse::kDepth)];
    if (ds & PassUse::kStencil) [x.renc setStencilStoreAction:action(PassUse::kStencil)];
    x.tracked = x.unwritten = 0;
}

void Metal4Backend::EndEncoder() {
    BeforeEnd();
    TargetState& x = Cur();
    if (x.cenc) FlushDeferred(x);
    if (x.renc) DecideStores(x);
    if (pass_slot_ != ~0u) PassEnd();
    if (x.renc) [x.renc endEncoding];
    if (x.cenc) [x.cenc endEncoding];
    x.renc = nil;
    x.cenc = nil;
    NoteEncoderEnded();
}

void Metal4Backend::SetEncoderLabel(NSString* label) {
    TargetState& x = Cur();
    if (pass_slot_ != ~0u && label) pass_label_ = label.UTF8String;
    if (x.renc) x.renc.label = label;
    else if (x.cenc) x.cenc.label = label;
}

// ---- later tasks
// DrawEncode: the fixed-function state the renderer found changed (GnmFixedBits)
void Metal4Backend::SetFixed(const GnmFixedState& f, uint32_t changed) {
    id<MTL4RenderCommandEncoder> e = Cur().renc;
    if (changed & kGnmFixedStencilRef) [e setStencilFrontReferenceValue:f.stencil_ref[0] backReferenceValue:f.stencil_ref[1]];
    if (changed & kGnmFixedViewport) [e setViewport:f.vp];
    if (changed & kGnmFixedScissor) [e setScissorRect:f.sc];
    if (changed & kGnmFixedCull) [e setCullMode:(MTLCullMode)f.cull];
    if (changed & kGnmFixedWinding) [e setFrontFacingWinding:(MTLWinding)f.winding];
    if (changed & kGnmFixedFill) [e setTriangleFillMode:(MTLTriangleFillMode)f.fill];
    if (changed & kGnmFixedClip) [e setDepthClipMode:(MTLDepthClipMode)f.clip];
    if (changed & kGnmFixedBias) [e setDepthBias:f.bias[0] slopeScale:f.bias[1] clamp:f.bias[2]];
    if (changed & kGnmFixedBlend) [e setBlendColorRed:f.blend[0] green:f.blend[1] blue:f.blend[2] alpha:f.blend[3]];
}
// ---- bind ops: one argument table per target and stage (BeginRender binds the vertex and
// fragment ones, BeginCompute / BeginCopies the compute one); the table is snapshotted at each
// draw and dispatch, so it is written between them

void Metal4Backend::OpBuffer(GnmBackend* b, GnmStage st, uint32_t slot, __unsafe_unretained id<MTLBuffer> buf, uint64_t off) {
    Metal4Backend* m = static_cast<Metal4Backend*>(b);
    if (m->res_watch_) m->NoteUse(buf, "bind buffer");
    TargetState& x = m->Cur();
    const uint64_t base = buf ? buf.gpuAddress : 0;
    x.base[(int)st][slot] = base;
    x.slot_buf[(int)st][slot] = (__bridge const void*)buf;
    if (st == GnmStage::Compute) x.mirror.SetBuf((int)slot, base ? base + off : 0);
    [x.table[(int)st] setAddress:base ? base + off : 0 atIndex:slot];
}
void Metal4Backend::OpBufferOffset(GnmBackend* b, GnmStage st, uint32_t slot, uint64_t off) {
    TargetState& x = static_cast<Metal4Backend*>(b)->Cur();
    const uint64_t base = x.base[(int)st][slot];
    if (!base) { // as undefined as Metal 3's setBufferOffset after setBytes or without a buffer, but loud
        fprintf(stderr, "[gnm-draw] FATAL: Metal4Backend: BindBufferOffset on stage %d slot %u, which holds no buffer "
                        "(never bound, nil, or bytes)\n", (int)st, slot);
        abort();
    }
    if (st == GnmStage::Compute) x.mirror.SetBuf((int)slot, base + off);
    [x.table[(int)st] setAddress:base + off atIndex:slot];
}
void Metal4Backend::OpBytes(GnmBackend* b, GnmStage st, uint32_t slot, const void* p, size_t n) {
    Metal4Backend* m = static_cast<Metal4Backend*>(b);
    TargetState& x = m->Cur();
    x.base[(int)st][slot] = 0;
    x.slot_buf[(int)st][slot] = nullptr;
    const uint64_t a = m->BytesAddress(p, n);
    if (st == GnmStage::Compute) x.mirror.SetBuf((int)slot, a);
    [x.table[(int)st] setAddress:a atIndex:slot];
}
void Metal4Backend::OpTexture(GnmBackend* b, GnmStage st, uint32_t slot, __unsafe_unretained id<MTLTexture> t) {
    Metal4Backend* m = static_cast<Metal4Backend*>(b);
    if (m->res_watch_) m->NoteUse(t, "bind texture");
    const MTLResourceID none = {};
    TargetState& x = m->Cur();
    Keep(x, t); // the table holds only its gpuResourceID
    HoldSlot(x, (int)st, slot, t); // and keeps it while the slot does
    if (st == GnmStage::Vertex) m->NoteVertexTexture(t);
    const MTLResourceID id = t ? t.gpuResourceID : none;
    if (st == GnmStage::Compute) x.mirror.SetTex((int)slot, id._impl);
    [x.table[(int)st] setTexture:id atIndex:slot];
}
void Metal4Backend::OpSampler(GnmBackend* b, GnmStage st, uint32_t slot, __unsafe_unretained id<MTLSamplerState> s) {
    const MTLResourceID none = {};
    TargetState& x = static_cast<Metal4Backend*>(b)->Cur();
    const MTLResourceID id = s ? s.gpuResourceID : none;
    if (st == GnmStage::Compute) x.mirror.SetSamp((int)slot, id._impl);
    [x.table[(int)st] setSamplerState:id atIndex:slot];
}
// A resource reached through an argument buffer: Metal 4 has no useResource; a buffer is resident
// because every window, arena chunk and built-in is in a residency set from its creation, a texture
// as a bound one is (GnmResidency). PS4_GNM_RESIDENCY_CHECK=1 checks that here.
void Metal4Backend::OpUse(GnmBackend* b, GnmStage st, __unsafe_unretained id<MTLResource> buf, bool) {
    Metal4Backend* m = static_cast<Metal4Backend*>(b);
    if (m->res_watch_) m->NoteUse(buf, "use");
    if (![buf conformsToProtocol:@protocol(MTLTexture)]) return;
    Keep(m->Cur(), (id<MTLTexture>)buf);
    if (st == GnmStage::Vertex) m->NoteVertexTexture((id<MTLTexture>)buf);
}

// kGpuOptEarlyVertex: a texture a vertex shader is given. A render target may still be drawn by the
// passes before, so the pass's vertex work waits for their fragment work after all.
void Metal4Backend::NoteVertexTexture(__unsafe_unretained id<MTLTexture> t) {
    if (t && g_gpu_opt.On(kGpuOptEarlyVertex) && t.usage & MTLTextureUsageRenderTarget)
        early_vertex_[(int)cur_].VertexReadsTarget();
}

} // namespace ps4gnm
