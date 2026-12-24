// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestGnmTessMulti: PS4_GNM_TESS_MULTI's batched tessellator kernels (ps4_gnm_tess_multi.h) write the same bytes as
// the per-draw kernels, through Metal4Backend's deferred groups (tess_multi.mm; synthetic draws).
func TestGnmTessMulti(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "tess-multi")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2", "-Wl,-dead_strip",
		"-Imodules/libSceGnmDriver", "-Icore", metalTestSource(t, "tess_multi.mm"),
		"modules/libSceGnmDriver/ps4_gnm_tessellator.mm", "modules/libSceGnmDriver/ps4_gnm_backend.mm",
		"modules/libSceGnmDriver/ps4_gnm_backend_metal4.mm", "modules/libSceGnmDriver/ps4_gnm_residency.mm",
		"-framework", "Metal", "-framework", "Foundation", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
