// SPDX-License-Identifier: GPL-2.0-or-later
// ps4_gnm_dispatch_batch.h: deferred dispatches replay phase by phase with one barrier between
// phases, each dispatch sees exactly the argument table it was recorded with, and the table and pipeline the
// renderer last bound are back afterwards. A simulated encoder (synthetic tessellation pre-passes) checks it.
#include "ps4_gnm_dispatch_batch.h"
#include "ps4_gnm_tess_multi.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {
namespace pb = ps4gnm_batch;
int g_failed = 0;
void Check(bool ok, const std::string& what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    g_failed = 1;
}

// The encoder: its table, pipeline, and what ran ("D<pso>:<buf0>,<buf1>,<tex0>" or "|" for a barrier).
struct Enc {
    pb::Slots table;
    int pso = 0;
    std::vector<std::string> ran;
    size_t writes = 0;
    void Pso(int p) { pso = p, writes++; }
    void Buf(int i, uint64_t v) { table.SetBuf(i, v), writes++; }
    void Tex(int i, uint64_t v) { table.SetTex(i, v), writes++; }
    void Samp(int i, uint64_t v) { table.SetSamp(i, v), writes++; }
    std::string Now() const {
        return "D" + std::to_string(pso) + ":" + std::to_string(table.buf[0]) + "," + std::to_string(table.buf[1]) + "," +
               std::to_string(table.tex[0]) + "," + std::to_string(table.samp[2]);
    }
    void Dispatch(const pb::Item<int>&) { ran.push_back(Now()); }
    void Barrier() { ran.push_back("|"); }
};

// A renderer that binds through `mirror` (the backend keeps it beside the real table) and either runs at once
// (live) or records into the batch.
struct Renderer {
    Enc e;
    pb::Slots mirror;
    pb::Batch<int> batch;
    int cur = 0;
    void Pso(int p) { cur = p, e.Pso(p); }
    void Buf(int i, uint64_t v) { mirror.SetBuf(i, v), e.Buf(i, v); }
    void Tex(int i, uint64_t v) { mirror.SetTex(i, v), e.Tex(i, v); }
    void Samp(int i, uint64_t v) { mirror.SetSamp(i, v), e.Samp(i, v); }
    void Dispatch() {
        static const uint64_t one[3] = {1, 1, 1};
        if (batch.Recording()) batch.Dispatch(cur, pb::Kind::Threads, one, one, mirror);
        else e.ran.push_back(e.Now());
    }
    void Barrier() {
        if (batch.Recording()) batch.Barrier();
        else e.ran.push_back("|");
    }
    void Flush() { batch.Replay(mirror, cur, e); }
};

// draw i: LS (pso 1, buf0 = 100 + i), barrier, HS (pso 2, buf0 = 200 + i, buf1 = 300 + i, tex0 = 7, samp2 = i)
void PrePass(Renderer& r, int i, bool batched) {
    r.Pso(1);
    r.Buf(0, 100 + i);
    r.Dispatch();
    if (batched) r.batch.Begin();
    r.Barrier();
    r.Pso(2);
    r.Buf(0, 200 + i);
    r.Buf(1, 300 + i);
    r.Tex(0, 7);
    r.Samp(2, i);
    r.Dispatch();
    if (batched) r.batch.End();
}

