// SPDX-License-Identifier: GPL-2.0-or-later

// ps4-merge-app0 overlays an extracted PS4 update onto an extracted base game folder.
package main

import (
	"flag"
	"fmt"
	"os"

	"ps4-recomp/pkg/app0merge"
)

func main() {
	patch := flag.String("patch", "", "extracted update folder (optional)")
	mode := flag.String("mode", "clone", "clone (APFS, no extra disk) | symlink | copy")
	rm := flag.String("remove-list", "", "file of app0-relative paths to drop from the result")
	keep := flag.Bool("keep-base-sfo", false, "keep the base sce_sys/param.sfo")
	flag.Usage = func() {
		fmt.Fprintln(os.Stderr, "usage: ps4-merge-app0 [-patch <update-folder>] [-mode clone|symlink|copy] <base-folder> <out-folder>")
	}
	flag.Parse()
	if flag.NArg() != 2 {
		flag.Usage()
		os.Exit(2)
	}
	r, err := app0merge.Merge(flag.Arg(0), *patch, flag.Arg(1), app0merge.Options{Mode: app0merge.Mode(*mode), RemoveList: *rm, KeepBaseSFO: *keep})
	if err != nil {
		fmt.Fprintln(os.Stderr, "Error:", err)
		os.Exit(1)
	}
	fmt.Printf("app0 merged: base=%s patch=%s files=%d dirs=%d replaced=%d added=%d removed=%d eboot=%s param.sfo=%s\n",
		r.BaseRoot, r.PatchRoot, r.Files, r.Dirs, r.Replaced, r.Added, r.Removed, r.Ebootfrom, r.SFOFrom)
}
