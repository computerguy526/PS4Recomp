// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestGnmTessReady: the preparation's tessellation set translations (ps4_gnm_tess_ready.h) serve play's sets
// with the same inputs in full, not a colliding hash; twins kept once; thread-safe (tess_ready.cpp).
func TestGnmTessReady(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native regression")
	}
	source := metalTestSource(t, "tess_ready.cpp")
	bin := filepath.Join(t.TempDir(), "tess-ready")
	cmd := exec.Command(clang, "-std=c++17", "-O1", "-Imodules/libSceGnmDriver", source, "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}

// TestGnmPreparedMarker: the GCN translation cache's marker (ps4_gnm_prepared_marker.h) makes the preparation
// translate the record again when the cache directory is new, emptied or of another abi (prepared_marker.cpp).
func TestGnmPreparedMarker(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native regression")
	}
	source := metalTestSource(t, "prepared_marker.cpp")
	bin := filepath.Join(t.TempDir(), "prepared-marker")
	cmd := exec.Command(clang, "-std=c++17", "-O1", "-Imodules/libSceGnmDriver", source, "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin, t.TempDir())
}

// TestGnmDispatchBatch: deferred tessellation pre-pass dispatches (ps4_gnm_dispatch_batch.h, PS4_GNM_TESS_BATCH)
// replay phase by phase with one barrier, each with the bindings it was recorded with (dispatch_batch.cpp).
func TestGnmDispatchBatch(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native regression")
	}
	source := metalTestSource(t, "dispatch_batch.cpp")
	bin := filepath.Join(t.TempDir(), "dispatch-batch")
	cmd := exec.Command(clang, "-std=c++17", "-O1", "-Imodules/libSceGnmDriver", source, "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