void TestOrderAndState() {
    Renderer live, bat;
    for (int i = 0; i < 4; ++i) PrePass(live, i, false), PrePass(bat, i, true);
    Check(bat.batch.Items() == 4 && bat.batch.Groups() == 4, "4 HS deferred in 4 groups");
    bat.Flush();
    // live: LS0 | HS0 LS1 | HS1 ...; batched: LS0 LS1 LS2 LS3 | HS0 HS1 HS2 HS3
    std::vector<std::string> want = {"D1:100,0,0,0", "D1:101,300,7,0", "D1:102,301,7,1", "D1:103,302,7,2", "|"};
    for (int i = 0; i < 4; ++i)
        want.push_back("D2:" + std::to_string(200 + i) + "," + std::to_string(300 + i) + ",7," + std::to_string(i));
    Check(bat.e.ran == want, "LS at once, one barrier, then every HS with its own bindings");
    size_t bars = 0;
    for (auto& x : live.e.ran) bars += x == "|";
    Check(bars == 4, "the unbatched pre-pass has a barrier per draw");
    // each HS saw the same bindings as unbatched
    std::vector<std::string> hs_live, hs_bat;
    for (auto& x : live.e.ran)
        if (x.rfind("D2", 0) == 0) hs_live.push_back(x);
    for (auto& x : bat.e.ran)
        if (x.rfind("D2", 0) == 0) hs_bat.push_back(x);
    Check(hs_live == hs_bat, "every HS dispatch sees the table it saw unbatched");
    // afterwards: what the renderer last bound
    Check(bat.e.pso == bat.cur && bat.e.table.buf[0] == bat.mirror.buf[0] && bat.e.table.buf[1] == bat.mirror.buf[1] &&
              bat.e.table.tex[0] == bat.mirror.tex[0] && bat.e.table.samp[2] == bat.mirror.samp[2],
          "table and pipeline restored");
    Check(bat.batch.Empty(), "empty after the flush");
    bat.Flush();
    Check(bat.e.ran.size() == want.size(), "an empty flush does nothing");
}

// The compute tessellator's pre-pass (PS4_GNM_TESS_BATCH_KERNELS): LS at once, then a group of HS | count | offsets |
// emit (4 phases), each with its own scratch buffers. Batched over n draws: 4 barriers in all instead of 4 per draw,
// every kernel of a draw after that draw's previous kernel, each seeing its own bindings.
// draw i: LS pso 1 (buf0 100+i); HS pso 2 (buf0 200+i); count pso 3 (buf0 400+i, buf1 counts 500+i); offsets pso 4
// (buf1 500+i, tex0 = offsets 600+i); emit pso 5 (buf1 500+i, tex0 600+i)
void TessKernelPrePass(Renderer& r, int i, bool batched) {
    r.Pso(1), r.Buf(0, 100 + i), r.Dispatch();
    if (batched) r.batch.Begin();
    r.Barrier();
    r.Pso(2), r.Buf(0, 200 + i), r.Dispatch();
    r.Barrier();
    r.Pso(3), r.Buf(0, 400 + i), r.Buf(1, 500 + i), r.Dispatch();
    r.Barrier();
    r.Pso(4), r.Tex(0, 600 + i), r.Dispatch();
    r.Barrier();
    r.Pso(5), r.Dispatch();
    if (batched) r.batch.End();
}

void TestComputeTessKernelPhases() {
    constexpr int n = 6;
    Renderer live, bat;
    for (int i = 0; i < n; ++i) TessKernelPrePass(live, i, false), TessKernelPrePass(bat, i, true);
    Check(bat.batch.Items() == 4 * n && bat.batch.Groups() == n, "HS + 3 kernels deferred per draw");
    bat.Flush();
    size_t bars_live = 0, bars_bat = 0;
    for (auto& x : live.e.ran) bars_live += x == "|";
    for (auto& x : bat.e.ran) bars_bat += x == "|";
    Check(bars_live == 4 * n, "unbatched: 4 barriers per draw: " + std::to_string(bars_live));
    Check(bars_bat == 4, "batched: 4 barriers in all: " + std::to_string(bars_bat));
    // the same dispatches with the same bindings, in phase order: all LS, | all HS, | all count, | ...
    std::vector<std::string> sorted_live, sorted_bat;
    for (auto& x : live.e.ran)
        if (x != "|") sorted_live.push_back(x);
    for (auto& x : bat.e.ran)
        if (x != "|") sorted_bat.push_back(x);
    // LS of draw i > 0 sees draw i-1's later binds in both runs except buf0; compare the deferred ones only
    std::vector<std::string> k_live, k_bat;
    for (auto& x : sorted_live)
        if (x.rfind("D1", 0) != 0) k_live.push_back(x);
    for (auto& x : sorted_bat)
        if (x.rfind("D1", 0) != 0) k_bat.push_back(x);
    std::sort(k_live.begin(), k_live.end());
    std::sort(k_bat.begin(), k_bat.end());
    Check(k_live == k_bat, "every kernel sees the bindings it saw unbatched");
    int phase = 0, last_pso = 1;
    bool ordered = true;
    for (auto& x : bat.e.ran) {
        if (x == "|") {
            ++phase;
            continue;
        }
        const int pso = x[1] - '0';
        if (pso == 1) ordered = ordered && phase == 0;
        else ordered = ordered && pso == phase + 1 && pso >= last_pso;
        last_pso = pso;
    }
    Check(ordered, "phase p holds only the p-th kernel of every draw");
    Check(bat.e.pso == bat.cur && bat.e.table.buf[1] == bat.mirror.buf[1] && bat.e.table.tex[0] == bat.mirror.tex[0],
          "table and pipeline restored");
}

