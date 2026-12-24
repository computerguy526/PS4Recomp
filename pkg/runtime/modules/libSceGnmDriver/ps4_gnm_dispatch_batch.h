// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PS4Recomp - deferred dispatches of one compute encoder, replayed phase by phase.
 *
 * The tessellation pre-pass of every tessellated draw is LS -> barrier -> HS (tiny dispatches): ~550 draws a
 * frame meant ~550 barriers, each draining the GPU. A "group" is what one draw recorded after its LS: its
 * barriers split it into phases (phase 0 before the first barrier). At a flush, phase p of every group runs,
 * in group order, then one barrier, then phase p + 1 of every group: 550 barriers become one (the groups must
 * not depend on each other; each draw's pre-pass has its own scratch buffers).
 *
 * The backend's argument table is snapshotted at every deferred dispatch (Slots). Replay writes only the slots
 * that differ from what the table holds at that point, and afterwards puts back what the renderer last bound
 * (the mirror), so the renderer's binding caches stay right. No Metal here: Writer is any type with
 *   void Pso(P p); void Buf(int i, uint64_t v); void Tex(int i, uint64_t v); void Samp(int i, uint64_t v);
 *   void Dispatch(const Item& it); void Barrier();
 * Tested by tests/gnm_metal_test/dispatch_batch.cpp.
 */
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ps4gnm_batch {

// A compute argument table: buffer addresses, texture and sampler resource ids (0: none).
struct Slots {
    static constexpr int kBuf = 31, kTex = 128, kSamp = 16;
    uint64_t buf[kBuf] = {}, tex[kTex] = {}, samp[kSamp] = {};
    // highest slot + 1 ever written (what a snapshot copies)
    int nbuf = 0, ntex = 0, nsamp = 0;
    void SetBuf(int i, uint64_t v) {
        buf[i] = v;
        nbuf = std::max(nbuf, i + 1);
    }
    void SetTex(int i, uint64_t v) {
        tex[i] = v;
        ntex = std::max(ntex, i + 1);
    }
    void SetSamp(int i, uint64_t v) {
        samp[i] = v;
        nsamp = std::max(nsamp, i + 1);
    }
};

enum class Kind : uint8_t { Threads, Groups };

template <class P>
struct Item {
    P pso{};
    Kind kind = Kind::Threads;
    uint64_t size[3] = {1, 1, 1}, tpt[3] = {1, 1, 1};
    uint32_t group = 0, phase = 0;
    size_t at = 0; // its snapshot in Batch::pool: nbuf, ntex, nsamp, then the slots
};

template <class P>
class Batch {
public:
    bool Empty() const { return items_.empty() && !open_barriers_; }
    size_t Items() const { return items_.size(); }
    uint32_t Groups() const { return groups_; }
    bool Recording() const { return recording_; }
    uint32_t Phase() const { return phase_; } // the recording group's phase so far

    // A draw's deferred work starts / ends.
    void Begin() {
        recording_ = true;
        phase_ = 0;
        ++groups_;
    }
    void End() { recording_ = false; }

    // While recording: a barrier ends the phase; a dispatch joins the current one with a snapshot of `t`.
    void Barrier() {
        ++phase_;
        if (phase_ > max_phase_) max_phase_ = phase_;
        open_barriers_ = true;
    }
    void Dispatch(const P& pso, Kind k, const uint64_t size[3], const uint64_t tpt[3], const Slots& t) {
        Item<P> it;
        it.pso = pso;
        it.kind = k;
        memcpy(it.size, size, sizeof(it.size));
        memcpy(it.tpt, tpt, sizeof(it.tpt));
        it.group = groups_ - 1;
        it.phase = phase_;
        it.at = pool_.size();
        pool_.push_back((uint64_t)t.nbuf);
        pool_.push_back((uint64_t)t.ntex);
        pool_.push_back((uint64_t)t.nsamp);
        pool_.insert(pool_.end(), t.buf, t.buf + t.nbuf);
        pool_.insert(pool_.end(), t.tex, t.tex + t.ntex);
        pool_.insert(pool_.end(), t.samp, t.samp + t.nsamp);
        items_.push_back(it);
    }

    // At the flush, before Replay: a dispatch of a group of its own at `phase` (after every group's earlier phases,
    // with the barriers between them), bound as `t` (PS4_GNM_TESS_MULTI: one kernel over the draws' jobs).
    void Append(uint32_t phase, const P& pso, Kind k, const uint64_t size[3], const uint64_t tpt[3], const Slots& t) {
        const uint32_t g = groups_, p = phase_;
        const bool r = recording_;
        groups_ = g + 1; // its own group: Dispatch files it under groups_ - 1
        phase_ = phase;
        recording_ = false;
        Dispatch(pso, k, size, tpt, t);
        groups_ = g + 1;
        phase_ = p;
        recording_ = r;
        if (phase > max_phase_) max_phase_ = phase;
        if (phase > 0) open_barriers_ = true;
    }

    // Replays everything recorded: phase by phase, one barrier between phases (and one before phase 1 even
    // when phase 0 is empty: the groups' first barrier orders them after the work before the flush). `table`
    // is what the argument table holds (the renderer's last binds); it holds that again afterwards, and the
    // pipeline `cur` is set back. Returns the barriers issued.
    template <class W>
    uint32_t Replay(const Slots& table, const P& cur, W& w) {
        uint32_t barriers = 0;
        if (Empty()) return 0;
        Slots now = table; // what the table holds while replaying
        P now_pso = cur;
        bool pso_known = true;
        std::vector<std::vector<size_t>> by_phase(max_phase_ + 1);
        for (size_t i = 0; i < items_.size(); ++i) by_phase[items_[i].phase].push_back(i); // group order kept
        for (uint32_t p = 0; p <= max_phase_; ++p) {
            if (p > 0) {
                w.Barrier();
                ++barriers;
            }
            for (size_t i : by_phase[p]) {
                const Item<P>& it = items_[i];
                if (!pso_known || !(now_pso == it.pso)) {
                    w.Pso(it.pso);
                    now_pso = it.pso;
                    pso_known = true;
                }
                const uint64_t* s = &pool_[it.at];
                const int nb = (int)s[0], nt = (int)s[1], ns = (int)s[2];
                const uint64_t* b = s + 3;
                const uint64_t* t = b + nb;
                const uint64_t* m = t + nt;
                // slots past the snapshot's marks were never written before it: 0 then
                for (int k = 0; k < std::max(nb, now.nbuf); ++k) {
                    const uint64_t v = k < nb ? b[k] : 0;
                    if (now.buf[k] != v) w.Buf(k, v), now.SetBuf(k, v);
                }
                for (int k = 0; k < std::max(nt, now.ntex); ++k) {
                    const uint64_t v = k < nt ? t[k] : 0;
                    if (now.tex[k] != v) w.Tex(k, v), now.SetTex(k, v);
                }
                for (int k = 0; k < std::max(ns, now.nsamp); ++k) {
                    const uint64_t v = k < ns ? m[k] : 0;
                    if (now.samp[k] != v) w.Samp(k, v), now.SetSamp(k, v);
                }
                w.Dispatch(it);
            }
        }
        for (int k = 0; k < now.nbuf; ++k)
            if (now.buf[k] != (k < table.nbuf ? table.buf[k] : 0)) w.Buf(k, k < table.nbuf ? table.buf[k] : 0);
        for (int k = 0; k < now.ntex; ++k)
            if (now.tex[k] != (k < table.ntex ? table.tex[k] : 0)) w.Tex(k, k < table.ntex ? table.tex[k] : 0);
        for (int k = 0; k < now.nsamp; ++k)
            if (now.samp[k] != (k < table.nsamp ? table.samp[k] : 0)) w.Samp(k, k < table.nsamp ? table.samp[k] : 0);
        if (!(now_pso == cur)) w.Pso(cur);
        Clear();
        return barriers;
    }

    void Clear() {
        items_.clear();
        pool_.clear();
        groups_ = 0;
        phase_ = max_phase_ = 0;
        open_barriers_ = false;
        // a draw still recording (an encoder ended in its middle) goes on in a new group
        if (recording_) groups_ = 1;
    }

private:
    std::vector<Item<P>> items_;
    std::vector<uint64_t> pool_;
    uint32_t groups_ = 0, phase_ = 0, max_phase_ = 0;
    bool recording_ = false, open_barriers_ = false;
};

// What a draw opened on the backend (B: GnmBackend) for batching, closed when the draw leaves by any path. A group
// still recording after its draw returned early (a failed bind) went on capturing every later dispatch and barrier
// of the target until the next pre-pass's DeferEnd, and a DeferKeep(true) left set kept them from being flushed
// before work that reads their results. open: DeferBegin said yes and DeferEnd is still due; keep: DeferKeep(true)
// is still set. The draw clears a flag when it does the step itself.
template <class B>
struct DeferGuard {
    B* be = nullptr;
    bool open = false, keep = false;
    explicit DeferGuard(B* b) : be(b) {}
    DeferGuard(const DeferGuard&) = delete;
    DeferGuard& operator=(const DeferGuard&) = delete;
    ~DeferGuard() {
        if (!be) return;
        if (open) be->DeferEnd();
        if (keep) be->DeferKeep(false);
    }
};

} // namespace ps4gnm_batch
