#!/usr/bin/env python3
# Unit test of warm_union.py on synthetic cache dirs (no game content).  python3 -I tools/warm_union_unit.py
import os, struct, sys, tempfile, unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import warm_union as w

def mk(d, texts, recs, hashes):
    os.makedirs(os.path.join(d, "msl"))
    for t in texts:
        open(os.path.join(d, "msl", "%016x.metal" % t), "w").write("x%d" % t)
    with open(os.path.join(d, "msl", "pipelines.rec"), "wb") as f:
        for r in recs:
            f.write(struct.pack("<I", len(r)) + r)
        f.write(b"\x40\0\0\0abc")  # cut-off last record
    with open(os.path.join(d, "msl", "pipelines.bin"), "wb") as f:
        for h in hashes:
            f.write(struct.pack("<Q", h))

class T(unittest.TestCase):
    def test_union(self):
        with tempfile.TemporaryDirectory() as t:
            a, b, o = [os.path.join(t, n) for n in "abo"]
            mk(a, [1, 2, 3], [b"k1", b"k2"], [10, 11]); mk(b, [3, 4], [b"k2", b"k3"], [11, 12])
            os.makedirs(o)
            r = w.union(o, [a, b], None, True)
            self.assertEqual((r["texts"], r["records"], r["hashes"]), (4, 3, 3))
            self.assertFalse(os.listdir(o))  # dry run writes nothing
            r = w.union(o, [a, b])
            self.assertEqual((r["added_texts"], r["added_records"]), (4, 3))
            self.assertEqual(sorted(os.listdir(os.path.join(o, "msl")))[:4], ["%016x.metal" % i for i in (1, 2, 3, 4)])
            self.assertEqual(len(w.records(os.path.join(o, "msl", "pipelines.rec"))), 3)
            self.assertEqual(w.hashes(os.path.join(o, "msl", "pipelines.bin")), {10, 11, 12})
            r = w.union(o, [a, b])  # idempotent
            self.assertEqual((r["added_texts"], r["added_records"]), (0, 0))
            self.assertEqual(len(w.records(os.path.join(o, "msl", "pipelines.rec"))), 3)
            self.assertEqual(w.hashes(os.path.join(o, "msl", "pipelines.bin")), {10, 11, 12})
    def test_out_is_input(self):
        with tempfile.TemporaryDirectory() as t:
            a, b = os.path.join(t, "a"), os.path.join(t, "b")
            mk(a, [1], [b"k1"], [1]); mk(b, [2], [b"k2"], [2])
            r = w.union(a, [a, b])
            self.assertEqual((r["texts"], r["added_texts"], r["added_records"]), (2, 1, 1))
            self.assertEqual(len(w.records(os.path.join(a, "msl", "pipelines.rec"))), 2)
    def test_missing_dirs(self):
        with tempfile.TemporaryDirectory() as t:
            r = w.union(os.path.join(t, "o"), [os.path.join(t, "none")])
            self.assertEqual((r["texts"], r["records"]), (0, 0))

if __name__ == "__main__":
    unittest.main()
