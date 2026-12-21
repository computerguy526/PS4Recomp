// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import (
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"testing"
)

// buildKeyPump compiles testdata/key_pump/main.c (header only: ps4_key_pump.h).
func buildKeyPump(t *testing.T) string {
	t.Helper()
	if _, err := exec.LookPath("clang"); err != nil {
		t.Skip("clang not found")
	}
	bin := filepath.Join(t.TempDir(), "key-pump")
	cmd := exec.Command("clang", "-O2", "-std=gnu11", "-fblocks", "-I../runtime/modules/libSceVideoOut",
		"testdata/key_pump/main.c", "-o", bin)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("building key pump bench: %v\n%s", err, out)
	}
	return bin
}

// TestKeyPumpPlan: PS4_KEY_PUMP_STRICT / PS4_KEY_PUMP_MS parsing (default off).
func TestKeyPumpPlan(t *testing.T) {
	bin := buildKeyPump(t)
	if out, err := exec.Command(bin, "plan").CombinedOutput(); err != nil {
		t.Fatalf("key pump plan: %v\n%s", err, out)
	}
}

var keyPumpResult = regexp.MustCompile(`RESULT strict=(\d) period_ms=(\d+) leeway_us=(\d+) keys=(\d+) key_us p50=(\d+) p95=(\d+) p99=(\d+) ticks=(\d+) late_us p50=(\d+) p95=(\d+) p99=(\d+)`)

// TestKeyPumpBench: the main-queue timer on its own (no window): the strict 2 ms timer delivers a key sooner than the default
// 8 ms / 2 ms leeway one, and fires on its grid. Numbers are logged (go test -v) for the A/B record.
func TestKeyPumpBench(t *testing.T) {
	bin := buildKeyPump(t)
	run := func(strict string) (keyP50, lateP95 int) {
		out, err := exec.Command(bin, "bench", strict, "150").CombinedOutput()
		if err != nil {
			t.Fatalf("key pump bench strict=%s: %v\n%s", strict, err, out)
		}
		m := keyPumpResult.FindStringSubmatch(string(out))
		if m == nil {
			t.Fatalf("key pump bench strict=%s: no RESULT line\n%s", strict, out)
		}
		t.Logf("strict=%s: %s", strict, out)
		keyP50, _ = strconv.Atoi(m[5])
		lateP95, _ = strconv.Atoi(m[10])
		return
	}
	defKey, _ := run("0")
	strictKey, strictLate := run("1")
	if strictKey >= defKey {
		t.Errorf("strict key latency p50 %d us is not below the default's %d us", strictKey, defKey)
	}
	if strictLate > 2000 {
		t.Errorf("strict tick lateness p95 %d us (expected well under 2 ms)", strictLate)
	}
}
