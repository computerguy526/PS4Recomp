#!/usr/bin/env python3
"""Late-frame attribution from a PS4_FRAME_TIMELINE file (pkg/runtime/core/ps4_frame_timeline.h).

    frame_timeline.py <timeline.txt> [--period 33.33] [--from S] [--to S] [--list N] [--json]

Every shown interval longer than the period (+0.1 ms) gets one cause; causes are ranked by
their total late ms (interval - period). Causes:
  (a stage is late when it plus its best-case latency to the display (10th percentile of shown - stage)
   lands more than half a 120 Hz refresh after the frame's slot = previous shown + period)
  present-jitter   every stage in time, shown late right after a short interval (display phase)
  present-display  every stage in time, shown late (display/compositor side)
  pacer            handed over in time, the presenter's own wait (vblank timeline/steps) made it late
  gpu              handed over and presented in time, its GPU work finished late
  cp:<part>        the renderer handed the frame over late; <part> = the largest share of the long
                   renderer frame: compile (shaders, pipelines, expansions), io, vm, textures
                   (made/hashed/copied/uploaded), cp-wait (CP waiting for the encoder), encoder
                   (encoder busy beyond the period), guest (the CP idle: the game's threads were
                   late to submit)
  dropped-gap      the frame before was dropped (no shown time)
Busiest threads (T samples) inside each late interval are given with --list.
"""
import argparse
import json
import statistics
import sys
from collections import defaultdict

F_FIELDS = ("seq t frame cp enc enc_cpu cp_wait gpu shaders shader_ms psos pso_ms uploads upload_ms io vm "
            "mtlbuf texlock shader_fs tex_new tex_hash tex_copy commits expand pending arm").split()


def parse(lines):
    F, P, T = {}, [], []
    start = None
    for ln in lines:
        p = ln.split()
        if not p:
            continue
        k = p[0]
        try:
            if k == "H" and len(p) >= 4:
                start = float(p[3])
            elif k == "F" and len(p) in (len(F_FIELDS), len(F_FIELDS) + 1):
                rec = {n: float(v) for n, v in zip(F_FIELDS, p[1:])}
                rec.setdefault("arm", -1.0)
                F[int(rec["seq"])] = rec
            elif k == "P" and len(p) >= 8:
                P.append({"seq": int(p[1]), "render": float(p[2]), "take": float(p[3]), "due": float(p[4]),
                          "ready": float(p[5]), "shown": float(p[6]), "held": int(p[7]),
                          "arm": int(p[8]) if len(p) > 8 else -1})
            elif k == "T" and len(p) >= 5:
                T.append((float(p[1]), int(p[2]), float(p[3]), p[4]))
        except ValueError:
            continue  # a line cut by a kill
    return start, F, P, T


def cp_part(f, period):
    """The largest share of a long renderer frame (cp:<part>)."""
    if not f:
        return "unknown"
    parts = {
        "compile": f["shader_ms"] + f["pso_ms"] + f["expand"] + f["shader_fs"],
        "io": f["io"],
        "vm": f["vm"] + f["mtlbuf"],
        "textures": f["tex_new"] + f["tex_hash"] + f["tex_copy"] + f["upload_ms"] + f["texlock"],
        "cp-wait": f["cp_wait"],
        "encoder": max(0.0, f["enc"] - period),
    }
    # the CP was idle for the rest of its frame: the game's own threads were late
    parts["guest"] = max(0.0, f["frame"] - f["cp"])
    name, ms = max(parts.items(), key=lambda kv: kv[1])
    return name if ms > 0 else "unknown"


def stage_latency(shown, q=0.1):
    """Best-case latency from each stage to the display (low percentile of shown - stage)."""
    lat = {}
    for k in ("render", "due", "ready"):
        v = sorted(p["shown"] - p[k] for p in shown if p[k] > 0)
        lat[k] = v[int(q * (len(v) - 1))] if v else 0.0
    return lat


def classify(P, F, period=33.33, tol=4.2):
    """[(interval, late_ms, cause, prev_shown, cur)] for every shown interval.

    A stage of frame b was late when that stage plus its best-case latency to the display lands
    more than `tol` after the slot the frame should have had (previous shown + period). The first
    late stage in pipeline order is the cause: render (the renderer handed the flip over late:
    cp:<part>), due (the presenter's own wait: pacer), ready (the GPU work: gpu); none = the
    display side (present-jitter after a short interval, else present-display)."""
    shown = sorted((p for p in P if p["shown"] > 0), key=lambda p: p["shown"])
    seqs_dropped = {p["seq"] for p in P if p["shown"] <= 0}
    lat = stage_latency(shown)
    out = []
    for a, b in zip(shown, shown[1:]):
        iv = b["shown"] - a["shown"]
        late = iv - period
        cause = None
        if late > 0.1:
            slot = a["shown"] + period
            if any(a["seq"] < s < b["seq"] for s in seqs_dropped):
                cause = "dropped-gap"
            elif b["render"] + lat["render"] > slot + tol:
                cause = "cp:" + cp_part(F.get(b["seq"]), period)
            elif b["due"] + lat["due"] > slot + tol:
                cause = "pacer"
            elif b["ready"] > 0 and b["ready"] + lat["ready"] > slot + tol:
                cause = "gpu"
            else:
                prev_iv = out[-1][0] if out else period
                cause = "present-jitter" if prev_iv < period - tol else "present-display"
        out.append((iv, max(0.0, late), cause, a, b))
    return out


def pct(v, q):
    if not v:
        return 0.0
    s = sorted(v)
    return s[min(len(s) - 1, int(q * len(s)))]