void TestSlotsOnlyLaterBound() {
    // a slot first bound after a deferred dispatch must read as unbound (0) during that dispatch's replay
    Renderer r;
    r.batch.Begin();
    r.Pso(3);
    r.Buf(0, 5);
    r.Dispatch();
    r.batch.End();
    r.Buf(4, 99); // bound later, by live work
    r.Tex(9, 42);
    r.Flush();
    Check(r.e.ran.size() == 1 && r.e.ran[0] == "D3:5,0,0,0", "replayed as recorded");
    Check(r.e.table.buf[4] == 99 && r.e.table.tex[9] == 42, "later binds back after the replay");
}

void TestPhasesAndMinimalWrites() {
    // three phases (two barriers) per group, groups of different length
    Renderer r;
    for (int g = 0; g < 3; ++g) {
        r.batch.Begin();
        for (int ph = 0; ph <= g; ++ph) {
            if (ph) r.Barrier();
            r.Pso(10 + ph);
            r.Buf(0, 1000 * g + ph);
            r.Dispatch();
        }
        r.batch.End();
    }
    r.e.writes = 0;
    r.Flush();
    const std::vector<std::string> want = {"D10:0,0,0,0", "D10:1000,0,0,0", "D10:2000,0,0,0", "|", "D11:1001,0,0,0",
                                           "D11:2001,0,0,0", "|", "D12:2002,0,0,0"};
    Check(r.e.ran == want, "phase-major, group order kept within a phase");
    Check(r.e.writes <= 8 + 2 + 1, "only changed slots are written: " + std::to_string(r.e.writes));
}

void TestEncoderEndsMidGroup() {
    // the encoder ends between a group's barrier and its dispatch: the flush runs the barrier; the dispatch
    // goes into the next batch as phase 0 (the new encoder's start orders it)
    Renderer r;
    r.batch.Begin();
    r.Barrier();
    r.Flush();
    Check(r.e.ran == std::vector<std::string>({"|"}), "the recorded barrier ran");
    r.Pso(4);
    r.Buf(0, 8);
    r.Dispatch();
    r.batch.End();
    Check(r.batch.Items() == 1, "still recording after the flush");
    r.Flush();
    Check(r.e.ran.size() == 2 && r.e.ran[1] == "D4:8,0,0,0", "then the dispatch");
}
// A backend that batches like Metal4Backend (DeferBegin/End/Keep/Flush) over a Renderer, for DeferGuard.
struct FakeBackend {
    Renderer r;
    bool keep = false;
    int ends = 0, keep_offs = 0;
    bool DeferBegin() {
        r.batch.Begin();
        return true;
    }
    void DeferEnd() { r.batch.End(), ends++; }
    void DeferKeep(bool on) { keep = on, keep_offs += !on; }
    void Dispatch() {
        if (!r.batch.Recording() && !keep) r.Flush();
        r.Dispatch();
    }
};

// A pre-pass as ps4_gnm_draw.mm encodes it: LS at once (keep), then the HS deferred; bind_ok false = it returns
// after DeferBegin, before its HS dispatch and DeferEnd (a failed HS bind).
void PrePass(FakeBackend& be, int hs_pso, bool bind_ok) {
    pb::DeferGuard<FakeBackend> guard(&be);
    be.DeferKeep(true);
    guard.keep = true;
    be.r.Pso(1);
    be.Dispatch(); // LS
    be.DeferKeep(false), guard.keep = false;
    guard.open = be.DeferBegin();
    be.r.Barrier();
    if (!bind_ok) return;
    be.r.Pso(hs_pso);
    be.Dispatch(); // HS
    be.DeferEnd();
    guard.open = false;
}

