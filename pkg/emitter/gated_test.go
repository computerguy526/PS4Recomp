package emitter

import (
	"bytes"
	"strings"
	"testing"

	"ps4-recomp/pkg/elfloader"
)

const gatedFile = `# synthetic sites
w   0x100  4981c700ffffff 4981c780fdffff  # add r15, -0x100 -> -0x280
w   0x200  4981c470ffffff 4981c498feffff
odd 0x300  b810000000     b820000000
`

func gatedImage() *elfloader.LoadedELF {
	img := make([]byte, 0x400)
	copy(img[0x100:], []byte{0x49, 0x81, 0xc7, 0x00, 0xff, 0xff, 0xff})
	copy(img[0x200:], []byte{0x49, 0x81, 0xc4, 0x70, 0xff, 0xff, 0xff})
	copy(img[0x300:], []byte{0xb8, 0x10, 0x00, 0x00, 0x00})
	return &elfloader.LoadedELF{MemoryImage: img}
}

func TestParseGatedPatches(t *testing.T) {
	s, err := ParseGatedPatches(strings.NewReader(gatedFile))
	if err != nil || len(s) != 3 {
		t.Fatalf("got %d sites, %v", len(s), err)
	}
	if s[0].Name != "w" || s[0].Addr != 0x100 || len(s[0].Orig) != 7 || s[2].Addr != 0x300 {
		t.Fatalf("bad parse: %+v", s[0])
	}
	for _, bad := range []string{
		"w 0x100 4981c700ffffff",                                   // three fields
		"W 0x100 b810000000 b820000000",                            // upper case name
		"w zz b810000000 b820000000",                               // address
		"w 0x100 b810000000 b8200000",                              // lengths differ
		"w 0x100 b8100000g0 b820000000",                            // hex
		"w 0x1 b810000000 b820000000\nv 0x1 b810000000 b820000000", // same address twice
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

	// another version of the game: one of w's sites differs -> all of w is left out, odd stays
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

	// a site past the image and a pair of different shapes
	sites, _ = ParseGatedPatches(strings.NewReader("a 0x3fe 4981c700ffffff 4981c780fdffff\nb 0x100 4981c700ffffff 4981c400ffffff\n"))
	e = &AsmEmitter{elf: gatedImage()}
	e.SetGatedPatches(sites)
	if len(e.gated) != 0 || len(e.Warnings) != 2 || !strings.Contains(e.Warnings[1], "argument 0 differs") {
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
