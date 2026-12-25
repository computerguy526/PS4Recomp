package emitter

import (
	"bytes"
	"strings"
	"testing"

	"ps4-recomp/pkg/disasm"
	"ps4-recomp/pkg/elfloader"
	"ps4-recomp/pkg/lifter"

	"golang.org/x/arch/x86/x86asm"
)

// synthetic sites: instructions written by the test itself
var (
	gw1  = []byte{0x49, 0x81, 0xc7, 0x00, 0xff, 0xff, 0xff} // add r15, -0x100
	gw2  = []byte{0x49, 0x81, 0xc4, 0x70, 0xff, 0xff, 0xff}
	godd = []byte{0xb8, 0x10, 0x00, 0x00, 0x00}
)

var gatedFile = "# synthetic sites\n" +
	"w   0x100 7 " + GatedHash(gw1) + " 3:80fdffff # -0x100 -> -0x280\n" +
	"w   0x200 7 " + GatedHash(gw2) + " 3:98feffff\n" +
	"odd 0x300 5 " + GatedHash(godd) + " 1:20000000\n"

func gatedImage() *elfloader.LoadedELF {
	img := make([]byte, 0x400)
	copy(img[0x100:], gw1)
	copy(img[0x200:], gw2)
	copy(img[0x300:], godd)
	return &elfloader.LoadedELF{MemoryImage: img}
}

func TestParseGatedPatches(t *testing.T) {
	s, err := ParseGatedPatches(strings.NewReader(gatedFile))
	if err != nil || len(s) != 3 {
		t.Fatalf("got %d sites, %v", len(s), err)
	}
	if s[0].Name != "w" || s[0].Addr != 0x100 || s[0].Len != 7 || s[0].Off != 3 || len(s[0].New) != 4 || s[2].Addr != 0x300 {
		t.Fatalf("bad parse: %+v", s[0])
	}
	h := GatedHash(gw1)
	for _, bad := range []string{
		"w 0x100 7 " + h,                                 // four fields
		"W 0x100 7 " + h + " 3:80fdffff",                 // upper case name
		"w zz 7 " + h + " 3:80fdffff",                    // address
		"w 0x100 16 " + h + " 3:80fdffff",                // length
		"w 0x100 7 abcd 3:80fdffff",                      // hash
		"w 0x100 7 " + h + " 4:80fdffff",                 // past the end
		"w 0x100 7 " + h + " 0:80",                       // over the first byte
		"w 0x100 7 " + h + " 3:8g",                       // hex
		"w 0x1 7 " + h + " 3:80\nv 0x1 7 " + h + " 3:80", // same address twice
	} {
		if _, err := ParseGatedPatches(strings.NewReader(bad)); err == nil {
			t.Errorf("accepted %q", bad)
		}
	}
}

func TestSetGatedPatchesAllOrNothing(t *testing.T) {
	sites, _ := ParseGatedPatches(strings.NewReader(gatedFile))
	e := &AsmEmitter{elf: gatedImage()}
	e.SetGatedPatches(sites)
	if len(e.gated) != 3 || len(e.Warnings) != 0 {
		t.Fatalf("kept %d, warnings %v", len(e.gated), e.Warnings)
	}
	if got := e.GatedSummary(); got != "odd (1 sites, PS4_GUEST_PATCH=odd), w (2 sites, PS4_GUEST_PATCH=w)" {
		t.Fatalf("summary %q", got)
	}

	// another version of the game: one of w's hashes does not match -> all of w is left out, odd stays
	img := gatedImage()
	img.MemoryImage[0x203] = 0x71
	sites, _ = ParseGatedPatches(strings.NewReader(gatedFile))
	e = &AsmEmitter{elf: img}
	e.SetGatedPatches(sites)
	if len(e.gated) != 1 || e.gated[0x300] == nil {
		t.Fatalf("kept %v", e.gated)
	}
	if len(e.Warnings) != 1 || !strings.Contains(e.Warnings[0], "gated patch w left out: 0x200 does not hold") {
		t.Fatalf("warnings %v", e.Warnings)
	}
	if err := e.checkGatedUsed(); err == nil || strings.Contains(err.Error(), "w 0x") {
		t.Fatalf("a patch left out must not be asked for: %v", err)
	}

	// a site past the image
	sites, _ = ParseGatedPatches(strings.NewReader("a 0x3fe 7 " + GatedHash(gw1) + " 3:80fdffff\n"))
	e = &AsmEmitter{elf: gatedImage()}
	e.SetGatedPatches(sites)
	if len(e.gated) != 0 || len(e.Warnings) != 1 || !strings.Contains(e.Warnings[0], "outside") {
		t.Fatalf("kept %v, warnings %v", e.gated, e.Warnings)
	}
}

