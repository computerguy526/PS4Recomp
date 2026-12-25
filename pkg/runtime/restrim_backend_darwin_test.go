// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestMetalResTrim: PS4_GNM_RES_TRIM takes idle allocations out of the Metal 4 residency sets and every use puts
// them back before its commit, with PS4_GNM_RESIDENCY_CHECK on (tests/gnm_metal_test/restrim_backend.mm).
func TestMetalResTrim(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "restrim_backend")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2",
		"-Imodules/libSceGnmDriver", "-Icore", metalTestSource(t, "restrim_backend.mm"),
		"modules/libSceGnmDriver/ps4_gnm_backend.mm", "modules/libSceGnmDriver/ps4_gnm_backend_metal4.mm",
		"modules/libSceGnmDriver/ps4_gnm_residency.mm",
		"-framework", "Metal", "-framework", "Foundation", "-framework", "CoreGraphics", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
