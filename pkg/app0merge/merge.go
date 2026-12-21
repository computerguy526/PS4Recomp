// SPDX-License-Identifier: GPL-2.0-or-later

// Package app0merge builds one merged app0 view from an extracted PS4 base
// folder and an optional extracted update (patch) folder. The update's files win.
// Inputs are plain extracted folders; this package never reads a package file.
package app0merge

import (
	"bufio"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
)

// Mode says how files reach the merged view.
type Mode string

const (
	ModeClone   Mode = "clone"   // APFS clonefile via cp -c: no extra disk, real files
	ModeSymlink Mode = "symlink" // symbolic links to the input files
	ModeCopy    Mode = "copy"    // plain copies
)

// Options controls Merge.
type Options struct {
	Mode        Mode
	RemoveList  string // optional file: one path per line, relative to app0, dropped from the result
	KeepBaseSFO bool   // keep the base sce_sys/param.sfo instead of the update's
}

// Report is what Merge did.
type Report struct {
	BaseRoot, PatchRoot string
	Files, Dirs         int
	Replaced, Added     int
	Removed             int
	Ebootfrom           string // "base", "update"
	SFOFrom             string
	Replacements        []string
}

// Root returns the app0 root inside an extracted folder: the folder itself when it
// holds eboot.bin, else its uroot subfolder (PkgTool layout), else an error.
func Root(dir string) (string, error) {
	for _, c := range []string{dir, filepath.Join(dir, "uroot")} {
		if st, err := os.Stat(filepath.Join(c, "eboot.bin")); err == nil && !st.IsDir() {
			return c, nil
		}
	}
	return "", fmt.Errorf("%s: no eboot.bin in the folder or its uroot subfolder", dir)
}

// RootLoose is like Root but accepts a patch folder without eboot.bin.
func rootLoose(dir string) (string, error) {
	if r, err := Root(dir); err == nil {
		return r, nil
	}
	if st, err := os.Stat(filepath.Join(dir, "uroot")); err == nil && st.IsDir() {
		return filepath.Join(dir, "uroot"), nil
	}
	if st, err := os.Stat(dir); err != nil || !st.IsDir() {
		return "", fmt.Errorf("%s: not a folder", dir)
	}
	return dir, nil
}

type entry struct {
	name string // actual name in the output
	dir  bool
}

// Merge writes the merged view of base (+ patch when not empty) into out.
func Merge(base, patch, out string, o Options) (*Report, error) {
	if o.Mode == "" {
		o.Mode = ModeClone
	}
	br, err := Root(base)
	if err != nil {
		return nil, err
	}
	rep := &Report{BaseRoot: br, Ebootfrom: "base", SFOFrom: "base"}
	var pr string
	if patch != "" {
		if pr, err = rootLoose(patch); err != nil {
			return nil, err
		}
		rep.PatchRoot = pr
	}
	absOut, _ := filepath.Abs(out)
	for _, in := range []string{br, pr} {
		if in == "" {
			continue
		}
		a, _ := filepath.Abs(in)
		if a == absOut || strings.HasPrefix(absOut+"/", a+"/") || strings.HasPrefix(a+"/", absOut+"/") {
			return nil, fmt.Errorf("output %s overlaps input %s", out, in)
		}
	}
	if ents, err := os.ReadDir(out); err == nil && len(ents) > 0 {
		return nil, fmt.Errorf("output %s is not empty", out)
	}
	if err := os.MkdirAll(out, 0o755); err != nil {
		return nil, err
	}
	if err := layer(br, out, o.Mode, nil, rep, false); err != nil {
		return nil, err
	}
	if pr != "" {
		skipSFO := o.KeepBaseSFO
		if err := layer(pr, out, o.Mode, &skipSFO, rep, true); err != nil {
			return nil, err
		}
		if _, err := os.Stat(filepath.Join(pr, "eboot.bin")); err == nil {
			rep.Ebootfrom = "update"
		}
		if !o.KeepBaseSFO {
			if _, err := os.Lstat(filepath.Join(pr, "sce_sys", "param.sfo")); err == nil {
				rep.SFOFrom = "update"
			}
		}
	}
	if o.RemoveList != "" {
		n, err := removeListed(out, o.RemoveList)
		if err != nil {
			return nil, err
		}
		rep.Removed = n
	}
	if st, err := os.Stat(filepath.Join(out, "eboot.bin")); err != nil || st.IsDir() {
		return nil, errors.New("merged view has no eboot.bin")
	}
	sort.Strings(rep.Replacements)
	return rep, nil
}

