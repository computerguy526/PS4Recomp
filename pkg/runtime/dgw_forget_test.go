// SPDX-License-Identifier: GPL-2.0-or-later

package recompruntime

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// The depth guest-write tracker (g_dgw + g_dgw_targets in ps4_gnm_draw.mm) is keyed by host texture. A depth
// texture the texture cache dropped (grown depth array, superseded GPU-owned surface) leaves its residency set
// at once but stays alive while the retired list or an in-flight command buffer holds it, so the tracker's weak
// reference still resolves. A sampled use with pending writes (FlushDepthGuestWritesAt) then copied into the
// released texture: box8 ps4restrim rsck, PS4_GNM_RESIDENCY_CHECK ASSERT "depth plane texture ... removed (after
// seq 2905, retired at completed 2907)", CopyDepthPlane at seq 2911. The renderer must forget such textures in
// the tracker like every other texture-keyed map, and drain the retired list before trusting the table.

func funcBody(src, sig string) (string, error) {
	start := strings.Index(src, "\n"+sig)
	if start < 0 {
		return "", errors.New(sig + " not found")
	}
	body := src[start:]
	if end := strings.Index(body, "\n}\n"); end >= 0 {
		body = body[:end]
	}
	return body, nil
}

func dgwForgetRules(src string) error {
	fwd := strings.Index(src, "void ForgetDepthGuestWriteTarget(const void* key);")
	ft := strings.Index(src, "\nvoid ForgetTexture(void* key) {")
	if fwd < 0 || ft < 0 || fwd > ft {
		return errors.New("ForgetDepthGuestWriteTarget is not declared before ForgetTexture")
	}
	def, err := funcBody(src, "void ForgetDepthGuestWriteTarget(const void* key) {")
	if err != nil {
		return err
	}
	if !strings.Contains(def, "g_dgw_targets.erase(") || !strings.Contains(def, "g_dgw.Forget(key)") {
		return errors.New("ForgetDepthGuestWriteTarget does not erase g_dgw_targets and forget g_dgw")
	}
	for _, sig := range []string{"void ForgetTexture(void* key) {", "void OwnTextureDropped(id<MTLTexture> t) {"} {
		b, err := funcBody(src, sig)
		if err != nil {
			return err
		}
		if !strings.Contains(b, "ForgetDepthGuestWriteTarget(") {
			return errors.New(sig + " does not forget the depth guest-write target")
		}
	}
	fl, err := funcBody(src, "void FlushDepthGuestWritesAt(uint64_t address) {")
	if err != nil {
		return err
	}
	drain := strings.Index(fl, "ForgetRetiredTextures(")
	look := strings.Index(fl, "g_dgw_targets.find(")
	if drain < 0 || look < 0 || drain > look {
		return errors.New("FlushDepthGuestWritesAt looks up g_dgw_targets before draining the retired textures")
	}
	return nil
}

func TestDepthGuestWritesForgetReleasedTextures(t *testing.T) {
	path := filepath.Join("modules", "libSceGnmDriver", "ps4_gnm_draw.mm")
	src, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("read %s: %v", path, err)
	}
	if err := dgwForgetRules(string(src)); err != nil {
		t.Fatalf("%s: %v", path, err)
	}

	good := "void ForgetDepthGuestWriteTarget(const void* key);\n" +
		"\nvoid OwnTextureDropped(id<MTLTexture> t) {\n  ForgetDepthGuestWriteTarget(x);\n}\n" +
		"\nvoid ForgetTexture(void* key) {\n  ForgetDepthGuestWriteTarget(key);\n}\n" +
		"\nvoid ForgetDepthGuestWriteTarget(const void* key) {\n  g_dgw_targets.erase(key);\n  g_dgw.Forget(key);\n}\n" +
		"\nvoid FlushDepthGuestWritesAt(uint64_t address) {\n  ForgetRetiredTextures(S.tex);\n  g_dgw_targets.find(key);\n}\n"
	if err := dgwForgetRules(good); err != nil {
		t.Fatalf("the fixed shape was refused: %v", err)
	}
	// negative controls: each rule must bite
	bad := map[string]string{
		"no forget in ForgetTexture":     strings.Replace(good, "{\n  ForgetDepthGuestWriteTarget(key);", "{\n", 1),
		"no forget in OwnTextureDropped": strings.Replace(good, "{\n  ForgetDepthGuestWriteTarget(x);", "{\n", 1),
		"lookup before drain": strings.Replace(good, "  ForgetRetiredTextures(S.tex);\n  g_dgw_targets.find(key);",
			"  g_dgw_targets.find(key);\n  ForgetRetiredTextures(S.tex);", 1),
		"table kept":      strings.Replace(good, "g_dgw_targets.erase(key);", "", 1),
		"tracker kept":    strings.Replace(good, "g_dgw.Forget(key);", "", 1),
		"no forward decl": strings.Replace(good, "void ForgetDepthGuestWriteTarget(const void* key);\n", "", 1),
	}
	for name, s := range bad {
		if dgwForgetRules(s) == nil {
			t.Errorf("negative control %q was accepted", name)
		}
	}
}
