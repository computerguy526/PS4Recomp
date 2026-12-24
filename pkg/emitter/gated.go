package emitter

import (
	"bufio"
	"bytes"
	"encoding/hex"
	"fmt"
	"io"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync/atomic"

	"ps4-recomp/pkg/disasm"
	"ps4-recomp/pkg/lifter"

	"golang.org/x/arch/x86/x86asm"
)

// Gated patches: instruction replacements chosen at run time. A build made with a gated-patch
// file lifts every listed instruction twice (the original and the replacement, see
// lifter.LiftGatedToBuf); PS4_GUEST_PATCH=<name> turns a patch's sites on when the game starts
// (core/recomp_gates.h). Without it the original code runs, so one build serves a profile that
// wants the patch and every other start that does not.
//
// The file is local data (the sites are a game's addresses and bytes), one site per line:
//
//	# name  address    original bytes   replacement bytes
//	drs     0x123456   4981c700ffffff   4981c780fdffff
//
// A patch is all or nothing: when one of its sites does not hold the original bytes, or the pair
// cannot be gated, the whole patch is left out of the build (a warning says why), so another
// version of the game builds untouched.

// GatedSite is one line of a gated-patch file.
type GatedSite struct {
	Name string
	Addr uint64
	Orig []byte
	Repl []byte

	repl x86asm.Inst
	used atomic.Int32 // times lifted (once per function that contains the address)
}

var gateNameRE = regexp.MustCompile(`^[a-z0-9_]{1,32}$`)

// ParseGatedPatches reads a gated-patch file.
func ParseGatedPatches(r io.Reader) ([]*GatedSite, error) {
	var out []*GatedSite
	sc := bufio.NewScanner(r)
	for n := 1; sc.Scan(); n++ {
		line, _, _ := strings.Cut(sc.Text(), "#")
		f := strings.Fields(line)
		if len(f) == 0 {
			continue
		}
		if len(f) != 4 {
			return nil, fmt.Errorf("line %d: want <name> <address> <original hex> <replacement hex>", n)
		}
		if !gateNameRE.MatchString(f[0]) {
			return nil, fmt.Errorf("line %d: name %q: use 1-32 of a-z 0-9 _", n, f[0])
		}
		addr, err := strconv.ParseUint(strings.TrimPrefix(f[1], "0x"), 16, 64)
		if err != nil {
			return nil, fmt.Errorf("line %d: address %q: %v", n, f[1], err)
		}
		orig, err1 := hex.DecodeString(f[2])
		repl, err2 := hex.DecodeString(f[3])
		if err1 != nil || err2 != nil || len(orig) == 0 || len(orig) != len(repl) {
			return nil, fmt.Errorf("line %d: original and replacement must be hex of the same length", n)
		}
		for _, s := range out {
			if s.Addr == addr {
				return nil, fmt.Errorf("line %d: address 0x%x listed twice", n, addr)
			}
		}
		out = append(out, &GatedSite{Name: f[0], Addr: addr, Orig: orig, Repl: repl})
	}
	return out, sc.Err()
}

// SetGatedPatches checks the sites against the loaded image and keeps the patches whose every
// site holds its original bytes and forms a gated pair. Problems become warnings.
func (e *AsmEmitter) SetGatedPatches(sites []*GatedSite) {
	var img []byte
	if e.elf != nil {
		img = e.elf.MemoryImage
	}
	bad := map[string]string{}
	for _, s := range sites {
		if _, done := bad[s.Name]; done {
			continue
		}
		end := s.Addr + uint64(len(s.Orig))
		if end > uint64(len(img)) || !bytes.Equal(img[s.Addr:end], s.Orig) {
			bad[s.Name] = fmt.Sprintf("0x%x does not hold %x", s.Addr, s.Orig)
			continue
		}
		o, err1 := disasm.Decode(s.Orig)
		r, err2 := disasm.Decode(s.Repl)
		if err1 != nil || err2 != nil || o.Len != len(s.Orig) {
			bad[s.Name] = fmt.Sprintf("0x%x: the bytes are not one instruction each", s.Addr)
			continue
		}
		if err := lifter.CheckGatedPair(o, r); err != nil {
			bad[s.Name] = fmt.Sprintf("0x%x: %v", s.Addr, err)
			continue
		}
		s.repl = r
	}
	e.gated = map[uint64]*GatedSite{}
	for _, s := range sites {
		if why, isBad := bad[s.Name]; isBad {
			if why != "" {
				e.Warnings = append(e.Warnings, fmt.Sprintf("gated patch %s left out: %s", s.Name, why))
				bad[s.Name] = ""
			}
			continue
		}
		e.gated[s.Addr] = s
	}
}

// gateSymbol is the assembly symbol of patch name's run-time word.
func gateSymbol(name string) string { return "_recomp_gate_" + name }

// gatedNames lists the patch names in the build with their site counts, sorted by name.
func (e *AsmEmitter) gatedNames() ([]string, map[string]int) {
	count := map[string]int{}
	for _, s := range e.gated {
		count[s.Name]++
	}
	names := make([]string, 0, len(count))
	for n := range count {
		names = append(names, n)
	}
	sort.Strings(names)
	return names, count
}

// checkGatedUsed fails when a kept site was never lifted (not an instruction start in any
// lifted function): the run-time word would then switch only part of the patch.
func (e *AsmEmitter) checkGatedUsed() error {
	var missing []string
	for _, s := range e.gated {
		if s.used.Load() == 0 {
			missing = append(missing, fmt.Sprintf("%s 0x%x", s.Name, s.Addr))
		}
	}
	if len(missing) > 0 {
		sort.Strings(missing)
		return fmt.Errorf("gated patch sites not found in lifted code: %s", strings.Join(missing, ", "))
	}
	return nil
}

// writeGateTable writes the C side of the gates into dispatch.c: one word per patch and the
// table recomp_gates_init reads.
func (e *AsmEmitter) writeGateTable(w *bytes.Buffer) {
	names, count := e.gatedNames()
	w.WriteString("#include \"recomp_gates.h\"\n\n")
	for _, n := range names {
		fmt.Fprintf(w, "uint32_t recomp_gate_%s = 0;\n", n)
	}
	w.WriteString("static const RecompGate recomp_gate_table[] = {\n")
	for _, n := range names {
		fmt.Fprintf(w, "    {\"%s\", &recomp_gate_%s, %d},\n", n, n, count[n])
	}
	w.WriteString("    {0, 0, 0},\n};\n\n")
}

// GatedSummary is a one-line list of the patches kept, e.g. "drs (2 sites)", or "none".
func (e *AsmEmitter) GatedSummary() string {
	names, count := e.gatedNames()
	if len(names) == 0 {
		return "none"
	}
	parts := make([]string, len(names))
	for i, n := range names {
		parts[i] = fmt.Sprintf("%s (%d sites, PS4_GUEST_PATCH=%s)", n, count[n], n)
	}
	return strings.Join(parts, ", ")
}