void TestGuardClosesEarlyReturn() {
    FakeBackend be;
    PrePass(be, 7, false);
    Check(be.ends == 1, "an early return ends the group: " + std::to_string(be.ends));
    Check(!be.r.batch.Recording(), "nothing records after the draw that failed");
    // later work of the target (not a pre-pass) runs in order, not into the abandoned group
    be.r.Pso(9);
    be.Dispatch();
    Check(be.r.batch.Items() == 0 && !be.r.e.ran.empty() && be.r.e.ran.back() == "D9:0,0,0,0",
          "a later dispatch runs at once");
}

void TestGuardLeavesNormalPathAlone() {
    FakeBackend be;
    PrePass(be, 7, true);
    Check(be.ends == 1, "DeferEnd once on the normal path: " + std::to_string(be.ends));
    Check(be.keep_offs == 1, "DeferKeep(false) once on the normal path: " + std::to_string(be.keep_offs));
    Check(be.r.batch.Items() == 1, "the HS waits in the batch");
    be.r.Flush();
    Check(!be.r.e.ran.empty() && be.r.e.ran.back() == "D7:0,0,0,0", "then runs");
}

void TestGuardKeep() {
    // left with keep set (the verify mode returns before its DeferKeep(false)): the guard turns it off
    FakeBackend be;
    {
        pb::DeferGuard<FakeBackend> guard(&be);
        be.DeferKeep(true);
        guard.keep = true;
    }
    Check(!be.keep && be.keep_offs == 1, "keep is off after the scope");
    Check(be.ends == 0, "no DeferEnd without a DeferBegin");
}

// PS4_GNM_TESS_MULTI: groups record only LS (at once) and HS (phase 1); at the flush the three multi kernels are
// appended at phases 2, 3, 4 with the job table bound (buf0 jobs, buf1 header; the rest as the renderer left it): 4 barriers, 3 kernel dispatches in
// all instead of 3 per draw, after every HS, and the renderer's table and pipeline are back afterwards. A group with
// per-draw kernels (a draw that could not hand over a job) in the same batch keeps its own order.
void TestMultiAppend() {
    constexpr int n = 5;
    Renderer r;
    for (int i = 0; i < n; ++i) {
        r.Pso(1), r.Buf(0, 100 + i), r.Dispatch();
        r.batch.Begin();
        r.Barrier();
        r.Pso(2), r.Buf(0, 200 + i), r.Dispatch();
        Check(r.batch.Phase() == 1, "the HS is phase 1");
        r.batch.End();
    }
    TessKernelPrePass(r, 9, true); // a per-draw-kernel group: HS phase 1, count 2, offsets 3, emit 4
    pb::Slots t = r.mirror;
    t.SetBuf(0, 7000), t.SetBuf(1, 7001);
    const uint64_t g[3] = {64, 1, 1}, tg[3] = {64, 1, 1};
    r.batch.Append(2, 30, pb::Kind::Threads, g, tg, t);
    r.batch.Append(3, 40, pb::Kind::Groups, g, tg, t);
    r.batch.Append(4, 50, pb::Kind::Threads, g, tg, t);
    Check(r.batch.Items() == (size_t)n + 4 + 3, "n HS + one per-draw group + 3 appended");
    r.Flush();
    size_t bars = 0;
    int phase = 0;
    bool order = true;
    std::vector<std::string> by_phase[6];
    for (auto& x : r.e.ran) {
        if (x == "|") {
            ++bars, ++phase;
            continue;
        }
        if (phase < 6) by_phase[phase].push_back(x);
    }
    // phase 0 = the LS (6) run live before the flush; then | HS x 6 | count9 multi | off9 multi | emit9 multi
    Check(bars == 4, "4 barriers: " + std::to_string(bars));
    order = by_phase[1].size() == (size_t)n + 1 && by_phase[2].size() == 2 && by_phase[3].size() == 2 && by_phase[4].size() == 2;
    Check(order, "phase sizes: HS of all, then per-draw kernel + multi kernel per phase");
    Check(by_phase[2].size() == 2 && by_phase[2][0] == "D3:409,509,0,0" && by_phase[2][1] == "D30:7000,7001,609,0",
          "count: the per-draw group's first, then the multi kernel with the job table");
    Check(by_phase[3].size() == 2 && by_phase[3][1] == "D40:7000,7001,609,0", "offsets multi with the table");
    Check(by_phase[4].size() == 2 && by_phase[4][1] == "D50:7000,7001,609,0", "emit multi with the table");
    Check(r.e.pso == r.cur && r.e.table.buf[0] == r.mirror.buf[0] && r.e.table.buf[1] == r.mirror.buf[1] &&
              r.e.table.tex[0] == r.mirror.tex[0],
          "table and pipeline restored");
    Check(r.batch.Empty(), "empty after the flush");
}

