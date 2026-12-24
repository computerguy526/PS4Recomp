// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import "testing"

// TestGameRes runs testdata/game_res/main.c: PS4_GAME_RES (a title's own 1600x900 mode, or that mode at 1280x720) against a
// synthetic guest memory: only the one call is answered with "Pro", and nothing is written unless the
// code at every checked place is the expected one and the title has no wish of its own.
func TestGameRes(t *testing.T) {
	bin := buildHostCFlags(t, "game_res", []string{"-I../runtime/modules/libSceVideoOut"})
	runHostCases(t, bin, []string{
		"settings", "one-call", "code-differs", "every-byte", "unmapped", "no-targets", "sets-900",
		"own-wish", "bad-value", "in-turn", "mode-unknown", "sites",
		"900-sizes", "sets-720", "sizes-differ",
	})
}
