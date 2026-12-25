// SPDX-License-Identifier: GPL-2.0-or-later
// PS4Recomp - residency sets of the Metal 4 backend (ps4_gnm_residency.h).
#include "ps4_gnm_residency.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

namespace ps4gnm {

static const char* const kSetNames[kGnmResidencyClasses] = {"gnm guest memory", "gnm textures", "gnm built-ins"};

[[noreturn]] static void Fatal(const char* what, id<MTLAllocation> a) {
    fprintf(stderr, "[gnm-draw] FATAL: GnmResidency: %s (allocation %p '%s')\n", what, (__bridge const void*)a,
            [(id)a respondsToSelector:@selector(label)] ? [[(id)a label] UTF8String] : "");
    abort();
}

bool GnmResidency::Init(id<MTLDevice> dev, std::string* why) {
    for (int i = 0; i < kGnmResidencyClasses; ++i) {
        MTLResidencySetDescriptor* d = [MTLResidencySetDescriptor new];
        d.label = [NSString stringWithUTF8String:kSetNames[i]];
        d.initialCapacity = 256;
        NSError* err = nil;
        sets_[i] = [dev newResidencySetWithDescriptor:d error:&err];
        if (!sets_[i]) {
            if (why) *why = err ? err.localizedDescription.UTF8String : "newResidencySetWithDescriptor failed";
            return false;
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    inited_ = true;
    return true;
}

GnmResidency::~GnmResidency() {
    // due removals: out of their sets before the references go (the sets die with this object)
    std::lock_guard<std::mutex> lk(mu_);
    if (inited_ && !doomed_.empty()) CommitLocked(true);
}

void GnmResidency::JournalNote(int cls, const void* k, uint8_t bit) {
    if (journal_) journal_ops_[cls][k] |= bit;
}

void GnmResidency::Add(id<MTLAllocation> a, GnmResidencyClass c) {
    if (!a) return; // never a nil entry in a set
    std::lock_guard<std::mutex> lk(mu_);
    if (!inited_) Fatal("Add before a successful Init", a);
    const void* k = (__bridge const void*)a;
    if (auto d = doomed_.find(k); d != doomed_.end()) {
        if (d->second.cls == (uint8_t)c) {
            // its removal was due but not committed: cancelled, no set call (never remove + add in one commit)
            entries_.emplace(k, Entry{a, (uint8_t)c, 0});
            doomed_.erase(d);
            if (track_removed_) removed_.erase(k);
            return;
        }
        // held by another class's set: that removal is committed on its own first
        const int oc = d->second.cls;
        [sets_[oc] removeAllocation:d->second.a];
        JournalNote(oc, k, 2);
        [sets_[oc] commit];
        journal_ops_[oc].clear();
        doomed_.erase(d);
    }
    auto it = entries_.find(k);
    if (it != entries_.end()) {
        if (it->second.cls != (uint8_t)c) Fatal("Add with another class than the set that holds it", a);
        it->second.remove_after = 0; // a pending removal is cancelled (its pending_ record is skipped)
        return;
    }
    entries_.emplace(k, Entry{a, (uint8_t)c, 0});
    if (track_removed_) removed_.erase(k);
    [sets_[(int)c] addAllocation:a];
    JournalNote((int)c, k, 1);
    dirty_[(int)c] = true;
}

void GnmResidency::Remove(id<MTLAllocation> a, uint64_t after_seq) {
    if (!a) return;
    std::lock_guard<std::mutex> lk(mu_);
    if (!inited_) Fatal("Remove before a successful Init", a);
    auto it = entries_.find((__bridge const void*)a);
    if (it == entries_.end()) return;
    // the later seq of two removals wins: a use the earlier one did not cover may be in flight
    it->second.remove_after = std::max<uint64_t>({after_seq, it->second.remove_after, 1});
    pending_.emplace(it->second.remove_after, it->first);
}

void GnmResidency::Retire(uint64_t completed_seq) {
    std::lock_guard<std::mutex> lk(mu_);
    while (!pending_.empty() && pending_.top().first <= completed_seq) {
        const Pending p = pending_.top();
        pending_.pop();
        auto it = entries_.find(p.second);
        // skipped: re-added (remove_after 0) or removed again later (another record follows)
        if (it != entries_.end() && it->second.remove_after == p.first) {
            if (track_removed_) {
                if (removed_.size() >= (1u << 16)) removed_.clear();
                removed_[it->first] = RemovedInfo{p.first, completed_seq};
            }
            if (safe_) {
                doomed_.emplace(it->first, Doomed{it->second.a, it->second.cls}); // removed at the next Commit
            } else {
                [sets_[it->second.cls] removeAllocation:it->second.a];
                JournalNote(it->second.cls, it->first, 2);
                dirty_[it->second.cls] = true;
            }
            entries_.erase(it);
        }
    }
}

void GnmResidency::Commit() {
    std::vector<Doomed> drop; // released after the lock and after the removing commit
    {
        std::lock_guard<std::mutex> lk(mu_);
        const bool removals = !doomed_.empty() && (!frame_batch_ || frame_due_ || doomed_.size() >= kDoomedFlush);
        if (removals) {
            drop.reserve(doomed_.size());
            for (auto& [k, d] : doomed_) drop.push_back(d);
        }
        CommitLocked(removals);
    }
}

void GnmResidency::CommitLocked(bool removals) {
    if (removals) {
        for (auto& [k, d] : doomed_) {
            [sets_[d.cls] removeAllocation:d.a];
            JournalNote(d.cls, k, 2);
            dirty_[d.cls] = true;
        }
        removal_commits_++;
        frame_due_ = false;
    }
    for (int i = 0; i < kGnmResidencyClasses; ++i) {
        if (journal_) {
            for (auto& [k, ops] : journal_ops_[i])
                if (ops == 3) journal_violations_++;
            journal_ops_[i].clear();
        }
        if (dirty_[i]) {
            [sets_[i] commit];
            dirty_[i] = false;
        }
    }
    if (removals) doomed_.clear(); // the references go only now (Commit's copy outlives the lock)
}

void GnmResidency::NoteFrame() {
    std::lock_guard<std::mutex> lk(mu_);
    frame_due_ = true;
}

void GnmResidency::SetSafe(bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!on && !doomed_.empty()) CommitLocked(true);
    safe_ = on;
}

void GnmResidency::SetFrameBatch(bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    frame_batch_ = on;
}

void GnmResidency::SetJournal(bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    journal_ = on;
    for (auto& j : journal_ops_) j.clear();
}

uint64_t GnmResidency::JournalViolations() const {
    std::lock_guard<std::mutex> lk(mu_);
    return journal_violations_;
}

size_t GnmResidency::DoomedCount() const {
    std::lock_guard<std::mutex> lk(mu_);
    return doomed_.size();
}

uint64_t GnmResidency::RemovalCommits() const {
    std::lock_guard<std::mutex> lk(mu_);
    return removal_commits_;
}

// The allocation that makes a resident: the root of a texture view's parents (a view of a view has
// the inner view as its parentTexture, and only the root is in a set), or a linear texture's buffer
// (nil: a is its own allocation).
static id<MTLAllocation> BaseOf(id<MTLAllocation> a) {
    if (![(id)a conformsToProtocol:@protocol(MTLTexture)]) return nil;
    id<MTLTexture> t = (id<MTLTexture>)a;
    id<MTLTexture> root = t;
    while (root.parentTexture) root = root.parentTexture;
    if (root.buffer) return root.buffer;
    return root != t ? root : nil;
}

id<MTLAllocation> GnmResidency::Base(id<MTLAllocation> a) { return a ? BaseOf(a) : nil; }

void GnmResidency::TrackRemoved(bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    track_removed_ = on;
    if (!on) removed_.clear();
}

bool GnmResidency::WasRemoved(const void* a, RemovedInfo* out) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = removed_.find(a);
    if (it == removed_.end()) return false;
    if (out) *out = it->second;
    return true;
}

bool GnmResidency::Contains(id<MTLAllocation> a) const { return a && ResidentFor(a, 0); }

bool GnmResidency::ResidentFor(id<MTLAllocation> a, uint64_t seq) const {
    if (!a) return false;
    const id<MTLAllocation> base = BaseOf(a);
    std::lock_guard<std::mutex> lk(mu_);
    // seq 0: any entry, held or waiting for its removal
    auto held = [&](id<MTLAllocation> x) {
        auto it = entries_.find((__bridge const void*)x);
        return it != entries_.end() && (it->second.remove_after == 0 || it->second.remove_after >= seq);
    };
    return held(a) || (base && held(base)); // a itself (also a view made resident on its own), or its base
}

size_t GnmResidency::Count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return entries_.size();
}

