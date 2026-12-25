// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestMetalSlotLifetime: a texture whose id stays in a Metal 4 argument table slot stays alive until the slot is
// bound again and the part that replaced it completed (Metal4Backend::HoldSlot; tests/gnm_metal_test/slot_lifetime.mm).
func TestMetalSlotLifetime(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "slot_lifetime")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2",
		"-Imodules/libSceGnmDriver", "-Icore", metalTestSource(t, "slot_lifetime.mm"),
		"modules/libSceGnmDriver/ps4_gnm_backend.mm", "modules/libSceGnmDriver/ps4_gnm_backend_metal4.mm",
		"modules/libSceGnmDriver/ps4_gnm_residency.mm",
		"-framework", "Metal", "-framework", "Foundation", "-framework", "CoreGraphics", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
	// the residency removals of the old order (PS4_GNM_RES_FRAME_COMMIT=0: at every commit)
	t.Setenv("PS4_GNM_RES_FRAME_COMMIT", "0")
	runMetalTestBinary(t, bin)
}
