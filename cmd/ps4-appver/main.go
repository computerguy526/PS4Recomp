// SPDX-License-Identifier: GPL-2.0-or-later

// Command ps4-appver prints "<TITLE_ID> <APP_VER>" of an extracted game folder, from its
// sce_sys/param.sfo (used by scripts/check-version.sh).
package main

import (
	"fmt"
	"os"

	"ps4-recomp/pkg/sfo"
)

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "usage: ps4-appver <game-folder>")
		os.Exit(2)
	}
	id, ver, err := sfo.AppInfo(os.Args[1])
	if err != nil {
		fmt.Fprintln(os.Stderr, "ps4-appver:", err)
		os.Exit(1)
	}
	fmt.Println(id, ver)
}
