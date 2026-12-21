// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestMetalMeshTessellator draws patches with the mesh tessellator (PS4_GNM_TESS=mesh, the object +
// mesh stages that replace Metal 4's compute tessellator) and with the compute tessellator, and
// requires the same triangles bit for bit (domain points and winding) and identical images, for
// tri and quad domains, every partitioning and factors 0 to 64 (Metal 4: also through Metal4Backend).
func TestMetalMeshTessellator(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "mesh_tessellator")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2", "-Wl,-dead_strip",
		"-Imodules/libSceGnmDriver", "-Icore", metalTestSource(t, "mesh_tessellator.mm"),
		"modules/libSceGnmDriver/ps4_gnm_tessellator.mm", "modules/libSceGnmDriver/ps4_gnm_backend.mm",
		"modules/libSceGnmDriver/ps4_gnm_backend_metal4.mm", "modules/libSceGnmDriver/ps4_gnm_residency.mm",
		"-framework", "Metal", "-framework", "Foundation", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
