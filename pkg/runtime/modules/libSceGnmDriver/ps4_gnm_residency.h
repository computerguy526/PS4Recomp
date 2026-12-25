// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - residency sets of the Metal 4 backend (docs/metal4-backend.md, "Residency").
// Metal 4 makes nothing resident by itself: a no-copy buffer in no set has its GPU writes
// dropped without an error (the research's probe P4). Every allocation the GPU may touch is in
// one of kGnmResidencyClasses sets from its creation (Add) until every seq that may still use it
// has completed after its release (Remove(a, after_seq), then Retire(completed_seq)). The sets
// are added to the queue once; Commit() applies the changes and runs before every queue commit.
// There are kGnmResidencyClasses (3) sets, well under the 32 residency sets a queue takes.
// GnmResidency holds a strong reference to every allocation it holds, so a release the renderer
// forgets shows as a leak (Count), never as a set entry of a freed object. Thread-safe.
// Driver ordering rules (box8panic: the IOGPU kernel side panicked with "Memory object not found in
// fMemoryCountedSet or fPendingMemorySet"), kept by the safe path (PS4_GNM_RES_SAFE, default on):
// a removal that became due (Retire) only marks the allocation; Commit calls removeAllocation and commits,
// and the reference is dropped after that commit, so an allocation is never freed while a set may still
// list it; an Add of a marked allocation before that commit cancels the removal without any set call, so
// one commit never both removes and adds the same allocation. With frame batching
// (PS4_GNM_RES_FRAME_COMMIT, default on) due removals reach the sets at the first Commit after NoteFrame
// (or once kDoomedFlush of them wait); adds are committed at once (an allocation must be in its set before
// a command buffer that uses it is committed). The journal (SetJournal, PS4_GNM_RESIDENCY_CHECK) records
// the set calls between two commits and counts a commit with a remove and an add of the same allocation.
// Misuse aborts with a message: Add or Remove before a successful Init, or an Add of an
// allocation already held in another class's set.
#ifndef PS4_GNM_RESIDENCY_H
#define PS4_GNM_RESIDENCY_H

#include <functional>
#include <mutex>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ps4_gnm_backend.h"

namespace ps4gnm {

static_assert(kGnmResidencyClasses <= 32, "a queue takes at most 32 residency sets");

class GnmResidency {
public:
    bool Init(id<MTLDevice> dev, std::string* why);
    id<MTLResidencySet> Set(GnmResidencyClass c) const { return sets_[(int)c]; }
    // Adds a to class c's set (again after a Remove whose seq has not completed: the removal is
    // cancelled). An allocation held in another class's set aborts.
    void Add(id<MTLAllocation> a, GnmResidencyClass c);
    // a leaves its set at the first Retire with completed_seq >= after_seq; a second Remove before
    // that keeps the later of the two seqs. Removals retire in seq order, whatever the order of
    // the calls. Unknown allocations: ignored.
    void Remove(id<MTLAllocation> a, uint64_t after_seq);
    void Retire(uint64_t completed_seq);
    void Commit(); // [set commit] for every changed set (applies due removals: see above)
    void NoteFrame(); // a frame ended: the next Commit applies the due removals (frame batching)
    void SetSafe(bool on);       // PS4_GNM_RES_SAFE (default on); off: removals at Retire, as before
    void SetFrameBatch(bool on); // PS4_GNM_RES_FRAME_COMMIT
    void SetJournal(bool on);    // count commits that remove and add one allocation
    uint64_t JournalViolations() const;
    size_t DoomedCount() const;  // due removals not yet committed (their allocations still listed)
    uint64_t RemovalCommits() const; // commits that carried removals
    ~GnmResidency();
    // In a set (held or waiting for its removal): a itself, or for a texture view its parent
    // texture, for a texture over a buffer that buffer.
    bool Contains(id<MTLAllocation> a) const;
    // Resident for the whole of seq: Contains, and not waiting for a removal due before seq ends
    // (removed after seq or later: a removal after seq N may retire while N + 1 runs).
    bool ResidentFor(id<MTLAllocation> a, uint64_t seq) const;
    size_t Count() const;        // allocations in the sets (held + waiting for removal)
    size_t Count(GnmResidencyClass c) const; // of those, class c's (walks them)
    size_t PendingCount() const; // waiting for removal
    uint64_t AllocatedSize() const;
    void Probe(GnmResidencyProbe* out, bool top) const; // PS4_GNM_OOM_PROBE
    // PS4_GNM_RESIDENCY_CHECK diagnostics: remember the allocations Retire took out of their set
    // (address only, so a new object at the same address may match; bounded), for the ASSERT line.
    void TrackRemoved(bool on);
    struct RemovedInfo {
        uint64_t after_seq = 0;     // the seq its removal waited for
        uint64_t completed_seq = 0; // the completed seq of the Retire that took it out
    };
    bool WasRemoved(const void* a, RemovedInfo* out) const;
    // the allocation that makes a resident (a texture view's root, a linear texture's buffer); nil: a
    static id<MTLAllocation> Base(id<MTLAllocation> a);

