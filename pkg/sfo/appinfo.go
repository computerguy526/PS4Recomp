// SPDX-License-Identifier: GPL-2.0-or-later

package sfo

import (
	"fmt"
	"path/filepath"
)

// AppInfo reads TITLE_ID and APP_VER from an extracted game folder, at the places the runtime
// looks for param.sfo (ps4_sfo.c).
func AppInfo(dir string) (titleID, appVer string, err error) {
	for _, rel := range []string{"sce_sys/param.sfo", "sce_sys/sce_sys/param.sfo", "param.sfo"} {
		f, e := Load(filepath.Join(dir, rel))
		if e != nil {
			err = e
			continue
		}
		titleID, _ = f.String("TITLE_ID")
		appVer, _ = f.String("APP_VER")
		if appVer == "" {
			return titleID, "", fmt.Errorf("%s: no APP_VER", filepath.Join(dir, rel))
		}
		return titleID, appVer, nil
	}
	return "", "", err
}
