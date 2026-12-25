// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestMetalGpuQuiesce checks the exit path's GPU quiesce (ps4_gnm_backend.h GnmQuiesce): after it nothing is
// committed (directly or through the replay thread) and WaitGpuIdle returns once the earlier work completed.
func TestMetalGpuQuiesce(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "gpu_quiesce")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2",
		"-Imodules/libSceGnmDriver", "-Icore", metalTestSource(t, "gpu_quiesce.mm"),
		"modules/libSceGnmDriver/ps4_gnm_backend.mm", "modules/libSceGnmDriver/ps4_gnm_backend_metal4.mm",
		"modules/libSceGnmDriver/ps4_gnm_residency.mm",
		"-framework", "Metal", "-framework", "Foundation", "-framework", "CoreGraphics", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
