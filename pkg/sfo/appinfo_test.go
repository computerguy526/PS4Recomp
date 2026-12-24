// SPDX-License-Identifier: GPL-2.0-or-later

package sfo

import (
	"os"
	"path/filepath"
	"testing"
)

func TestAppInfo(t *testing.T) {
	write := func(dir, rel string, es []Entry) {
		p := filepath.Join(dir, rel)
		if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(p, Build(es), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	full := []Entry{{Key: "APP_VER", Str: "01.18"}, {Key: "TITLE_ID", Str: "CUSA00001"}, {Key: "VERSION", Str: "01.00"}}
	for _, rel := range []string{"sce_sys/param.sfo", "sce_sys/sce_sys/param.sfo", "param.sfo"} {
		dir := t.TempDir()
		write(dir, rel, full)
		id, ver, err := AppInfo(dir)
		if err != nil || id != "CUSA00001" || ver != "01.18" {
			t.Errorf("%s: %q %q %v", rel, id, ver, err)
		}
	}
	if _, _, err := AppInfo(t.TempDir()); err == nil {
		t.Error("no param.sfo: no error")
	}
	dir := t.TempDir()
	write(dir, "sce_sys/param.sfo", []Entry{{Key: "TITLE_ID", Str: "CUSA00001"}})
	if _, _, err := AppInfo(dir); err == nil {
		t.Error("no APP_VER: no error")
	}
}
