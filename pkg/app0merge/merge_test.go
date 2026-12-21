// SPDX-License-Identifier: GPL-2.0-or-later

package app0merge

import (
	"os"
	"path/filepath"
	"testing"
)

func wr(t *testing.T, root, rel, s string) {
	t.Helper()
	p := filepath.Join(root, rel)
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(p, []byte(s), 0o644); err != nil {
		t.Fatal(err)
	}
}

func rd(t *testing.T, root, rel string) string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join(root, rel))
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}

func fixture(t *testing.T) (base, patch string) {
	d := t.TempDir()
	base, patch = filepath.Join(d, "base"), filepath.Join(d, "patch")
	wr(t, base, "uroot/eboot.bin", "B-eboot")
	wr(t, base, "uroot/sce_sys/param.sfo", "B-sfo")
	wr(t, base, "uroot/sce_sys/icon0.png", "B-icon")
	wr(t, base, "uroot/Data/a.pak", "B-a")
	wr(t, base, "uroot/data/old.pak", "B-old")
	wr(t, patch, "eboot.bin", "P-eboot")
	wr(t, patch, "sce_sys/param.sfo", "P-sfo")
	wr(t, patch, "DATA/a.pak", "P-a")
	wr(t, patch, "Data/new.pak", "P-new")
	return
}

func TestOverlayAllModes(t *testing.T) {
	for _, m := range []Mode{ModeClone, ModeSymlink, ModeCopy} {
		t.Run(string(m), func(t *testing.T) {
			base, patch := fixture(t)
			out := filepath.Join(t.TempDir(), "app0")
			rep, err := Merge(base, patch, out, Options{Mode: m})
			if err != nil {
				t.Fatal(err)
			}
			if rd(t, out, "eboot.bin") != "P-eboot" || rep.Ebootfrom != "update" {
				t.Error("eboot must come from the update")
			}
			if rd(t, out, "sce_sys/param.sfo") != "P-sfo" || rep.SFOFrom != "update" {
				t.Error("param.sfo must come from the update")
			}
			if rd(t, out, "sce_sys/icon0.png") != "B-icon" {
				t.Error("base-only file lost")
			}
			// case-insensitive: Data/DATA/data are one folder, base spelling kept
			if rd(t, out, "Data/a.pak") != "P-a" || rd(t, out, "Data/new.pak") != "P-new" || rd(t, out, "Data/old.pak") != "B-old" {
				t.Error("case-insensitive merge wrong")
			}
			if rep.Replaced != 3 || rep.Added != 1 {
				t.Errorf("replaced=%d added=%d", rep.Replaced, rep.Added)
			}
			// inputs untouched
			if rd(t, base, "uroot/eboot.bin") != "B-eboot" {
				t.Error("base modified")
			}
		})
	}
}

func TestBaseOnlyAndKeepSFOAndRemove(t *testing.T) {
	base, patch := fixture(t)
	out := filepath.Join(t.TempDir(), "o")
	if _, err := Merge(base, "", out, Options{Mode: ModeCopy}); err != nil || rd(t, out, "eboot.bin") != "B-eboot" {
		t.Fatalf("base only: %v", err)
	}
	rl := filepath.Join(t.TempDir(), "rm.txt")
	os.WriteFile(rl, []byte("# c\n/Data/old.pak\n../../etc\nmissing\n"), 0o644)
	out2 := filepath.Join(t.TempDir(), "o2")
	rep, err := Merge(base, patch, out2, Options{Mode: ModeCopy, KeepBaseSFO: true, RemoveList: rl})
	if err != nil {
		t.Fatal(err)
	}
	if rd(t, out2, "sce_sys/param.sfo") != "B-sfo" || rep.SFOFrom != "base" {
		t.Error("keep base sfo")
	}
	if _, err := os.Stat(filepath.Join(out2, "Data/old.pak")); err == nil || rep.Removed != 1 {
		t.Errorf("remove list: removed=%d", rep.Removed)
	}
}

func TestFileDirConflictAndErrors(t *testing.T) {
	d := t.TempDir()
	b, p := filepath.Join(d, "b"), filepath.Join(d, "p")
	wr(t, b, "eboot.bin", "e")
	wr(t, b, "x", "file")
	wr(t, p, "x/inner", "dir")
	out := filepath.Join(d, "o")
	if _, err := Merge(b, p, out, Options{Mode: ModeCopy}); err != nil || rd(t, out, "x/inner") != "dir" {
		t.Fatalf("file->dir: %v", err)
	}
	if _, err := Merge(b, p, out, Options{Mode: ModeCopy}); err == nil {
		t.Error("non-empty output must fail")
	}
	if _, err := Merge(b, "", filepath.Join(b, "sub"), Options{}); err == nil {
		t.Error("output inside input must fail")
	}
	if _, err := Merge(filepath.Join(d, "none"), "", filepath.Join(d, "o3"), Options{}); err == nil {
		t.Error("missing base must fail")
	}
}
