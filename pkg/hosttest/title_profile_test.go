package hosttest

import (
	"bufio"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// TestTitleProfiles checks every profiles/<TITLE_ID>.env: each line is NAME=value or a comment,
// each NAME is a variable the runtime or the recompiler reads, and scripts/play.sh --dry-run lists
// them all.
func TestTitleProfiles(t *testing.T) {
	files, err := filepath.Glob("../../profiles/*.env")
	if err != nil || len(files) == 0 {
		t.Fatalf("no profiles found: %v", err)
	}
	for _, f := range files {
		title := strings.TrimSuffix(filepath.Base(f), ".env")
		fh, err := os.Open(f)
		if err != nil {
			t.Fatal(err)
		}
		var names []string
		sc := bufio.NewScanner(fh)
		for sc.Scan() {
			line := strings.TrimSpace(sc.Text())
			if line == "" || strings.HasPrefix(line, "#") {
				continue
			}
			name, value, ok := strings.Cut(line, "=")
			if !ok || name == "" || value == "" || strings.ContainsAny(name, " \t") {
				t.Errorf("%s: bad line %q", f, line)
				continue
			}
			names = append(names, name)
			out, _ := exec.Command("grep", "-rlF", "--include=*.c", "--include=*.h", "--include=*.m", "--include=*.mm",
				"--include=*.cpp", "--include=*.go", "\""+name+"\"", "../runtime", "../../3rdparty/gcn-recompiler/src", "../emitter", "../cli").Output()
			if len(out) == 0 {
				t.Errorf("%s: nothing reads %s", f, name)
			}
		}
		fh.Close()
		out, err := exec.Command("bash", "../../scripts/play.sh", title, ".", "--dry-run").CombinedOutput()
		if err != nil {
			t.Fatalf("play.sh --dry-run %s: %v\n%s", title, err, out)
		}
		for _, n := range names {
			if !strings.Contains(string(out), n+"=") {
				t.Errorf("%s: play.sh did not list %s", f, n)
			}
		}
	}
}

// TestPlayFirstRunExtract: on the first start (the default) play.sh runs gnm-extract once and puts its pack and pipeline list in
// the title's cache; a second start, a missing tool and PS4_NO_FIRST_RUN_EXTRACT=1 do not run it. The tool and the
// game are stand-ins.
func TestPlayFirstRunExtract(t *testing.T) {
	dir := t.TempDir()
	home := filepath.Join(dir, "home")
	build := filepath.Join(dir, "build")
	game := filepath.Join(dir, "game")
	for _, d := range []string{home, build, game} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	count := filepath.Join(dir, "count")
	write := func(path, body string) {
		if err := os.WriteFile(path, []byte(body), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	write(filepath.Join(build, "ps4_app"), "#!/bin/sh\nexit 0\n")
	// the game folder the build was made from, as the generated main.c names it
	write(filepath.Join(build, "main.c"), "int main(){\n    ps4_vfs_init(\""+game+"\", true);\n}\n")
	// gnm-extract <game> <out> --app FILE [--rules FILE]: writes <out>/T.pack and <out>/pipelines.rec
	tool := filepath.Join(dir, "gnm-extract")
	write(tool, "#!/bin/sh\necho x >> "+count+"\ntest \"$1\" = "+game+" || exit 1\nprintf pack > \"$2/T.pack\"\nprintf rec > \"$2/pipelines.rec\"\n")
	run := func(env ...string) {
		t.Helper()
		cmd := exec.Command("bash", "../../scripts/play.sh", "CUSA08034", build)
		cmd.Env = append(os.Environ(), append([]string{"HOME=" + home, "TMPDIR=" + dir, "PS4_APP_DIR=", "PS4_GNM_EXTRACT=" + tool}, env...)...)
		if out, err := cmd.CombinedOutput(); err != nil {
			t.Fatalf("play.sh: %v\n%s", err, out)
		}
	}
	runs := func() int {
		b, _ := os.ReadFile(count)
		return strings.Count(string(b), "x")
	}
	cache := filepath.Join(home, "Library", "Caches", "PS4Recomp", "CUSA08034")
	run("PS4_NO_FIRST_RUN_EXTRACT=1")
	if runs() != 0 {
		t.Fatal("PS4_NO_FIRST_RUN_EXTRACT=1 ran the tool")
	}
	run()
	if runs() != 1 {
		t.Fatalf("first start ran the tool %d times", runs())
	}
	for f, want := range map[string]string{"prepare.pack": "pack", "msl/pipelines.rec": "rec"} {
		b, err := os.ReadFile(filepath.Join(cache, f))
		if err != nil || string(b) != want {
			t.Errorf("%s: %q, %v", f, b, err)
		}
	}
	run()
	if runs() != 1 {
		t.Fatal("second start ran the tool again")
	}
	// an updated tool: the pack is made again once, its pipelines are added to the recorded ones
	write(tool, "#!/bin/sh\necho x >> "+count+"\ntest \"$1\" = "+game+" || exit 1\nprintf pack2 > \"$2/T.pack\"\nprintf rec2 > \"$2/pipelines.rec\"\n")
	run()
	run()
	if runs() != 2 {
		t.Fatalf("an updated tool: %d runs, want 2 in all", runs())
	}
	for f, want := range map[string]string{"prepare.pack": "pack2", "msl/pipelines.rec": "recrec2"} {
		b, err := os.ReadFile(filepath.Join(cache, f))
		if err != nil || string(b) != want {
			t.Errorf("after an update %s: %q, %v", f, b, err)
		}
	}
	// a pack without a stamp (made by an earlier play.sh): made again once
	os.Remove(filepath.Join(cache, "prepare.stamp"))
	run()
	run()
	if runs() != 3 {
		t.Fatalf("a pack without a stamp: %d runs, want 3 in all", runs())
	}
	if left, _ := filepath.Glob(filepath.Join(dir, "gnm-extract.*")); len(left) != 0 {
		t.Errorf("temporary folders left: %v", left)
	}
	// PS4_APP_DIR names the folder when main.c does not
	os.RemoveAll(cache)
	os.Remove(filepath.Join(build, "main.c"))
	run()
	if runs() != 3 {
		t.Fatalf("no main.c and no PS4_APP_DIR: %d runs", runs())
	}
	run("PS4_APP_DIR=" + game)
	if runs() != 4 {
		t.Fatalf("PS4_APP_DIR: %d runs, want 4 in all", runs())
	}
	if out, _ := exec.Command("bash", "-c", "grep -c 'about 15 minutes' ../../scripts/play.sh").Output(); strings.TrimSpace(string(out)) == "0" {
		t.Error("the first-start text is missing from play.sh")
	}
	// a failing tool leaves no pack: the game starts anyway, and the next start tries again
	os.RemoveAll(cache)
	write(tool, "#!/bin/sh\necho x >> "+count+"\nexit 1\n")
	run("PS4_APP_DIR=" + game)
	run("PS4_APP_DIR=" + game)
	if runs() != 6 {
		t.Fatalf("a failing tool: %d runs, want 6 in all", runs())
	}
	if _, err := os.Stat(filepath.Join(cache, "prepare.pack")); err == nil {
		t.Error("a pack after a failed extraction")
	}
}