// layer overlays src onto out. Names match case-insensitively (PFS is case-insensitive).
func layer(src, out string, mode Mode, skipSFO *bool, rep *Report, over bool) error {
	return walk(src, out, "", mode, skipSFO, rep, over)
}

func walk(src, dst, rel string, mode Mode, skipSFO *bool, rep *Report, over bool) error {
	des, err := os.ReadDir(src)
	if err != nil {
		return err
	}
	existing := map[string]entry{}
	if ds, err := os.ReadDir(dst); err == nil {
		for _, d := range ds {
			existing[strings.ToLower(d.Name())] = entry{d.Name(), d.IsDir()}
		}
	}
	for _, d := range des {
		name := d.Name()
		if name == ".DS_Store" {
			continue
		}
		r := filepath.Join(rel, name)
		sp := filepath.Join(src, name)
		info, err := os.Stat(sp) // follows symlinks in the input
		if err != nil {
			return err
		}
		ex, had := existing[strings.ToLower(name)]
		target := filepath.Join(dst, name)
		if had {
			target = filepath.Join(dst, ex.name)
		}
		if info.IsDir() {
			if had && !ex.dir {
				if err := os.Remove(target); err != nil {
					return err
				}
				had = false
			}
			if !had {
				if err := os.MkdirAll(target, 0o755); err != nil {
					return err
				}
				rep.Dirs++
			}
			if err := walk(sp, target, r, mode, skipSFO, rep, over); err != nil {
				return err
			}
			continue
		}
		if skipSFO != nil && *skipSFO && strings.EqualFold(r, filepath.Join("sce_sys", "param.sfo")) {
			continue
		}
		if had {
			if err := os.RemoveAll(target); err != nil {
				return err
			}
			if over {
				rep.Replaced++
				rep.Replacements = append(rep.Replacements, r)
			}
		} else if over {
			rep.Added++
		}
		if err := place(sp, target, mode); err != nil {
			return err
		}
		if !had || over {
			rep.Files++
		}
		if had && over {
			rep.Files-- // replaced file: count once
		}
	}
	return nil
}

func place(src, dst string, mode Mode) error {
	abs, err := filepath.Abs(src)
	if err != nil {
		return err
	}
	switch mode {
	case ModeSymlink:
		return os.Symlink(abs, dst)
	case ModeCopy:
		return exec.Command("cp", "-p", abs, dst).Run()
	default:
		if out, err := exec.Command("cp", "-c", abs, dst).CombinedOutput(); err != nil {
			return fmt.Errorf("clone %s: %v (%s); the output folder must be on the same APFS volume as the inputs, or use -mode symlink/copy", src, err, strings.TrimSpace(string(out)))
		}
		return nil
	}
}

func removeListed(root, list string) (int, error) {
	f, err := os.Open(list)
	if err != nil {
		return 0, err
	}
	defer f.Close()
	n := 0
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		l := strings.TrimSpace(sc.Text())
		if l == "" || strings.HasPrefix(l, "#") {
			continue
		}
		l = filepath.Clean("/" + l)[1:]
		if l == "" || l == "." {
			return n, errors.New("remove list: refusing to remove the root")
		}
		if _, err := os.Lstat(filepath.Join(root, l)); err == nil {
			if err := os.RemoveAll(filepath.Join(root, l)); err != nil {
				return n, err
			}
			n++
		}
	}
	return n, sc.Err()
}
