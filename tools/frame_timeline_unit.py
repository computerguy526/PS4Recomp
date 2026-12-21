#!/usr/bin/env python3
"""Unit test for tools/frame_timeline.py on a synthetic timeline (no game data)."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import frame_timeline as ft  # noqa: E402

fails = 0


def check(cond, what):
    global fails
    print(("PASS " if cond else "FAIL ") + what)
    fails += not cond


def F(seq, t, frame=33.3, cp=8.0, **kw):
    vals = {n: 0.0 for n in ft.F_FIELDS}
    vals.update(seq=seq, t=t, frame=frame, cp=cp, enc=10.0, gpu=16.0)
    vals.update(kw)
    return "F " + " ".join(str(vals[n]) for n in ft.F_FIELDS)


def P(seq, render, ready, shown, take=None, due=None, held=0):
    take = render if take is None else take
    due = take if due is None else due
    return f"P {seq} {render} {take} {due} {ready} {shown} {held}"


lines = ["H 1 start 0.0"]
shown = 1000.0
t = 980.0
# 1-3: steady 33.3
for s in range(1, 4):
    lines += [F(s, t), P(s, t, t + 10, shown)]
    t += 33.33
    shown += 33.33
# 4: phase jitter pair: 25 then 41.7, both frames ready early
lines += [F(4, t), P(4, t, t + 2, shown - 8.33)]
t += 33.33
shown += 33.33
lines += [F(5, t - 20), P(5, t - 20, t - 18, shown + 8.33)]
shown5 = shown + 8.33
t += 33.33
# 6: renderer late by a compile burst (frame 60 ms, shader 25 ms)
t6 = shown5 + 33.33 + 5
lines += [F(6, t6, frame=60, cp=45.0, shader_ms=25.0), P(6, t6, t6 + 10, shown5 + 66.66)]
# 7: renderer late, CP idle (guest)
t7 = shown5 + 66.66 + 40
lines += [F(7, t7, frame=70, cp=5.0), P(7, t7, t7 + 8, shown5 + 116.66)]
# 8: in time from the renderer, GPU late
t8 = shown5 + 116.66 + 5
lines += [F(8, t8), P(8, t8, shown5 + 116.66 + 40, shown5 + 158.3)]
# 9: dropped, 10 shown after the gap
lines += [F(9, t8 + 30), P(9, t8 + 30, t8 + 40, 0.0), F(10, t8 + 60), P(10, t8 + 60, t8 + 61, shown5 + 225.0)]
# thread samples
lines += ["T 1500.0 11 12.5 Job_Thread_Hi_0", "T 1500.0 12 3.0 Render_Thread", "garbage line", "F 1 2"]

start, Fr, Pr, Tr = ft.parse(lines)
check(start == 0.0 and len(Fr) == 10 and len(Pr) == 10 and len(Tr) == 2, "parse (bad lines skipped)")
rows = ft.classify(Pr, Fr)
causes = [r[2] for r in rows]
check(causes[:3] == [None, None, None], "steady frames not late: %s" % causes[:3])
check(causes[3] == "present-jitter", "short-long pair = present-jitter: %s" % causes[3])
check(causes[4] == "cp:compile", "renderer late with shader time = cp:compile: %s" % causes[4])
check(causes[5] == "cp:guest", "renderer late, CP idle = cp:guest: %s" % causes[5])
check(causes[6] == "gpu", "handed over in time, GPU late = gpu: %s" % causes[6])
check(causes[7] == "dropped-gap", "interval over a dropped frame = dropped-gap: %s" % causes[7])
r = ft.summarize(start, Fr, Pr, Tr, list_n=3)
check(r["intervals"] == 8 and r["late"] == 5, "counts %d/%d" % (r["intervals"], r["late"]))
check(r["causes"][0][2] >= r["causes"][-1][2], "causes ranked by late ms")
check(abs(r["late_ms"] - sum(c[2] for c in r["causes"])) < 1e-6, "late ms adds up")
check(ft.cp_part(None, 33.3) == "unknown", "no F record = unknown")
check(len(r["worst"]) == 3, "worst list")
# in-run A/B: arms split by the P/F arm field, first frames of a window left out
ab = ["H 1 start 0.0"]
for s in range(0, 40):
    arm = (s // 10) & 1
    sh = 1000.0 + s * 33.33 + (8.33 if arm == 1 and s % 2 else 0.0)  # arm B jitters
    ab.append(F(s, sh - 60, arm=arm))
    ab.append(P(s, sh - 60, sh - 50, sh) + " %d" % arm)
st, Fa, Pa, Ta = ft.parse(ab)
ra = ft.summarize(st, Fa, Pa, Ta, arm=0, settle=2)
rb = ft.summarize(st, Fa, Pa, Ta, arm=1, settle=2)
check(Fa[3]["arm"] == 0 and Pa[15]["arm"] == 1, "arm parsed from F and P")
check(ra["late"] == 0 and rb["late"] > 0, "A/B split: arm A clean, arm B late (%d/%d)" % (ra["late"], rb["late"]))
check(ra["intervals"] == 17 and rb["intervals"] == 16, "settle frames left out (%d/%d)" % (ra["intervals"], rb["intervals"]))
print("frame_timeline_unit: %d failed" % fails)
sys.exit(1 if fails else 0)