def busiest(T, t0, t1, n=3):
    agg = defaultdict(float)
    for t, tid, ms, name in T:
        if t0 < t <= t1 + 50:
            agg[name] += ms
    return sorted(agg.items(), key=lambda kv: -kv[1])[:n]


def summarize(start, F, P, T, period=33.33, t_from=None, t_to=None, list_n=0, arm=None, settle=5):
    rows = classify(P, F, period)
    if arm is not None:
        # intervals wholly inside one arm's window, past its first `settle` frames
        arms = {p["seq"]: p["arm"] for p in P}
        rows = [r for r in rows if r[3]["arm"] == arm and r[4]["arm"] == arm and
                not any(r[4]["seq"] - k >= 0 and arms.get(r[4]["seq"] - k, arm) != arm for k in range(1, settle + 1))]
    if start is not None and (t_from is not None or t_to is not None):
        lo = start + (t_from or 0) * 1000
        hi = start + (t_to or 1e9) * 1000
        rows = [r for r in rows if lo <= r[4]["shown"] <= hi]
    iv = [r[0] for r in rows]
    late = [r for r in rows if r[2]]
    by = defaultdict(lambda: [0, 0.0])
    for r in late:
        by[r[2]][0] += 1
        by[r[2]][1] += r[1]
    res = {
        "intervals": len(iv),
        "late": len(late),
        "late_pct": 100.0 * len(late) / len(iv) if iv else 0.0,
        "over50": sum(1 for x in iv if x > 50.0),
        "p50": pct(iv, 0.5), "p95": pct(iv, 0.95), "p99": pct(iv, 0.99), "max": max(iv) if iv else 0.0,
        "sd": statistics.pstdev(iv) if len(iv) > 1 else 0.0,
        "late_ms": sum(r[1] for r in late),
        "causes": sorted(((c, n, ms) for c, (n, ms) in by.items()), key=lambda x: -x[2]),
    }
    # renderer side (flip to flip on the renderer; valid also when the display shows nothing, e.g. asleep)
    fl = [f for f in F.values() if (start is None or t_from is None or f["t"] >= start + t_from * 1000)
          and (start is None or t_to is None or f["t"] <= start + t_to * 1000)
          and (arm is None or f["arm"] == arm)]
    ff = [f["frame"] for f in fl]
    res["renderer"] = {"flips": len(ff), "over50": sum(1 for x in ff if x > 50), "over100": sum(1 for x in ff if x > 100),
                       "max": max(ff) if ff else 0.0, "p99": pct(ff, 0.99),
                       "mtl_ms": sum(f.get("mtl", 0.0) for f in fl)}
    fr = [F[r[4]["seq"]] for r in rows if r[4]["seq"] in F]
    if fr:
        for k in ("cp", "enc", "gpu"):
            res["mean_" + k] = statistics.mean(f[k] for f in fr)
    if list_n:
        worst = sorted(late, key=lambda r: -r[1])[:list_n]
        res["worst"] = [{"t_s": (r[4]["shown"] - (start or 0)) / 1000.0, "interval": r[0], "cause": r[2],
                         "seq": r[4]["seq"], "threads": busiest(T, r[3]["shown"], r[4]["shown"])} for r in worst]
    return res


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("timeline")
    ap.add_argument("--period", type=float, default=33.33)
    ap.add_argument("--from", dest="t_from", type=float)
    ap.add_argument("--to", dest="t_to", type=float)
    ap.add_argument("--list", type=int, default=0)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--ab", action="store_true", help="in-run A/B (PS4_AB_FRAMES): arm A and arm B side by side")
    a = ap.parse_args(argv)
    with open(a.timeline, errors="replace") as fh:
        start, F, P, T = parse(fh)
    if a.ab:
        for arm, name in ((0, "A (off)"), (1, "B (on)")):
            print(f"== arm {name}")
            report(summarize(start, F, P, T, a.period, a.t_from, a.t_to, a.list, arm=arm), a)
        return 0
    r = summarize(start, F, P, T, a.period, a.t_from, a.t_to, a.list)
    if a.json:
        print(json.dumps(r, indent=1))
        return 0
    report(r, a)
    return 0


def report(r, a):
    print(f"shown intervals {r['intervals']}: late (>{a.period:.1f} ms) {r['late']} ({r['late_pct']:.1f} %), >50 ms {r['over50']}; "
          f"p50 {r['p50']:.1f} p95 {r['p95']:.1f} p99 {r['p99']:.1f} max {r['max']:.1f} sd {r['sd']:.2f} ms; late ms total {r['late_ms']:.0f}")
    rr = r.get("renderer")
    if rr:
        print(f"renderer flips {rr['flips']}: >50 ms {rr['over50']}, >100 ms {rr['over100']}, p99 {rr['p99']:.1f}, max {rr['max']:.1f} ms")
    if "mean_cp" in r:
        print(f"renderer per flip: CP {r['mean_cp']:.1f} ms, encoder {r['mean_enc']:.1f} ms, GPU {r['mean_gpu']:.1f} ms")
    print("cause                 frames   late ms   share")
    for c, n, ms in r["causes"]:
        print(f"{c:20s} {n:7d} {ms:9.0f} {100.0 * ms / r['late_ms'] if r['late_ms'] else 0:6.1f} %")
    for w in r.get("worst", []):
        th = ", ".join(f"{n} {ms:.0f}" for n, ms in w["threads"])
        print(f"  {w['t_s']:7.1f} s  {w['interval']:6.1f} ms  {w['cause']:16s} seq {w['seq']}  busiest: {th}")


if __name__ == "__main__":
    sys.exit(main())
