// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os"
	"os/exec"
	"path/filepath"
	"testing"
)

// TestGcnWaveLoops: gcn_profile::wave64_real_loops (PS4_GNM_WAVE_LOOPS) keeps what wave64 kernels compute,
// bit for bit against a CPU model of the GCN wave, and drops the barriers each of its rules names.
func TestGcnWaveLoops(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	source := metalTestSource(t, "wave_loops.mm")
	root := filepath.Dir(filepath.Dir(filepath.Dir(source)))
	gcn := filepath.Join(root, "3rdparty", "gcn-recompiler")
	libs := []string{filepath.Join(gcn, "libgcn_recompiler.a"), filepath.Join(root, "3rdparty", "spirv-cross", "libspirv-cross.a")}
	for _, l := range libs {
		if _, err := os.Stat(l); err != nil {
			t.Skipf("run scripts/build.sh first: %v", err)
		}
	}
	bin := filepath.Join(t.TempDir(), "wave-loops")
	args := append([]string{"-std=c++17", "-fobjc-arc", "-O2", "-I" + filepath.Join(gcn, "include"),
		"-Imodules/libSceGnmDriver", source}, libs...)
	cmd := exec.Command(clang, append(args, "-framework", "Metal", "-framework", "Foundation", "-o", bin)...)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
