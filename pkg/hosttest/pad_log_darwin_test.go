// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestPadLog: PS4_PAD_LOG=1 writes one line per change of the buttons read, on the event clock (ps4_pad_log.h, ps4_event_clock.h).
func TestPadLog(t *testing.T) {
	if _, err := exec.LookPath("clang"); err != nil {
		t.Skip("clang not found")
	}
	bin := filepath.Join(t.TempDir(), "pad-log")
	const pad = "../runtime/modules/libScePad"
	cmd := exec.Command("clang", "-O2", "-std=gnu11", "-fobjc-arc",
		"-I../runtime/core", "-I"+pad, "-framework", "Cocoa", "-framework", "GameController", "-framework", "CoreHaptics",
		"testdata/pad_log/main.c", pad+"/ps4_pad.m", pad+"/ps4_pad_motion.c", pad+"/ps4_pad_touch.c", pad+"/ps4_pad_map.c", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("building pad log test: %v\n%s", err, out)
	}
	if out, err := exec.Command(bin, filepath.Join(t.TempDir(), "stderr.txt")).CombinedOutput(); err != nil {
		t.Fatalf("pad log test: %v\n%s", err, out)
	}
}
