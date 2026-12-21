// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import (
	"os/exec"
	"strings"
	"testing"
)

// TestVmRanges runs testdata/vm_ranges/main.c: the range merge and containment helpers of recomp_vm_free.
func TestVmRanges(t *testing.T) {
	bin := buildHostC(t, "vm_ranges")
	out, err := exec.Command(bin).CombinedOutput()
	if err != nil || !strings.Contains(string(out), "PASS vm_ranges") {
		t.Fatalf("%v\n%s", err, out)
	}
}

// TestVmIndex runs testdata/vm_index/main.c: the address-sorted extent index (lookup, incremental insert/remove, rebuild).
func TestVmIndex(t *testing.T) {
	bin := buildHostC(t, "vm_index")
	out, err := exec.Command(bin).CombinedOutput()
	if err != nil || !strings.Contains(string(out), "PASS vm_index") {
		t.Fatalf("%v\n%s", err, out)
	}
}

// TestDmapTable runs testdata/dmap_table/main.c: the sorted direct-memory mapping table (add with clipping,
// unmap with split/trim, lookup) against a page-by-page reference.
func TestDmapTable(t *testing.T) {
	bin := buildHostCFlags(t, "dmap_table", []string{"-I../runtime/kernel/memory"})
	out, err := exec.Command(bin).CombinedOutput()
	if err != nil || !strings.Contains(string(out), "PASS dmap_table") {
		t.Fatalf("%v\n%s", err, out)
	}
}

// TestSpinGrace runs testdata/spin_grace/main.c: the PS4_SPIN_GRACE_US decision of the guest PAUSE
// throttle on synthetic counter sequences (grace, gap, sleep inside a spin, 32-bit wrap).
func TestSpinGrace(t *testing.T) {
	bin := buildHostC(t, "spin_grace")
	out, err := exec.Command(bin).CombinedOutput()
	if err != nil || !strings.Contains(string(out), "PASS spin_grace") {
		t.Fatalf("%v\n%s", err, out)
	}
}
