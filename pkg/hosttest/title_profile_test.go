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
	if out, _ := exec.Command("bash", "-c", "grep -c 'It takes a few minutes, once' ../../scripts/play.sh").Output(); strings.TrimSpace(string(out)) == "0" {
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
	// a title with a shader list and no rules: the tool writes only a record, which joins the one play wrote; once
	os.RemoveAll(cache)
	if err := os.MkdirAll(cache, 0o755); err != nil {
		t.Fatal(err)
	}
	write(filepath.Join(cache, "guest.rec"), "played")
	write(tool, "#!/bin/sh\necho x >> "+count+"\ntest \"$1\" = "+game+" || exit 1\nprintf listed > \"$2/guest.rec\"\n")
	run("PS4_APP_DIR=" + game)
	run("PS4_APP_DIR=" + game)
	if runs() != 7 {
		t.Fatalf("a record only: %d runs, want 7 in all", runs())
	}
	if b, err := os.ReadFile(filepath.Join(cache, "guest.rec")); err != nil || string(b) != "playedlisted" {
		t.Errorf("guest.rec: %q, %v", b, err)
	}
	if _, err := os.Stat(filepath.Join(cache, "prepare.pack")); err == nil {
		t.Error("a pack from a tool that wrote none")
	}
}

// TestPlayRelativeBuild: the README starts the game with a relative build folder (scripts/play.sh CUSA08034 build); play.sh
// enters that folder before it starts the game, so the path must still find the game afterwards. The game is a stand-in.
func TestPlayRelativeBuild(t *testing.T) {
	dir := t.TempDir()
	build := filepath.Join(dir, "build")
	if err := os.MkdirAll(build, 0o755); err != nil {
		t.Fatal(err)
	}
	ran := filepath.Join(dir, "ran")
	if err := os.WriteFile(filepath.Join(build, "ps4_app"), []byte("#!/bin/sh\npwd > "+ran+"\n"), 0o755); err != nil {
		t.Fatal(err)
	}
	script, err := filepath.Abs("../../scripts/play.sh")
	if err != nil {
		t.Fatal(err)
	}
	for _, arg := range []string{"build", "./build", build} {
		os.Remove(ran)
		cmd := exec.Command("bash", script, "CUSA08034", arg)
		cmd.Dir = dir
		cmd.Env = append(os.Environ(), "HOME="+dir, "TMPDIR="+dir, "PS4_APP_DIR=", "PS4_NO_FIRST_RUN_EXTRACT=1")
		if out, err := cmd.CombinedOutput(); err != nil {
			t.Fatalf("play.sh with build folder %q: %v\n%s", arg, err, out)
		}
		b, err := os.ReadFile(ran)
		if err != nil {
			t.Fatalf("build folder %q: the game did not start", arg)
		}
		if got, _ := filepath.EvalSymlinks(strings.TrimSpace(string(b))); got != mustEval(t, build) {
			t.Errorf("build folder %q: the game started in %q, want %q", arg, got, build)
		}
	}
}

func mustEval(t *testing.T, p string) string {
	t.Helper()
	r, err := filepath.EvalSymlinks(p)
	if err != nil {
		t.Fatal(err)
	}
	return r
}

