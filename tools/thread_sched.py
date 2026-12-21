#!/usr/bin/env python3
"""Per-thread CPU and guest-main scheduling from a PS4_FRAME_TIMELINE file, per in-run A/B arm.

    thread_sched.py <timeline.txt> [--from S] [--top N]

T lines: CPU ms of a thread since the previous sample. % of a core = CPU ms / the real length of the sample
slot (time since the previous sample). Before pass 9 the sampler slept with usleep at utility QoS and its
slots were ~150 ms, not 100 ms, so "ms per slot" overstated nothing but was not "% of a core" (tmp/p8/tcpu.py).
S lines (PS4_SCHED_PROBE): guest main thread run/cpu/runq/wait shares and scheduler priority per second.
The arm of a T/S line is the arm of the last F line before it (S lines also carry their own; -2 = mixed).
"""
import argparse
import bisect
import collections
import statistics
import sys


def load(path):
    F, T, S = [], [], []
    for line in open(path, errors="replace"):
        p = line.split()
        if not p:
            continue
        if p[0] == "F" and len(p) > 3:
            F.append((float(p[2]), int(p[-1]) if p[-1].lstrip("-").isdigit() else -1))
        elif p[0] == "T" and len(p) >= 4:
            T.append((float(p[1]), p[2], float(p[3]), " ".join(p[4:])))
        elif p[0] == "S" and len(p) >= 9:
            S.append((float(p[1]), int(p[2]), int(p[3]), float(p[4]), float(p[5]), float(p[6]), float(p[7]), int(p[8])))
    F.sort()
    return F, T, S


def arm_at(F, ft, t):
    i = bisect.bisect_right(ft, t) - 1
    if i < 0:
        return None
    a = F[i][1]
    return a if a in (0, 1) else 0


def summarize(F, T, S, t_from_s=0.0, top=8):
    out = []
    if not F:
        return ["no F lines"]
    ft = [x[0] for x in F]
    start = F[0][0]
    # slots: distinct sample instants; each slot's length = time since the previous instant
    inst = sorted({t for t, _, _, _ in T})
    slot_len = {}
    for a, b in zip(inst, inst[1:]):
        slot_len[b] = b - a
    wall = collections.Counter()
    cpu = collections.defaultdict(collections.Counter)
    names = {}
    for t in inst[1:]:
        if t - start < t_from_s * 1000:
            continue
        a = arm_at(F, ft, t)
        if a is None:
            continue
        wall[a] += slot_len[t]
    for t, tid, ms, nm in T:
        if t - start < t_from_s * 1000 or t not in slot_len:
            continue
        a = arm_at(F, ft, t)
        if a is None:
            continue
        cpu[tid][a] += ms
        names[tid] = nm
    arms = sorted(wall)
    lens = [slot_len[t] for t in inst[1:]]
    if lens:
        out.append("sample slots: p50 %.1f ms, p90 %.1f ms" % (statistics.median(lens), sorted(lens)[int(len(lens) * 0.9)]))
    out.append("all threads: " + ", ".join("arm %d %.0f %% of a core" % (a, 100 * sum(c[a] for c in cpu.values()) / wall[a])
                                             for a in arms if wall[a]))
    for tid, c in sorted(cpu.items(), key=lambda kv: -sum(kv[1].values()))[:top]:
        out.append("  %s %-24s " % (tid, names[tid][:24]) + "  ".join("arm %d %5.1f %%" % (a, 100 * c[a] / wall[a]) for a in arms if wall[a]))
    if S:
        by = collections.defaultdict(list)
        for s in S:
            if s[0] - start < t_from_s * 1000:
                continue
            by[s[1]].append(s)
        out.append("guest main thread (S lines, per second): run = running or runnable, runq = run - cpu")
        for a in sorted(by):
            v = by[a]
            m = lambda i: statistics.mean(x[i] for x in v)
            out.append("  arm %2d: %3d s  run %5.1f %%  cpu %5.1f %%  runq %5.1f %% (p90 %5.1f)  wait %5.1f %%  pri %s" % (
                a, len(v), m(3), m(4), m(5), sorted(x[5] for x in v)[int(len(v) * 0.9)], m(6),
                "/".join(str(p) for p in sorted({x[7] for x in v}))))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("timeline")
    ap.add_argument("--from", dest="t_from", type=float, default=0.0)
    ap.add_argument("--top", type=int, default=8)
    o = ap.parse_args(argv)
    F, T, S = load(o.timeline)
    print("\n".join(summarize(F, T, S, o.t_from, o.top)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
