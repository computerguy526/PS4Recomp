// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestMetalDecalBias: PS4_GNM_DECAL_BIAS words, and on Metal a decal mesh in its surface's plane that fails a GEQUAL
// test at moving pixels passes everywhere with the default bias toward the camera (tests/gnm_metal_test/decal_bias.mm).
func TestMetalDecalBias(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "decal-bias")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2", "-Imodules/libSceGnmDriver",
		metalTestSource(t, "decal_bias.mm"), "-framework", "Metal", "-framework", "Foundation", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