// Append while a draw is still recording (a flush in the middle of a group) leaves that group's recording alone.
void TestMultiAppendKeepsRecording() {
    Renderer r;
    r.batch.Begin();
    r.Barrier();
    r.Pso(2), r.Buf(0, 5), r.Dispatch();
    const uint64_t one[3] = {1, 1, 1};
    r.batch.Append(2, 30, pb::Kind::Threads, one, one, r.mirror);
    Check(r.batch.Recording() && r.batch.Phase() == 1, "still recording at phase 1");
    r.Pso(3), r.Dispatch(); // the group goes on in phase 1
    r.batch.End();
    r.Flush();
    const std::vector<std::string> want = {"|", "D2:5,0,0,0", "D3:5,0,0,0", "|", "D30:5,0,0,0"};
    Check(r.e.ran == want, "the group's dispatches before the appended phase");
}

// The job list: tables of at most cap jobs, patch_first counted per table, the widest offsets threadgroup, and the
// kernels' job lookup (MultiJobOf) finds every patch's job, jobs without patches never.
void TestMultiList() {
    namespace pt = ps4gnm_tess;
    pt::MultiList l;
    const uint32_t patches[7] = {3, 0, 1, 64, 0, 0, 7};
    for (int i = 0; i < 7; ++i) {
        pt::MultiJob j{};
        j.p.patch_count = patches[i];
        j.factors = 0x1000 * (i + 1);
        l.Add(j, 32u << (i % 3));
    }
    auto one = l.Tables(pt::kMultiTableJobs);
    Check(one.size() == 1 && one[0].jobs == 7 && one[0].threads == 75 && one[0].offsets_tg == 128, "one table");
    const pt::MultiHeader* h = (const pt::MultiHeader*)one[0].bytes.data();
    const pt::MultiJob* jobs = (const pt::MultiJob*)(one[0].bytes.data() + sizeof(pt::MultiHeader));
    Check(h->n == 7 && h->total == 75, "header");
    bool ok = true;
    for (uint32_t id = 0; id < 75; ++id) {
        const uint32_t k = pt::MultiJobOf(jobs, h->n, id);
        const uint32_t patch = id - jobs[k].patch_first;
        ok = ok && jobs[k].p.patch_count > 0 && patch < jobs[k].p.patch_count;
        // job k owns ids [patch_first, patch_first + patch_count)
        uint32_t first = 0;
        for (uint32_t q = 0; q < k; ++q) first += patches[q];
        ok = ok && first == jobs[k].patch_first && jobs[k].factors == 0x1000u * (k + 1);
    }
    Check(ok, "every thread finds its own job and patch");
    auto cut = l.Tables(3);
    Check(cut.size() == 3 && cut[0].jobs == 3 && cut[1].jobs == 3 && cut[2].jobs == 1, "cut into tables of 3");
    Check(cut[0].threads == 4 && cut[1].threads == 64 && cut[2].threads == 7, "threads per table");
    const pt::MultiJob* j1 = (const pt::MultiJob*)(cut[1].bytes.data() + sizeof(pt::MultiHeader));
    Check(j1[0].patch_first == 0 && j1[1].patch_first == 64 && j1[2].patch_first == 64, "patch_first per table");
    Check(cut[1].offsets_tg == 128 && cut[2].offsets_tg == 32, "offsets width per table");
    l.Clear();
    Check(l.Empty() && l.Tables(8).empty(), "cleared");
}
} // namespace

int main() {
    TestOrderAndState();
    TestComputeTessKernelPhases();
    TestSlotsOnlyLaterBound();
    TestPhasesAndMinimalWrites();
    TestEncoderEndsMidGroup();
    TestGuardClosesEarlyReturn();
    TestGuardLeavesNormalPathAlone();
    TestGuardKeep();
    TestMultiAppend();
    TestMultiAppendKeepsRecording();
    TestMultiList();
    std::printf("dispatch_batch: %s\n", g_failed ? "FAILED" : "PASS");
    return g_failed;
}
