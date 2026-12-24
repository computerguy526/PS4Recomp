package emitter

import (
	"bufio"
	"bytes"
	"crypto/sha256"
	"embed"
	"encoding/hex"
	"fmt"
	"io"
	"io/fs"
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
// A site file holds no game bytes: per site the address, the length of the instruction there, a
// hash of its original bytes and the new value of its immediate, one site per line:
//
//	# name  address    length  sha256 of the original (first 16 hex)  offset:new bytes
//	drs     0x123456   7       0123456789abcdef                       3:80fdffff
//
// The replacement instruction is the player's own original with those bytes written over at that
// offset. A patch is all or nothing: when the hash of one of its sites does not match, or the pair
// cannot be gated, the whole patch is left out of the build (a warning says why), so another
// version of the game builds untouched.
//
// Site files that ship with the recompiler are in gated/<TITLE_ID>.gated (BuiltinGatedPatches).

// GatedSite is one line of a gated-patch file.
type GatedSite struct {
	Name string
	Addr uint64
	Len  int    // length of the original instruction
	Hash string // GatedHash of its bytes
	Off  int    // where New goes in the instruction
	New  []byte // the new immediate

	repl x86asm.Inst
	used atomic.Int32 // times lifted (once per function that contains the address)
}

//go:embed gated
var builtinGated embed.FS

// BuiltinGatedPatches opens the site file that ships for a title, or returns nil when there is none.
func BuiltinGatedPatches(titleID string) fs.File {
	if !gateTitleRE.MatchString(titleID) {
		return nil
	}
	f, err := builtinGated.Open("gated/" + titleID + ".gated")
	if err != nil {
		return nil
	}
	return f
}

// GatedHash names the original bytes of a site.
func GatedHash(b []byte) string {
	h := sha256.Sum256(b)
	return hex.EncodeToString(h[:8])
}

var gateTitleRE = regexp.MustCompile(`^[A-Z]{4}[0-9]{5}$`)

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
		if len(f) != 5 {
			return nil, fmt.Errorf("line %d: want <name> <address> <length> <hash> <offset>:<new hex>", n)
		}
		if !gateNameRE.MatchString(f[0]) {
			return nil, fmt.Errorf("line %d: name %q: use 1-32 of a-z 0-9 _", n, f[0])
		}
		addr, err := strconv.ParseUint(strings.TrimPrefix(f[1], "0x"), 16, 64)
		if err != nil {
			return nil, fmt.Errorf("line %d: address %q: %v", n, f[1], err)
		}
		length, err := strconv.Atoi(f[2])
		if err != nil || length < 1 || length > 15 {
			return nil, fmt.Errorf("line %d: length %q: an instruction has 1-15 bytes", n, f[2])
		}
		if h, err := hex.DecodeString(f[3]); err != nil || len(h) != 8 {
			return nil, fmt.Errorf("line %d: hash %q: want 16 hex digits", n, f[3])
		}
		off, val, ok := strings.Cut(f[4], ":")
		at, err1 := strconv.Atoi(off)
		repl, err2 := hex.DecodeString(val)
		if !ok || err1 != nil || err2 != nil || at < 1 || len(repl) == 0 || at+len(repl) > length {
			return nil, fmt.Errorf("line %d: new value %q: want <offset>:<hex> inside the instruction, past its first byte", n, f[4])
		}
		for _, s := range out {
			if s.Addr == addr {
				return nil, fmt.Errorf("line %d: address 0x%x listed twice", n, addr)
			}
		}
		out = append(out, &GatedSite{Name: f[0], Addr: addr, Len: length, Hash: strings.ToLower(f[3]), Off: at, New: repl})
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
		if s.Addr > uint64(len(img)) || uint64(s.Len) > uint64(len(img))-s.Addr {
			bad[s.Name] = fmt.Sprintf("0x%x is outside the game's image", s.Addr)
			continue
		}
		orig := img[s.Addr : s.Addr+uint64(s.Len)]
		if GatedHash(orig) != s.Hash {
			bad[s.Name] = fmt.Sprintf("0x%x does not hold the expected instruction (another version of the game?)", s.Addr)
			continue
		}
		repl := append([]byte(nil), orig...)
		copy(repl[s.Off:], s.New)
		o, err1 := disasm.Decode(orig)
		r, err2 := disasm.Decode(repl)
		if err1 != nil || err2 != nil || o.Len != s.Len {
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
