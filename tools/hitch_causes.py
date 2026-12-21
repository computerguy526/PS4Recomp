#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Splits the "[gnm-draw] hitch:" lines of a run's stderr by cause.  hitch_causes.py <stderr.txt>...
Per hitch frame the cause is the part of the frame the line attributes the most time to:
  compile   shaders + pipelines ms        io      io ms            vm   vm ms
  upload    texture uploads + copied ms   mtlbuf  mtlbuf ms        commit  commits ms
  enc_wait  CP waiting for the encoder (the encoder thread / GPU submit is the long pole)
  cp_work   all CP work minus the above (guest command parsing / draw preparation)
  other     none of them reaches 35 % of the frame (guest-side wait, present pacing, GC)
Prints counts, mean/p95 frame ms, and the mean ms of each part per cause."""
import re, sys, collections

R = {
    "frame": r"hitch: frame ([\d.]+) ms", "at": r"hitch: frame [\d.]+ ms at ([\d.]+) s",
    "shaders": r"shaders \d+ \(([\d.]+) ms", "pipelines": r"pipelines \d+ \(([\d.]+) ms",
    "tex": r"texture uploads \d+ \(([\d.]+) ms", "io": r"; io ([\d.]+)", "vm": r", vm ([\d.]+)",
    "mtlbuf": r"mtlbuf ([\d.]+)", "cp": r"all CP work ([\d.]+)", "enc": r"all encoder work ([\d.]+)",
    "cpwait": r"CP waiting for the encoder ([\d.]+)", "copied": r"copied ([\d.]+)", "commits": r"commits ([\d.]+)",
}


def parse(line):
    d = {}
    for k, p in R.items():
        m = re.search(p, line)
        d[k] = float(m.group(1)) if m else 0.0
    return d


def cause(d):
    parts = {"compile": d["shaders"] + d["pipelines"], "upload": d["tex"] + d["copied"], "io": d["io"], "vm": d["vm"],
             "mtlbuf": d["mtlbuf"], "commit": d["commits"], "enc_wait": d["cpwait"]}
    known = sum(v for k, v in parts.items() if k != "enc_wait")
    parts["cp_work"] = max(0.0, d["cp"] - known - d["cpwait"])
    k = max(parts, key=parts.get)
    return k if parts[k] >= 0.35 * d["frame"] else "other"


def main(files):
    for f in files:
        by, tot = collections.defaultdict(list), 0
        for line in open(f, errors="replace"):
            if "hitch: frame" in line:
                d = parse(line)
                by[cause(d)].append(d)
                tot += 1
        print("%s: %d hitches" % (f, tot))
        for k, v in sorted(by.items(), key=lambda kv: -len(kv[1])):
            fr = sorted(x["frame"] for x in v)
            mean = lambda key: sum(x[key] for x in v) / len(v)
            print("  %-9s n=%4d (%4.1f%%) frame mean %.1f p95 %.1f  | shaders+pso %.1f tex+copy %.1f io %.1f vm %.1f mtlbuf %.1f commits %.1f cp %.1f enc %.1f cpwait %.1f" % (
                k, len(v), 100.0 * len(v) / max(tot, 1), sum(fr) / len(fr), fr[int(0.95 * (len(fr) - 1))], mean("shaders") + mean("pipelines"),
                mean("tex") + mean("copied"), mean("io"), mean("vm"), mean("mtlbuf"), mean("commits"), mean("cp"), mean("enc"), mean("cpwait")))


if __name__ == "__main__":
    main(sys.argv[1:])
