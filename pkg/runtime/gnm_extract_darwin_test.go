// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

func moduleRoot(t *testing.T) string {
	t.Helper()
	root, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(root, "tools", "gnm_extract")); err != nil {
		t.Skip("tools/gnm_extract is not here")
	}
	return root
}

// TestGuestDecodeFind: finding a library function of a title by a string it uses.
func TestGuestDecodeFind(t *testing.T) {
	root := moduleRoot(t)
	bin := filepath.Join(t.TempDir(), "find")
	out, err := exec.Command("clang", "-Wall", "-Werror", "-Icore", filepath.Join(root, "tests", "guest_decode", "find_test.c"),
		"-o", bin).CombinedOutput()
	if err != nil {
		t.Fatalf("build: %v\n%s", err, out)
	}
	if out, err := exec.Command(bin).CombinedOutput(); err != nil {
		t.Fatalf("%v\n%s", err, out)
	}
}

// TestGnmExtract: the shader extractor on made-up archives, programs and a made-up decoder.
func TestGnmExtract(t *testing.T) {
	root := moduleRoot(t)
	gcn := filepath.Join(root, "3rdparty", "gcn-recompiler")
	libs := []string{filepath.Join(gcn, "libgcn_recompiler.a"), filepath.Join(root, "3rdparty", "spirv-cross", "libspirv-cross.a")}
	for _, l := range libs {
		if _, err := os.Stat(l); err != nil {
			t.Skipf("run scripts/build.sh first: %v", err)
		}
	}
	tmp := t.TempDir()
	run := func(env []string, name string, args ...string) string {
		t.Helper()
		cmd := exec.Command(name, args...)
		cmd.Env = append(os.Environ(), env...)
		out, err := cmd.CombinedOutput()
		if err != nil {
			t.Fatalf("%s: %v\n%s", filepath.Base(name), err, out)
		}
		return string(out)
	}
	tool, test := filepath.Join(tmp, "gnm-extract"), filepath.Join(tmp, "test")
	run([]string{"OUT=" + tool}, filepath.Join(root, "tools", "gnm_extract", "build.sh"))
	ext := filepath.Join(gcn, "externals")
	args := []string{"-std=c++23", "-DNDEBUG", "-DFMT_USE_NONTYPE_TEMPLATE_ARGS=0", "-DGCN_HAVE_MSL=1", "-Wno-everything",
		"-I" + filepath.Join(gcn, "include"), "-I" + filepath.Join(gcn, "src"), "-I" + gcn, "-I" + filepath.Join(ext, "fmt", "include"),
		"-I" + filepath.Join(ext, "magic_enum", "include"), "-I" + filepath.Join(ext, "boost"),
		"-I" + filepath.Join(root, "3rdparty", "spirv-cross"), "-I" + filepath.Join(root, "tools", "gnm_extract"),
		"-I" + filepath.Join(root, "pkg", "runtime", "modules", "libSceGnmDriver"),
		filepath.Join(root, "tests", "gnm_extract", "extract_test.cpp"),
		filepath.Join(root, "pkg", "runtime", "modules", "libSceGnmDriver", "ps4_gnm_guest_record.cpp")}
	run(nil, "clang++", append(append(args, libs...), "-lz", "-o", test)...)
	run(nil, test)

	game, out := filepath.Join(tmp, "CUSA00000"), filepath.Join(tmp, "out")
	run(nil, test, "make", tmp)
	run([]string{"EXTRACT_TEST_DECODER=1"}, tool, game, out, "--app", test)
	run(nil, test, "check", out, "2")
	// a session record: its kernel (not in the game files) and its pipeline join the pack and the list
	rec, recOut := filepath.Join(tmp, "guest.rec"), filepath.Join(tmp, "rec")
	run(nil, test, "record", rec)
	s := run([]string{"EXTRACT_TEST_DECODER=1"}, tool, game, recOut, "--app", test, "--record", rec)
	if !strings.Contains(s, "record: 1 shaders (0 not translated) of 1 programs (0 of them in the game files), 1 pipelines (1 not in the list before)") ||
		!strings.Contains(s, "record: compute texts 1, made from the game files already 0") {
		t.Fatalf("the record's kernel:\n%s", s)
	}
	run(nil, test, "check", recOut, "3")
	// a shareable list of a record whose program is in the game files (guest_list.h): made and checked, then made again
	// from the game files into the record a session would have written; no prediction without rules
	lrec, list, lout := filepath.Join(tmp, "listed.rec"), filepath.Join(tmp, "T.guest.list"), filepath.Join(tmp, "lout")
	run(nil, test, "listrec", lrec)
	if s := run([]string{"EXTRACT_TEST_DECODER=1"}, tool, game, filepath.Join(tmp, "mk"), "--app", test, "--record", lrec, "--make-guest-list", list); !strings.Contains(s,
		"list: 1 of 1 recorded shaders listed (0 without program, 0 programs not in the game files, 0 with code outside their file, 0 translate otherwise)") ||
		!strings.Contains(s, "records not translated 0, made again not translated 0") {
		t.Fatalf("the list:\n%s", s)
	}
	if s := run([]string{"EXTRACT_TEST_DECODER=1"}, tool, game, lout, "--app", test, "--guest-list", list); !strings.Contains(s,
		"list: 1 of 1 shaders made from the game files (0 not found), 1 pipelines") {
		t.Fatalf("the record of the list:\n%s", s)
	}
	run(nil, test, "same", lrec, filepath.Join(lout, "guest.rec"))
	if _, err := os.Stat(filepath.Join(lout, "CUSA00000.pack")); err == nil {
		t.Error("a prediction without rules beside a list")
	}
	// without the title's decoder: the file that needs none
	plain := filepath.Join(tmp, "plain")
	if s := run(nil, tool, game, plain, "--app", "/nonexistent"); !strings.Contains(s, "1 compressed ones not readable") {
		t.Fatalf("no word of the compressed file:\n%s", s)
	}
	run(nil, test, "check", plain, "1")
	// a folder without shaders is an answer of its own
	if err := exec.Command(tool, t.TempDir(), plain).Run(); err == nil || err.(*exec.ExitError).ExitCode() != 3 {
		t.Fatalf("no shader files: %v", err)
	}
	// ... and leaves the pack and list an earlier run made in that folder as they were, with no .tmp files
	run(nil, test, "check", plain, "1")
	if left, _ := filepath.Glob(filepath.Join(plain, "*.tmp")); len(left) != 0 {
		t.Fatalf("temporary files left: %v", left)
	}
}