size_t GnmResidency::Count(GnmResidencyClass c) const {
    std::lock_guard<std::mutex> lk(mu_);
    size_t n = 0;
    for (auto& [k, e] : entries_) n += e.cls == (uint8_t)c;
    return n;
}

size_t GnmResidency::PendingCount() const {
    std::lock_guard<std::mutex> lk(mu_);
    size_t n = 0;
    for (auto& [k, e] : entries_) n += e.remove_after != 0;
    return n;
}

uint64_t GnmResidency::AllocatedSize() const {
    std::lock_guard<std::mutex> lk(mu_);
    uint64_t n = 0;
    for (int i = 0; i < kGnmResidencyClasses; ++i) n += sets_[i].allocatedSize;
    return n;
}

void GnmResidency::Probe(GnmResidencyProbe* out, bool top) const {
    static_assert(kGnmResidencyClasses == 3, "GnmResidencyProbe's arrays");
    std::lock_guard<std::mutex> lk(mu_);
    for (int i = 0; i < kGnmResidencyClasses; ++i) out->bytes[i] = sets_[i].allocatedSize;
    for (auto& [k, e] : entries_) {
        out->count[e.cls]++;
        if (e.remove_after) out->pending[e.cls]++;
        if (!top) continue;
        const uint64_t n = e.a.allocatedSize;
        if (n <= out->top_bytes[GnmResidencyProbe::kTop - 1]) continue;
        int at = GnmResidencyProbe::kTop - 1;
        while (at > 0 && out->top_bytes[at - 1] < n) {
            out->top_bytes[at] = out->top_bytes[at - 1];
            memcpy(out->top_label[at], out->top_label[at - 1], sizeof(out->top_label[at]));
            --at;
        }
        out->top_bytes[at] = n;
        NSString* label = [(id)e.a respondsToSelector:@selector(label)] ? [(id)e.a label] : nil;
        snprintf(out->top_label[at], sizeof(out->top_label[at]), "%s/%s", kSetNames[e.cls] + 4,
                 label ? label.UTF8String : "-");
    }
}

} // namespace ps4gnm
