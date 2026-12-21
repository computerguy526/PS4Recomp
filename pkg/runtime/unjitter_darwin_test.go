// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestUnjitterUnit: PS4_GNM_UNJITTER / PS4_GNM_UNJITTER_SRC words, the jitter read from a buffer's words and the
// viewport origin that removes it (tests/gnmdriver/unjitter_unit.cpp, synthetic data).
func TestUnjitterUnit(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the host test")
	}
	root := filepath.Dir(filepath.Dir(filepath.Dir(metalTestSource(t, "unjitter_viewport.mm"))))
	bin := filepath.Join(t.TempDir(), "unjitter-unit")
	cmd := exec.Command(clang, "-std=c++20", "-O1", "-I"+filepath.Join(root, "pkg", "runtime", "modules", "libSceGnmDriver"),
		filepath.Join(root, "tests", "gnmdriver", "unjitter_unit.cpp"), "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build host test: %v\n%s", err, out)
	}
	if out, err := exec.Command(bin).CombinedOutput(); err != nil {
		t.Fatalf("%v\n%s", err, out)
	}
}

// TestMetalUnjitterViewport: slats about a pixel apart drawn with 8 TAA jitter phases flicker; with the viewport
// moved back by the jitter every phase rasterises like the unjittered draw (tests/gnm_metal_test/unjitter_viewport.mm).
func TestMetalUnjitterViewport(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "unjitter-viewport")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2", "-Imodules/libSceGnmDriver",
		metalTestSource(t, "unjitter_viewport.mm"), "-framework", "Metal", "-framework", "Foundation", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
