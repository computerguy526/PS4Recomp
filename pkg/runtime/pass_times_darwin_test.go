// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestPassTimes: GPU time per encoder on Metal 4 (PS4_GNM_PASS_TIMES): mitigated sampling and per-label times.
func TestPassTimes(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native regression")
	}
	source := metalTestSource(t, "pass_times.mm")
	bin := filepath.Join(t.TempDir(), "pass-times")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2", "-Imodules/libSceGnmDriver", source,
		"-framework", "Foundation", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
