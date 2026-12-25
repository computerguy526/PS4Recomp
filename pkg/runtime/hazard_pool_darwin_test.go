// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os/exec"
	"path/filepath"
	"testing"
)

// TestGnmComputeHazard: the barrier rule between dispatches of a concurrent compute encoder
// (ps4_gnm_compute_hazard.h) with the pool rows of PS4_GNM_HAZARD_POOL (ps4_gnm_hazard_pool.h): host logic
// (tests/gnmdriver/compute_hazard_unit.cpp).
func TestGnmComputeHazard(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the host test")
	}
	src := filepath.Join(filepath.Dir(filepath.Dir(metalTestSource(t, "hazard_pool.mm"))), "gnmdriver", "compute_hazard_unit.cpp")
	bin := filepath.Join(t.TempDir(), "compute-hazard")
	cmd := exec.Command(clang, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-Imodules/libSceGnmDriver", src, "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build host test: %v\n%s", err, out)
	}
	if out, err := exec.Command(bin).CombinedOutput(); err != nil {
		t.Fatalf("compute hazard host test: %v\n%s", err, out)
	}
}

// TestGnmHazardPool: disjoint one-group writers of one buffer need no barrier (bit-equal to the barriered
// result), and the kernels of PS4_GNM_HAZARD_POOL_CHECK call them order-free, flag overlapping writers with
// different values and give the pool its in-order bytes back (tests/gnm_metal_test/hazard_pool.mm).
func TestGnmHazardPool(t *testing.T) {
	clang, err := exec.LookPath("clang++")
	if err != nil {
		t.Skip("clang++ is required for the native Metal regression")
	}
	bin := filepath.Join(t.TempDir(), "hazard-pool")
	cmd := exec.Command(clang, "-std=c++17", "-fobjc-arc", "-O2", "-Imodules/libSceGnmDriver",
		metalTestSource(t, "hazard_pool.mm"), "-framework", "Metal", "-framework", "Foundation", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("build native Metal regression: %v\n%s", err, out)
	}
	runMetalTestBinary(t, bin)
}