// TestPlayGameFPSAuto: PS4_GAME_FPS=auto (the profile's value) becomes 60 on a Mac with enough GPU cores and 30 on others or
// when the count is unknown; a value set by the user wins; the line says which. Stand-in ioreg and system_profiler.
func TestPlayGameFPSAuto(t *testing.T) {
	dir := t.TempDir()
	bin := filepath.Join(dir, "bin")
	if err := os.MkdirAll(bin, 0o755); err != nil {
		t.Fatal(err)
	}
	script, err := filepath.Abs("../../scripts/play.sh")
	if err != nil {
		t.Fatal(err)
	}
	fake := func(name, body string) {
		if err := os.WriteFile(filepath.Join(bin, name), []byte("#!/bin/sh\n"+body), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	// /usr/sbin (the real tools) is left out of PATH
	path := bin + ":/usr/bin:/bin"
	run := func(env ...string) (string, string) {
		t.Helper()
		cmd := exec.Command("bash", script, "CUSA08034", ".", "--dry-run")
		cmd.Dir = dir
		cmd.Env = append([]string{"PATH=" + path, "HOME=" + dir, "TMPDIR=" + dir}, env...)
		var so, se strings.Builder
		cmd.Stdout, cmd.Stderr = &so, &se
		if err := cmd.Run(); err != nil {
			t.Fatalf("play.sh: %v\n%s", err, se.String())
		}
		return so.String(), se.String()
	}
	ioreg := func(n string) { fake("ioreg", "echo '    | \"gpu-core-count\" = "+n+"'\n") }
	for _, c := range []struct {
		cores, fps string
		env        []string
	}{
		{"10", "30", nil}, {"20", "30", nil}, {"32", "60", nil}, {"40", "60", nil},
		{"20", "60", []string{"PS4_GAME_FPS_AUTO_MIN_CORES=16"}},
		{"40", "30", []string{"PS4_GAME_FPS_AUTO_MIN_CORES=64"}},
	} {
		ioreg(c.cores)
		out, errs := run(c.env...)
		want := "PS4_GAME_FPS=" + c.fps + " (auto)"
		if !strings.Contains(out, want) || !strings.Contains(errs, "PS4_GAME_FPS=auto: "+c.cores+" GPU cores") {
			t.Errorf("%s cores %v: want %q\n%s%s", c.cores, c.env, want, out, errs)
		}
		if has := strings.Contains(out, "PS4_GAME_FPS_STEP=real"); has != (c.fps == "60") {
			t.Errorf("%s cores: STEP=real listed = %v", c.cores, has)
		}
	}
	// the user's value wins, whatever the core count
	ioreg("10")
	if out, errs := run("PS4_GAME_FPS=60"); !strings.Contains(out, "PS4_GAME_FPS=60 (yours)") || strings.Contains(errs, "auto") || !strings.Contains(out, "PS4_GAME_FPS_STEP=real") {
		t.Errorf("explicit 60: %s%s", out, errs)
	}
	ioreg("40")
	if out, _ := run("PS4_GAME_FPS=30"); !strings.Contains(out, "PS4_GAME_FPS=30 (yours)") || strings.Contains(out, "STEP") {
		t.Errorf("explicit 30: %s", out)
	}
	// ioreg without a count: system_profiler; neither: 30
	fake("ioreg", "exit 1\n")
	fake("system_profiler", "echo '      Total Number of Cores: 40'\n")
	if out, _ := run(); !strings.Contains(out, "PS4_GAME_FPS=60 (auto)") {
		t.Errorf("system_profiler fallback: %s", out)
	}
	os.Remove(filepath.Join(bin, "ioreg"))
	os.Remove(filepath.Join(bin, "system_profiler"))
	if out, errs := run(); !strings.Contains(out, "PS4_GAME_FPS=30 (auto)") || !strings.Contains(errs, "unknown") {
		t.Errorf("no tools: %s%s", out, errs)
	}
	// the override
	if out, _ := run("PS4_GPU_CORES=48"); !strings.Contains(out, "PS4_GAME_FPS=60 (auto)") {
		t.Errorf("PS4_GPU_CORES: %s", out)
	}
}

// TestSpiderManAsyncSnapshotOff: CUSA02299's compute-ring AO/GI chain reads its same-frame graphics
// producers live; NHL fix 42's snapshots fed it last frame's surfaces (ghost AO edges at building bases in motion).
// The profile must keep fix 42 off for this title only (the default stays on for NHL 24).
func TestSpiderManAsyncSnapshotOff(t *testing.T) {
	want := map[string]bool{"CUSA02299": true}
	files, _ := filepath.Glob("../../profiles/*.env")
	for _, f := range files {
		b, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		title := strings.TrimSuffix(filepath.Base(f), ".env")
		has := false
		for _, l := range strings.Split(string(b), "\n") {
			if strings.TrimSpace(l) == "PS4_GNM_NO_ASYNC_SNAPSHOT=1" {
				has = true
			}
		}
		if has != want[title] {
			t.Errorf("%s: PS4_GNM_NO_ASYNC_SNAPSHOT=1 present %v, want %v", title, has, want[title])
		}
	}
}

// TestSpiderManPackedArraysOn: CUSA02299's reflection images are BC arrays / cubes the game assembles from
// RGBA32Uint level targets; without PS4_GNM_PACKED_ARRAYS=1 windows and glass go black. On for this title only.
func TestSpiderManPackedArraysOn(t *testing.T) {
	want := map[string]bool{"CUSA02299": true}
	files, _ := filepath.Glob("../../profiles/*.env")
	for _, f := range files {
		b, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		title := strings.TrimSuffix(filepath.Base(f), ".env")
		has := false
		for _, l := range strings.Split(string(b), "\n") {
			if strings.TrimSpace(l) == "PS4_GNM_PACKED_ARRAYS=1" {
				has = true
			}
		}
		if has != want[title] {
			t.Errorf("%s: PS4_GNM_PACKED_ARRAYS=1 present %v, want %v", title, has, want[title])
		}
	}
}

// TestSpiderManNanCoordsOn: CUSA02299's fog composite samples a froxel volume at a slice that is NaN below 15.9 m;
// the console reads slice 0 there, Metal the last slice (a camera-locked light band). The profile must carry
// PS4_GNM_NAN_COORDS=1 for this title only until another title shows the same pattern.
func TestSpiderManNanCoordsOn(t *testing.T) {
	want := map[string]bool{"CUSA02299": true}
	files, _ := filepath.Glob("../../profiles/*.env")
	for _, f := range files {
		b, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		title := strings.TrimSuffix(filepath.Base(f), ".env")
		has := false
		for _, l := range strings.Split(string(b), "\n") {
			if strings.TrimSpace(l) == "PS4_GNM_NAN_COORDS=1" {
				has = true
			}
		}
		if has != want[title] {
			t.Errorf("%s: PS4_GNM_NAN_COORDS=1 present %v, want %v", title, has, want[title])
		}
	}
}

// TestTitle8GBProfiles checks every profiles/8gb/<TITLE_ID>.env as the title profiles: NAME=value lines that the runtime
// reads, a title profile next to it, and play.sh --dry-run with PS4_8GB=1 lists them all as 8 GB mode settings.
func TestTitle8GBProfiles(t *testing.T) {
	files, err := filepath.Glob("../../profiles/8gb/*.env")
	if err != nil || len(files) == 0 {
		t.Fatalf("no 8 GB profiles found: %v", err)
	}
	for _, f := range files {
		title := strings.TrimSuffix(filepath.Base(f), ".env")
		if _, err := os.Stat("../../profiles/" + title + ".env"); err != nil {
			t.Errorf("%s: no title profile profiles/%s.env", f, title)
		}
		body, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		var names []string
		for _, line := range strings.Split(string(body), "\n") {
			line = strings.TrimSpace(line)
			if line == "" || strings.HasPrefix(line, "#") {
				continue
			}
			name, value, ok := strings.Cut(line, "=")
			if !ok || name == "" || value == "" || strings.ContainsAny(name, " \t") {
				t.Errorf("%s: bad line %q", f, line)
				continue
			}
			names = append(names, name+"="+value)
			out, _ := exec.Command("grep", "-rlF", "--include=*.c", "--include=*.h", "--include=*.m", "--include=*.mm",
				"--include=*.cpp", "\""+name+"\"", "../runtime").Output()
			if len(out) == 0 {
				t.Errorf("%s: nothing reads %s", f, name)
			}
		}
		cmd := exec.Command("bash", "../../scripts/play.sh", title, ".", "--dry-run")
		cmd.Env = append(cleanEnv(), "PS4_8GB=1")
		out, err := cmd.CombinedOutput()
		if err != nil {
			t.Fatalf("PS4_8GB=1 play.sh --dry-run %s: %v\n%s", title, err, out)
		}
		for _, n := range names {
			if !strings.Contains(string(out), n+" (8 GB mode)") {
				t.Errorf("%s: play.sh did not list %s as an 8 GB mode setting\n%s", f, n, out)
			}
		}
	}
}

// TestSpiderMan8GBWaveLoops: CUSA02299's 8 GB mode runs its wave64 kernels with real per-lane loops
// (PS4_GNM_WAVE_LOOPS); other titles' 8 GB profiles do not until each has its own run.
func TestSpiderMan8GBWaveLoops(t *testing.T) {
	files, _ := filepath.Glob("../../profiles/8gb/*.env")
	found := false
	for _, f := range files {
		b, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		title := strings.TrimSuffix(filepath.Base(f), ".env")
		has := false
		for _, l := range strings.Split(string(b), "\n") {
			if strings.TrimSpace(l) == "PS4_GNM_WAVE_LOOPS=1" {
				has = true
			}
		}
		found = found || title == "CUSA02299"
		if has != (title == "CUSA02299") {
			t.Errorf("%s: PS4_GNM_WAVE_LOOPS=1 present %v", title, has)
		}
	}
	if !found {
		t.Error("no 8 GB profile for CUSA02299")
	}
}

// cleanEnv: the environment without PS4_* words (a developer's shell may set some).
func cleanEnv() []string {
	var env []string
	for _, e := range os.Environ() {
		if !strings.HasPrefix(e, "PS4_") {
			env = append(env, e)
		}
	}
	return env
}

// TestPlay8GBMode: the 8 GB mode is off unless PS4_8GB=1; with it its values replace the profile's but not the player's own;
// on a Mac with 8 GB or less play.sh prints a hint and still does not turn it on.
func TestPlay8GBMode(t *testing.T) {
	const title = "CUSA02299"
	run := func(env ...string) string {
		cmd := exec.Command("bash", "../../scripts/play.sh", title, ".", "--dry-run")
		cmd.Env = append(cleanEnv(), env...)
		out, err := cmd.CombinedOutput()
		if err != nil {
			t.Fatalf("play.sh %v: %v\n%s", env, err, out)
		}
		return string(out)
	}
	const big, small = "PS4_HOST_MEMSIZE=25769803776", "PS4_HOST_MEMSIZE=8589934592"
	off := run(big)
	if strings.Contains(off, "PS4_LOW_MEMORY") || strings.Contains(off, "8 GB") || !strings.Contains(off, "PS4_UPSCALE_FACTOR=2\n") {
		t.Errorf("default (24 GB): 8 GB mode words or hint present, or the profile's upscale factor missing:\n%s", off)
	}
	hint := run(small)
	if !strings.Contains(hint, "PS4_8GB=1 scripts/play.sh") || strings.Contains(hint, "PS4_LOW_MEMORY") {
		t.Errorf("8 GB Mac: want the hint and no 8 GB mode words:\n%s", hint)
	}
	if quiet := run(small, "PS4_8GB=0"); strings.Contains(quiet, "PS4_8GB=1") || strings.Contains(quiet, "PS4_LOW_MEMORY") {
		t.Errorf("PS4_8GB=0: hint or 8 GB mode words present:\n%s", quiet)
	}
	on := run(big, "PS4_8GB=1")
	for _, w := range []string{"PS4_LOW_MEMORY=1 (8 GB mode)", "PS4_UPSCALE_FACTOR=1 (8 GB mode)"} {
		if !strings.Contains(on, w) {
			t.Errorf("PS4_8GB=1: %q missing:\n%s", w, on)
		}
	}
	if strings.Contains(on, "PS4_UPSCALE_FACTOR=2") || strings.Contains(on, "(yours)") {
		t.Errorf("PS4_8GB=1: the profile's value or a (yours) label for an 8 GB mode word:\n%s", on)
	}
	if mine := run(big, "PS4_8GB=1", "PS4_UPSCALE_FACTOR=2"); !strings.Contains(mine, "PS4_UPSCALE_FACTOR=2 (yours)") ||
		strings.Contains(mine, "PS4_UPSCALE_FACTOR=1") {
		t.Errorf("PS4_8GB=1 with the player's own upscale factor: want theirs:\n%s", mine)
	}
}
