#!/usr/bin/env python3
# Unit test of hitch_causes.py / run_summary.py on synthetic lines.  python3 -I tools/hitch_causes_unit.py
import os, sys, unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hitch_causes as h

def line(frame, sh=0, pso=0, tex=0, io=0, cp=1, cpwait=0, commits=0, at=None):
    when = "" if at is None else " at %s s" % at
    return ("[gnm-draw] hitch: frame %s ms%s; shaders 1 (%s ms: gcn 0.0, metal 0.0, lookup 0.0, fn 0.0), pipelines 1 (%s ms), texture uploads 1 (%s ms), "
            "gpu uploads 0, gpu waits 0.0 ms, draws waiting for shaders 0, kernel waits 0 (0.0 ms CP, 0.0 ms encoder, longest 0.0 ms 0x0); io %s, vm 0.0, "
            "mtlbuf 0.0, texlock 0.0, shader_fs 0.0 ms; all CP work %s, all encoder work 1.0 (1.0 CPU) ms; CP waiting for the encoder %s, textures made 0.0, "
            "hashed 0.0, copied 0.0, commits %s, expansions 0.0 ms") % (frame, when, sh, pso, tex, io, cp, cpwait, commits)

class T(unittest.TestCase):
    def test_causes(self):
        c = lambda **k: h.cause(h.parse(line(**k)))
        self.assertEqual(c(frame=100, sh=30, pso=20, cp=60), "compile")
        self.assertEqual(c(frame=100, io=50, cp=60), "io")
        self.assertEqual(c(frame=100, tex=40, cp=60), "upload")
        self.assertEqual(c(frame=100, cp=60, cpwait=50), "enc_wait")
        self.assertEqual(c(frame=100, cp=80), "cp_work")
        self.assertEqual(c(frame=100, cp=5), "other")
    def test_parse(self):
        d = h.parse(line(frame=70.5, sh=1.5, pso=2, io=3, cp=9, cpwait=4, commits=6))
        self.assertEqual((d["frame"], d["shaders"], d["pipelines"], d["io"], d["cp"], d["cpwait"], d["commits"]), (70.5, 1.5, 2, 3, 9, 4, 6))

    def test_at(self):
        # the event clock: "frame <ms> ms at <s> s;" (older logs have no time: 0)
        d = h.parse(line(frame=120.5, sh=50, cp=60, at="61.250"))
        self.assertEqual((d["frame"], d["at"], d["shaders"]), (120.5, 61.25, 50))
        self.assertEqual(h.cause(d), "compile")
        self.assertEqual(h.parse(line(frame=70))["at"], 0.0)

if __name__ == "__main__":
    unittest.main()