// The shipped site files parse, and a game whose bytes differ builds without them.
func TestBuiltinGatedPatches(t *testing.T) {
	if BuiltinGatedPatches("CUSA00000") != nil || BuiltinGatedPatches("../x") != nil {
		t.Fatal("a title without sites has a file")
	}
	f := BuiltinGatedPatches("CUSA02299")
	if f == nil {
		t.Fatal("no shipped sites")
	}
	defer f.Close()
	sites, err := ParseGatedPatches(f)
	if err != nil || len(sites) != 7 {
		t.Fatalf("%d sites, %v", len(sites), err)
	}
	e := &AsmEmitter{elf: &elfloader.LoadedELF{MemoryImage: make([]byte, 0x2000000)}}
	e.SetGatedPatches(sites)
	if len(e.gated) != 0 || len(e.Warnings) != 1 || e.checkGatedUsed() != nil {
		t.Fatalf("kept %v, warnings %v", e.gated, e.Warnings)
	}
}

func TestGateTableAndUse(t *testing.T) {
	sites, _ := ParseGatedPatches(strings.NewReader(gatedFile))
	e := &AsmEmitter{elf: gatedImage()}
	e.SetGatedPatches(sites)
	var b bytes.Buffer
	e.writeGateTable(&b)
	want := "#include \"recomp_gates.h\"\n\nuint32_t recomp_gate_odd = 0;\nuint32_t recomp_gate_w = 0;\n" +
		"static const RecompGate recomp_gate_table[] = {\n    {\"odd\", &recomp_gate_odd, 1},\n    {\"w\", &recomp_gate_w, 2},\n    {0, 0, 0},\n};\n\n"
	if b.String() != want {
		t.Fatalf("table:\n%s", b.String())
	}
	if gateSymbol("w") != "_recomp_gate_w" {
		t.Fatal(gateSymbol("w"))
	}
	// a site no lifted function reached fails the build
	e.gated[0x100].used.Add(1)
	e.gated[0x300].used.Add(1)
	if err := e.checkGatedUsed(); err == nil || !strings.Contains(err.Error(), "w 0x200") {
		t.Fatalf("got %v", err)
	}
	e.gated[0x200].used.Add(1)
	if err := e.checkGatedUsed(); err != nil {
		t.Fatal(err)
	}

	// no gated patches: an empty table, so recomp_gates_init still names what PS4_GUEST_PATCH asks for
	b.Reset()
	(&AsmEmitter{}).writeGateTable(&b)
	if !strings.Contains(b.String(), "recomp_gate_table[] = {\n    {0, 0, 0},\n};") {
		t.Fatalf("empty table:\n%s", b.String())
	}
}

// The drs720 width-threshold site rewrites only the imm32 of a 6-byte CMP r32, imm32 (to 0x400), and that
// same-shape pair passes the lifter's gate check (synthetic encoding, no game bytes).
func TestBuiltinDrs720ThresholdSite(t *testing.T) {
	f := BuiltinGatedPatches("CUSA02299")
	if f == nil {
		t.Fatal("no shipped sites")
	}
	defer f.Close()
	sites, err := ParseGatedPatches(f)
	if err != nil {
		t.Fatal(err)
	}
	var s *GatedSite
	for _, x := range sites {
		if x.Addr == 0x1357de1 {
			s = x
		}
	}
	if s == nil || s.Name != "drs720" || s.Len != 6 || s.Off != 2 || !bytes.Equal(s.New, []byte{0, 4, 0, 0}) {
		t.Fatalf("threshold site %+v", s)
	}
	orig := []byte{0x81, 0xfb, 0x00, 0x01, 0x00, 0x00} // cmp ebx, 0x100
	repl := append([]byte(nil), orig...)
	copy(repl[s.Off:], s.New)
	o, err1 := disasm.Decode(orig)
	r, err2 := disasm.Decode(repl)
	if err1 != nil || err2 != nil || o.Len != 6 || r.Len != 6 {
		t.Fatalf("decode %v %v", err1, err2)
	}
	if err := lifter.CheckGatedPair(o, r); err != nil {
		t.Fatal(err)
	}
	if imm, ok := r.Args[1].(x86asm.Imm); !ok || imm != 0x400 {
		t.Fatalf("replacement immediate %v", r.Args[1])
	}
}
