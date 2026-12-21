#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Union of the title caches of several runs/runtimes into one warm list.

  warm_union.py [--gnm-record BIN] [--dry-run] <out-cache-dir> <in-cache-dir>...

A cache dir is <home>/Library/Caches/PS4Recomp/<TITLE>/. What is merged (each thing once):
  msl/<fnv64>.metal   Metal texts the renderer compiled (named by the hash of their text; copied when missing)
  msl/pipelines.rec   pipeline states as {u32 n, key[n]}* (ps4_gnm_pipeline_state.h), appended when new
  msl/pipelines.bin   u64 stable hashes of the pipelines known to the archive (union)
  guest.rec           guest shader/pipeline record, merged with gnm-record when given (it is the translator's input);
                      it carries the tessellation sets (kTessSet) too: the runtime's prepare compiles their LS/HS/DS
                      and mesh tessellation functions into mlib/ from it (PrepareTessSets), so harvested sets ship
What is not merged: mlib/ (library store) and msl/pipelines-*.metalar (Metal binary archives) are derived: the
runtime rebuilds them at start from the texts and records (ps4_gnm_prepare.h), per OS/GPU.
The output may be one of the inputs. Nothing in the inputs is changed. Prints one line per input and the union.
No game content is read except what the caches already hold (texts, records) - they stay in the cache dirs.
"""
import os, shutil, struct, subprocess, sys


def texts(d):
    p = os.path.join(d, "msl")
    if not os.path.isdir(p):
        return {}
    return {f: os.path.join(p, f) for f in os.listdir(p) if len(f) == 22 and f.endswith(".metal")}


def records(path):
    """The records of a pipelines.rec as bytes (n + key); a cut-off last record is ignored."""
    try:
        b = open(path, "rb").read()
    except OSError:
        return []
    out, at = [], 0
    while at + 4 <= len(b):
        (n,) = struct.unpack_from("<I", b, at)
        if n == 0 or at + 4 + n > len(b):
            break
        out.append(b[at:at + 4 + n])
        at += 4 + n
    return out


def hashes(path):
    try:
        b = open(path, "rb").read()
    except OSError:
        return set()
    return {struct.unpack_from("<Q", b, i)[0] for i in range(0, len(b) - 7, 8)}


def union(out, ins, gnm_record=None, dry=False):
    rep = {"inputs": [], "texts": 0, "records": 0, "hashes": 0, "added_texts": 0, "added_records": 0}
    all_t, all_r, all_h = {}, {}, set()
    for d in [out] + [i for i in ins if os.path.abspath(i) != os.path.abspath(out)]:
        t = texts(d)
        r = records(os.path.join(d, "msl", "pipelines.rec"))
        h = hashes(os.path.join(d, "msl", "pipelines.bin"))
        rep["inputs"].append((d, len(t), len(r), len(h)))
        for k, v in t.items():
            all_t.setdefault(k, v)
        for x in r:
            all_r.setdefault(x, True)
        all_h |= h
    have_t = set(texts(out))
    have_l = records(os.path.join(out, "msl", "pipelines.rec"))
    have_r = set(have_l)
    have_h = hashes(os.path.join(out, "msl", "pipelines.bin"))
    rep["texts"], rep["records"], rep["hashes"] = len(all_t), len(all_r), len(all_h)
    rep["added_texts"] = len(set(all_t) - have_t)
    new_r = [x for x in all_r if x not in have_r]
    rep["added_records"] = len(new_r)
    if dry:
        return rep
    msl = os.path.join(out, "msl")
    os.makedirs(msl, exist_ok=True)
    for k in set(all_t) - have_t:
        tmp = os.path.join(msl, k + ".tmp%d" % os.getpid())
        shutil.copyfile(all_t[k], tmp)
        os.rename(tmp, os.path.join(msl, k))
    if new_r:
        # rewritten whole (a cut-off last record would hide appended ones), then renamed
        tmp = os.path.join(msl, "pipelines.rec.tmp%d" % os.getpid())
        with open(tmp, "wb") as f:
            f.write(b"".join(have_l + new_r))
        os.rename(tmp, os.path.join(msl, "pipelines.rec"))
    if all_h - have_h:
        with open(os.path.join(msl, "pipelines.bin"), "ab") as f:
            f.write(b"".join(struct.pack("<Q", x) for x in sorted(all_h - have_h)))
    recs = [os.path.join(d, "guest.rec") for d in [out] + ins if os.path.exists(os.path.join(d, "guest.rec"))]
    recs = list(dict.fromkeys(os.path.abspath(r) for r in recs))
    if gnm_record and len(recs) > 1 or (gnm_record and recs and not os.path.exists(os.path.join(out, "guest.rec"))):
        tmp = os.path.join(out, "guest.rec.new")
        r = subprocess.run([gnm_record, "merge", tmp] + recs, capture_output=True, text=True)
        if r.returncode == 0:
            os.replace(tmp, os.path.join(out, "guest.rec"))
            rep["guest"] = r.stdout.strip()
        else:
            rep["guest"] = "merge failed: " + r.stderr.strip()
    return rep


def main(argv):
    gr, dry, a = None, False, argv[1:]
    while a and a[0].startswith("--"):
        if a[0] == "--gnm-record":
            gr = a[1]; a = a[2:]
        elif a[0] == "--dry-run":
            dry = True; a = a[1:]
        else:
            break
    if len(a) < 2:
        print(__doc__); return 2
    rep = union(a[0], a[1:], gr, dry)
    for d, t, r, h in rep["inputs"]:
        print("input %s: texts=%d pipeline_records=%d pipeline_hashes=%d" % (d, t, r, h))
    print("union: texts=%d (+%d new in out) pipeline_records=%d (+%d new) pipeline_hashes=%d" % (
        rep["texts"], rep["added_texts"], rep["records"], rep["added_records"], rep["hashes"]))
    if "guest" in rep:
        print("guest.rec: " + rep["guest"])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
