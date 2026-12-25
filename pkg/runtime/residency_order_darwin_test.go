// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestMetalResidencyOrder checks the residency-set ordering rules the macOS GPU driver depends on
// (ps4_gnm_residency.h): an allocation outlives the commit that removes it, a removal and an add of one
// allocation never share a commit, and removals batch to the frame end while adds commit at once.
func TestMetalResidencyOrder(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "residency_order")
	cmd := exec.Command(clang, "-std=c++20", "-fobjc-arc", "-O1", "-Wall", "-Wextra", "-Werror",
		"-Imodules/libSceGnmDriver", metalTestSource(t, "residency_order.mm"),
		"modules/libSceGnmDriver/ps4_gnm_residency.mm",
		"-framework", "Metal", "-framework", "Foundation", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
