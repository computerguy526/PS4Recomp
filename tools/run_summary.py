#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""One line per run: presents, mean fps (perf lines), hitches, hitches with compile, last gate (live compiles),
pending-compile skips.  run_summary.py <stderr.txt>..."""
import re, sys

def summ(f):
    fps, hit, hitc, gate, tot = [], 0, 0, "", ""
    for l in open(f, errors="replace"):
        m = re.search(r"perf: ([\d.]+) fps over last", l)
        if m: fps.append(float(m.group(1)))
        if "hitch: frame" in l:
            hit += 1
            m = re.search(r"shaders (\d+) .*pipelines (\d+)", l)
            if m and (int(m.group(1)) or int(m.group(2))): hitc += 1
        if "[gnm-gate]" in l: gate = l
        if "totals: draws" in l: tot = l
    g = lambda k: (re.search(k + r"=(\d+)", gate) or [0, "?"])[1]
    t = re.search(r"present #(\d+).*skipped (\d+) \(pending compile (\d+)\) shaders (\d+) pipelines (\d+)", tot)
    return "%s: presents %s mean %.1f fps (%d samples, min %.0f) hitches %d (with compile %d) live=%s libs=%s render=%s compute=%s | skipped pending-compile %s, shaders %s pipelines %s" % (
        f.split("/")[-2], t[1] if t else "?", sum(fps) / max(len(fps), 1), len(fps), min(fps or [0]), hit, hitc,
        g("live"), g("live_libs"), g("live_render"), g("live_compute"), t[3] if t else "?", t[4] if t else "?", t[5] if t else "?")

for f in sys.argv[1:]:
    print(summ(f))