    // ---- PS4_GNM_RES_TRIM (ps4_gnm_restrim.h; default off: class mask 0 trims nothing). A trimmed
    // allocation is held (Count, a strong reference, its class) but in no set: it is not resident
    // (Contains / ResidentFor false) until Touch or Add puts it back.
    // Bit (1 << class): the classes Trim may take (never Builtin in the backend: built-ins are reached
    // through addresses inside other buffers, which no bind names).
    void SetTrimClasses(uint8_t mask);
    // a is never trimmed (screen textures, the upload arena's chunks)
    void Pin(id<MTLAllocation> a);
    // A use of a (or of its Base) by work recorded now: frame = the backend's frame, q = the queue it
    // is recorded for, gen = q's final submits so far (the use belongs to submit gen + 1). A trimmed
    // allocation goes back into its set (true: put back; the next Commit applies it), a trim waiting
    // for its seq is cancelled; a release (Remove) is never cancelled. Unknown allocations: ignored.
    bool Touch(id<MTLAllocation> a, uint64_t frame, int q, uint32_t gen);
    // The same for a pointer that may name a freed object (a table slot's buffer): looked up only,
    // never dereferenced unless an entry (which holds the object) matches. No Base lookup.
    bool TouchKnown(const void* a, uint64_t frame, int q, uint32_t gen);
    // End of frame `frame`: every held allocation of a trimmable class, not pinned, not trimmed,
    // unused since a frame <= frame - idle_frames, whose uses all belong to submitted groups (for each
    // queue q: gen[q] >= the submit its last use belonged to), leaves its set at the first Retire with
    // completed_seq >= after_seq (the last seq submitted: every such use has a seq <= it). Returns the
    // number scheduled.
    size_t Trim(uint64_t frame, uint32_t idle_frames, const uint32_t gen[2], uint64_t after_seq);
    bool Trimmed(id<MTLAllocation> a) const;
    // PS4_GNM_RESIDENCY_CHECK's line: a (an allocation key) is trimmed, idle since *last_frame
    bool TrimmedAt(const void* a, uint64_t* last_frame) const;
    struct TrimStats {
        uint64_t trimmed_now = 0, trimmed_bytes = 0; // out of their sets now (bytes: allocatedSize at the trim)
        uint64_t trims = 0, readds = 0;              // since start: trims that retired, put back by a use or Add
    };
    TrimStats TrimInfo() const;

private:
    struct Entry {
        id<MTLAllocation> a;
        uint8_t cls;
        uint64_t remove_after; // 0: held; else the seq its removal waits for
        // PS4_GNM_RES_TRIM
        bool soft = false;     // the waiting removal is a trim (Retire keeps the entry, trimmed)
        bool trimmed = false;  // out of its set, still held
        bool pinned = false;
        uint64_t last_frame = 0;
        uint32_t use_gen[2] = {0, 0}; // per queue: the submit (gen + 1) of the last use; 0: none
        uint64_t trimmed_bytes = 0;
    };
    bool TouchLocked(std::unordered_map<const void*, Entry>::iterator it, uint64_t frame, int q, uint32_t gen);
    void PutBackLocked(Entry& e);
    using Pending = std::pair<uint64_t, const void*>; // (after_seq, allocation)
    mutable std::mutex mu_;
    bool inited_ = false;
    id<MTLResidencySet> sets_[kGnmResidencyClasses] = {};
    bool dirty_[kGnmResidencyClasses] = {};
    std::unordered_map<const void*, Entry> entries_;
    // removals by seq (a min-heap: the smallest after_seq on top)
    std::priority_queue<Pending, std::vector<Pending>, std::greater<Pending>> pending_;
    bool track_removed_ = false;
    // safe path: removals due but not committed (strong reference until after the removing commit)
    struct Doomed {
        id<MTLAllocation> a;
        uint8_t cls;
    };
    static constexpr size_t kDoomedFlush = 1024;
    std::unordered_map<const void*, Doomed> doomed_;
    // PS4_GNM_RES_TRIM with the safe order: trimmed entries whose set removal waits for the next Commit (a put-back
    // before it cancels the removal, so one commit never removes and adds the same allocation)
    std::unordered_set<const void*> trim_doomed_;
    bool safe_ = true, frame_batch_ = false, frame_due_ = false;
    uint64_t removal_commits_ = 0;
    // journal: per set, the allocations added / removed since its last commit
    bool journal_ = false;
    uint64_t journal_violations_ = 0;
    std::unordered_map<const void*, uint8_t> journal_ops_[kGnmResidencyClasses]; // bit 1 add, bit 2 remove
    void JournalNote(int cls, const void* k, uint8_t bit);
    void CommitLocked(bool removals);
    std::unordered_map<const void*, RemovedInfo> removed_;
    uint8_t trim_mask_ = 0;
    uint64_t frame_ = 0; // the last frame Trim or Touch was given (Add's last_frame)
    TrimStats trim_;
};

} // namespace ps4gnm

#endif // PS4_GNM_RESIDENCY_H
