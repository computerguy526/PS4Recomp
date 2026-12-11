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
