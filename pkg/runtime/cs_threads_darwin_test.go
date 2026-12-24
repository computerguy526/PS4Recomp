// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestGnmCsThreads: the threads-per-threadgroup hint of guest compute pipelines (ps4_gnm_cs_threads.h,
// PS4_GNM_CS_THREADS): rule, M1/M2 gate, selection, archive hash; a register-heavy kernel is bit-equal built for 64
// or 1024 threads (tests/gnm_metal_test/cs_threads.mm).
func TestGnmCsThreads(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "cs-threads")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2", "-Imodules/libSceGnmDriver", "-Icore",
		metalTestSource(t, "cs_threads.mm"), "-framework", "Metal", "-framework", "Foundation", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
