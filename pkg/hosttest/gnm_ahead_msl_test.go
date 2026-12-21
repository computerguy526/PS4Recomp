// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestGnmAheadMsl: final MSL texts made by the read-ahead threads (ps4_gnm_ahead_msl.h, PS4_GNM_GCN_AHEAD_MSL).
func TestGnmAheadMsl(t *testing.T) {
	if _, err := exec.LookPath("clang++"); err != nil {
		t.Skip("clang++ not found")
	}
	for _, san := range []string{"", "-fsanitize=thread", "-fsanitize=address,undefined"} {
		bin := filepath.Join(t.TempDir(), "gnm-ahead-msl")
		args := []string{"-std=c++17", "-O2", "-g", "-Wall", "-Wextra", "-Werror",
			"-I../runtime/modules/libSceGnmDriver", "testdata/gnm_ahead_msl/main.cpp", "-o", bin}
		if san != "" {
			args = append(args, san)
		}
		if out, err := exec.Command("clang++", args...).CombinedOutput(); err != nil {
			t.Fatalf("building ahead MSL test %s: %v\n%s", san, err, out)
		}
		runHostCases(t, bin, []string{"same", "threads"})
	}
}
