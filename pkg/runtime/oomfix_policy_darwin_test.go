// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestOomFixPolicy checks the 8 GB GPU-memory decisions behind the box8 kernel-panic fixes
// (ps4_gnm_membudget.h): hard cap, out-of-memory guard default and back-off, no-copy window reuse, exit quiesce.
func TestOomFixPolicy(t *testing.T) {
	clang, err := exec.LookPath("clang")
	if err != nil {
		t.Skip("clang is required for the native host test")
	}
	bin := filepath.Join(t.TempDir(), "oomfix_policy")
	cmd := exec.Command(clang, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
		"-Imodules/libSceGnmDriver", metalTestSource(t, "oomfix_policy.c"),
		"modules/libSceGnmDriver/ps4_gnm_membudget.c", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native host test: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
