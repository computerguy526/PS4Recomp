// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import "testing"

// TestGuestGates runs testdata/guest_gates/main.c: PS4_GUEST_PATCH=<name>[,<name>] turns on the
// gated patches of a build (core/recomp_gates.h): unset or empty leaves every word 0, names are
// matched whole, unknown names are reported, and a build without gates accepts the setting.
func TestGuestGates(t *testing.T) {
	bin := buildHostC(t, "guest_gates")
	runHostCases(t, bin, []string{"off", "names", "unknown", "env"})
}
