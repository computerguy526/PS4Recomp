package hosttest

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"ps4-recomp/pkg/sfo"
)

func writeSFO(t *testing.T, game, titleID, appVer string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Join(game, "sce_sys"), 0o755); err != nil {
		t.Fatal(err)
	}
	b := sfo.Build([]sfo.Entry{{Key: "APP_VER", Str: appVer}, {Key: "TITLE_ID", Str: titleID}})
	if err := os.WriteFile(filepath.Join(game, "sce_sys", "param.sfo"), b, 0o644); err != nil {
		t.Fatal(err)
	}
}

// Every title profile records the version it is tested with.
func TestTitleTestedVersions(t *testing.T) {
	files, _ := filepath.Glob("../../profiles/*.env")
	for _, f := range files {
		b, err := os.ReadFile(strings.TrimSuffix(f, ".env") + ".tested")
		if err != nil {
			t.Error(err)
			continue
		}
		if !strings.Contains(string(b), "\nAPP_VER=0") || !strings.Contains(string(b), "\nBUILD=base ") {
			t.Errorf("%s: APP_VER or BUILD line missing", f)
		}
	}
}

// TestPlayGameVersion: play.sh warns for another or an unreadable game version, says nothing for the tested one, and
// starts the game either way. The game is a stand-in.
func TestPlayGameVersion(t *testing.T) {
	dir := t.TempDir()
	tool := filepath.Join(dir, "ps4-appver")
	if out, err := exec.Command("go", "build", "-o", tool, "../../cmd/ps4-appver").CombinedOutput(); err != nil {
		t.Fatalf("go build ps4-appver: %v\n%s", err, out)
	}
	build := filepath.Join(dir, "build")
	if err := os.MkdirAll(build, 0o755); err != nil {
		t.Fatal(err)
	}
	ran := filepath.Join(dir, "ran")
	if err := os.WriteFile(filepath.Join(build, "ps4_app"), []byte("#!/bin/sh\necho x > "+ran+"\n"), 0o755); err != nil {
		t.Fatal(err)
	}
	for _, c := range []struct{ name, title, ver, want string }{
		{"match", "CUSA02299", "01.18", ""},
		{"mismatch", "CUSA02299", "01.19", "WARNING: This game is version 01.19; PS4Recomp is tested with 01.18 (base 1.00 + update 1.18). Other versions may crash. See README."},
		{"base only", "CUSA02299", "01.00", "This game is version 01.00; PS4Recomp is tested with 01.18"},
		{"other title match", "CUSA08034", "01.00", ""},
		{"missing", "CUSA02299", "", "WARNING: the game version could not be read"},
	} {
		game := filepath.Join(dir, c.name)
		if err := os.MkdirAll(game, 0o755); err != nil {
			t.Fatal(err)
		}
		if c.ver != "" {
			writeSFO(t, game, c.title, c.ver)
		}
		os.Remove(ran)
		cmd := exec.Command("bash", "../../scripts/play.sh", c.title, build)
		cmd.Env = append(cleanEnv(), "HOME="+dir, "TMPDIR="+dir, "PS4_APP_DIR="+game, "PS4_NO_FIRST_RUN_EXTRACT=1",
			"PS4_APPVER_TOOL="+tool, "PS4_HOST_MEMSIZE=25769803776")
		out, err := cmd.CombinedOutput()
		if err != nil {
			t.Fatalf("%s: %v\n%s", c.name, err, out)
		}
		if _, err := os.Stat(ran); err != nil {
			t.Errorf("%s: the game did not start", c.name)
		}
		if c.want == "" && (strings.Contains(string(out), "WARNING") || strings.Contains(string(out), "not checked")) {
			t.Errorf("%s: unexpected warning:\n%s", c.name, out)
		}
		if c.want != "" && !strings.Contains(string(out), c.want) {
			t.Errorf("%s: want %q:\n%s", c.name, c.want, out)
		}
	}
	// build-game.sh passes no title id: it comes from param.sfo
	out, err := exec.Command("env", "PS4_APPVER_TOOL="+tool, "bash", "../../scripts/check-version.sh", filepath.Join(dir, "mismatch")).CombinedOutput()
	if err != nil || !strings.Contains(string(out), "version 01.19") {
		t.Errorf("without a title id: %v\n%s", err, out)
	}
}

// The runtime names the game, and the unresolved-jump FATAL carries the name.
func TestRuntimeGameIdent(t *testing.T) {
	bin := buildHostC(t, "game_ident", "../runtime/core/ps4_game_key_current.c", "../runtime/core/ps4_game_key.c",
		"../runtime/core/ps4_sfo.c")
	dir := t.TempDir()
	writeSFO(t, dir, "CUSA02299", "01.19")
	out, err := exec.Command(bin, dir, "dispatch").CombinedOutput()
	if err == nil {
		t.Fatalf("an unknown target did not abort:\n%s", out)
	}
	for _, want := range []string{"CUSA02299 APP_VER 01.19\n", "FATAL: Unresolved indirect jump/call to 0x1234", "[game CUSA02299 APP_VER 01.19]"} {
		if !strings.Contains(string(out), want) {
			t.Errorf("want %q:\n%s", want, out)
		}
	}
	if out, _ := exec.Command(bin, t.TempDir(), "dispatch").CombinedOutput(); !strings.Contains(string(out), "[game unknown title and version]") {
		t.Errorf("no param.sfo:\n%s", out)
	}
}
