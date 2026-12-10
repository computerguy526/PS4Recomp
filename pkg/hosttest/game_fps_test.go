// SPDX-License-Identifier: GPL-2.0-or-later

package hosttest

import "testing"

// TestGameFPS runs testdata/game_fps/main.c: PS4_GAME_FPS (a title's own 60 fps mode) against a
// synthetic guest memory: nothing is written unless the code at every checked place is the expected
// one and the variable holds a value it can hold.
func TestGameFPS(t *testing.T) {
	bin := buildHostCFlags(t, "game_fps", []string{"-I../runtime/modules/libSceVideoOut"})
	runHostCases(t, bin, []string{
		"settings", "code-differs", "every-byte", "unmapped", "waits", "sets-60", "options-again",
		"other-values", "bad-value", "bad-pointer", "step-fixed", "step-real", "step-real-30", "sites",
	})
}
