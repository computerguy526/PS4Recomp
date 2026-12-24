package lifter

import (
	"encoding/hex"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	"ps4-recomp/pkg/disasm"

	"golang.org/x/arch/x86/x86asm"
)

func decodeHex(t *testing.T, h string) x86asm.Inst {
	t.Helper()
	b, err := hex.DecodeString(h)
	if err != nil {
		t.Fatal(err)
	}
	in, err := disasm.Decode(b)
	if err != nil {
		t.Fatalf("decode %s: %v", h, err)
	}
	return in
}

func TestCheckGatedPair(t *testing.T) {
	for _, c := range []struct {
		name, orig, repl string
		ok               bool
	}{
		{"add imm32", "4981c700ffffff", "4981c780fdffff", true}, // add r15, -0x100 / -0x280
		{"add r12 imm32", "4981c470ffffff", "4981c498feffff", true},
		{"mov imm32", "b810000000", "b820000000", true},               // mov eax, 0x10 / 0x20
		{"other register", "4981c700ffffff", "4981c400ffffff", false}, // r15 -> r12
		{"other op", "4981c700ffffff", "4981ef00ffffff", false},       // add -> sub
		{"other length", "4983c710", "4981c710000000", false},         // imm8 vs imm32 form
		{"jump", "eb05", "eb07", false},
		{"call", "e800000000", "e810000000", false},
		{"memory operand", "8b4310", "8b4318", false}, // mov eax, [rbx+0x10] / +0x18
	} {
		err := CheckGatedPair(decodeHex(t, c.orig), decodeHex(t, c.repl))
		if (err == nil) != c.ok {
			t.Errorf("%s: got %v, want ok=%v", c.name, err, c.ok)
		}
	}
}

// gatedExecCases: each instruction pair runs lifted three ways from the same registers and
// NZCV: the original alone, the replacement alone, and gated with the word off and on. Gated
// must equal the plain lift of the selected variant in every GPR and NZCV.
var gatedExecCases = []struct {
	name, orig, repl string
	regs             map[x86asm.Reg]uint64
	nzcv             uint64
}{
	{"add r15 (DRS floor width)", "4981c700ffffff", "4981c780fdffff", map[x86asm.Reg]uint64{x86asm.R15: 1920}, 0},
	{"add r12 (DRS floor height)", "4981c470ffffff", "4981c498feffff", map[x86asm.Reg]uint64{x86asm.R12: 1080}, 0x60000000},
	{"add to zero", "4881c000010000", "4881c010000000", map[x86asm.Reg]uint64{x86asm.RAX: 0xffffffffffffff00}, 0},
	{"cmp sets flags", "4981fc10000000", "4981fcd0020000", map[x86asm.Reg]uint64{x86asm.R12: 0x200}, 0x20000000},
	{"and (logical carry)", "4881e3ff000000", "4881e30f000000", map[x86asm.Reg]uint64{x86asm.RBX: 0x1234}, 0x20000000},
	{"movabs imm64", "48b80000000000ffffff", "48b80000000080fdffff", map[x86asm.Reg]uint64{x86asm.RAX: 1}, 0},
	{"mov imm", "b810000000", "b8d0020000", map[x86asm.Reg]uint64{x86asm.RAX: 0xdeadbeefcafef00d}, 0x90000000},
}

func TestLiftGatedExec(t *testing.T) {
	if runtime.GOOS != "darwin" || runtime.GOARCH != "arm64" {
		t.Skip("needs an arm64 Mac")
	}
	if _, err := exec.LookPath("clang"); err != nil {
		t.Skip("clang not found")
	}
	l := NewArm64Lifter(map[uint64]bool{})
	const pc = 0x1000
	fn := &disasm.Function{EntryAddr: pc, EndAddr: pc + 0x100,
		Blocks: map[uint64]*disasm.BasicBlock{pc: {StartAddr: pc}}, BlockOrder: []uint64{pc}}
	var asm, c strings.Builder
	asm.WriteString(".text\n")
	// state: 16 GPRs in execRegs order, then NZCV
	emitFn := func(name string, body []string) {
		fmt.Fprintf(&asm, ".globl _%s\n.p2align 2\n_%s:\n", name, name)
		asm.WriteString("    stp x29, x30, [sp, #-112]!\n    mov x29, sp\n    stp x19, x20, [sp, #16]\n    stp x21, x22, [sp, #32]\n" +
			"    stp x23, x24, [sp, #48]\n    stp x25, x26, [sp, #64]\n    stp x27, x28, [sp, #80]\n    str x0, [sp, #96]\n")
		for k, r := range execRegs {
			fmt.Fprintf(&asm, "    ldr %s, [x0, #%d]\n", arm64RegMap[r].X, 8*k)
		}
		asm.WriteString("    ldr x1, [x0, #128]\n    msr nzcv, x1\n    mov x28, #0\n")
		for _, ln := range body {
			asm.WriteString(ln + "\n")
		}
		asm.WriteString("    mrs x17, nzcv\n    ldr x16, [sp, #96]\n    str x17, [x16, #128]\n")
		for k, r := range execRegs {
			fmt.Fprintf(&asm, "    str %s, [x16, #%d]\n", arm64RegMap[r].X, 8*k)
		}
		asm.WriteString("    ldp x19, x20, [sp, #16]\n    ldp x21, x22, [sp, #32]\n    ldp x23, x24, [sp, #48]\n" +
			"    ldp x25, x26, [sp, #64]\n    ldp x27, x28, [sp, #80]\n    ldp x29, x30, [sp], #112\n    ret\n")
	}
	c.WriteString("#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\nuint32_t recomp_gate_t = 0;\n" +
		"typedef void (*fn_t)(uint64_t *);\nstatic int fail;\n")
	var table strings.Builder
	for i, gc := range gatedExecCases {
		o, r := decodeHex(t, gc.orig), decodeHex(t, gc.repl)
		inst := disasm.Instruction{Address: pc, Inst: o}
		next := pc + uint64(o.Len)
		po, err := l.LiftInstructionToBuf(inst, next, fn, nil)
		if err != nil {
			t.Fatalf("%s: %v", gc.name, err)
		}
		l.cpol = carrySub
		pr, err := l.LiftInstructionToBuf(disasm.Instruction{Address: pc, Inst: r}, next, fn, nil)
		if err != nil {
			t.Fatalf("%s: %v", gc.name, err)
		}
		l.cpol = carrySub
		g, err := l.LiftGatedToBuf(inst, r, "_recomp_gate_t", next, fn, nil)
		if err != nil {
			t.Fatalf("%s: %v", gc.name, err)
		}
		// every variant is read out in the sense block boundaries use
		end := l.EndBlock(inst)
		l.cpol = carrySub
		emitFn(fmt.Sprintf("plain_o_%d", i), append(po, end...))
		emitFn(fmt.Sprintf("plain_r_%d", i), append(pr, end...))
		emitFn(fmt.Sprintf("gated_%d", i), append(g, end...))
		fmt.Fprintf(&c, "void plain_o_%d(uint64_t *); void plain_r_%d(uint64_t *); void gated_%d(uint64_t *);\n", i, i, i)
		var init []string
		for k, reg := range execRegs {
			if v, ok := gc.regs[reg]; ok {
				init = append(init, fmt.Sprintf("[%d] = 0x%xull", k, v))
			}
		}
		init = append(init, fmt.Sprintf("[16] = 0x%xull", gc.nzcv))
		fmt.Fprintf(&table, "    { \"%s\", plain_o_%d, plain_r_%d, gated_%d, { %s } },\n", gc.name, i, i, i, strings.Join(init, ", "))
	}
	c.WriteString("static const struct { const char *name; fn_t o, r, g; uint64_t st[17]; } cases[] = {\n" + table.String() + "};\n")
	c.WriteString(`int main(void) {
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (int on = 0; on < 2; on++) {
            uint64_t want[17], got[17];
            memcpy(want, cases[i].st, sizeof want);
            memcpy(got, cases[i].st, sizeof got);
            (on ? cases[i].r : cases[i].o)(want);
            recomp_gate_t = (uint32_t)on;
            cases[i].g(got);
            recomp_gate_t = 0;
            if (memcmp(want, got, sizeof want)) {
                fail++;
                for (int k = 0; k < 17; k++)
                    if (want[k] != got[k]) printf("FAIL %s gate=%d slot %d: want 0x%llx got 0x%llx\n", cases[i].name, on, k,
                                                  (unsigned long long)want[k], (unsigned long long)got[k]);
            }
        }
        uint64_t a[17], b[17];
        memcpy(a, cases[i].st, sizeof a);
        memcpy(b, cases[i].st, sizeof b);
        cases[i].o(a);
        cases[i].r(b);
        if (!memcmp(a, b, sizeof a)) { printf("FAIL %s: the variants do not differ\n", cases[i].name); fail++; }
    }
    printf(fail ? "FAILED\n" : "PASS\n");
    return fail != 0;
}
`)
	dir := t.TempDir()
	if err := os.WriteFile(filepath.Join(dir, "g.s"), []byte(asm.String()), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "m.c"), []byte(c.String()), 0o644); err != nil {
		t.Fatal(err)
	}
	bin := filepath.Join(dir, "gated")
	if out, err := exec.Command("clang", "-O1", "-o", bin, filepath.Join(dir, "m.c"), filepath.Join(dir, "g.s")).CombinedOutput(); err != nil {
		t.Fatalf("build: %v\n%s\n%s", err, out, asm.String())
	}
	out, err := exec.Command(bin).CombinedOutput()
	if err != nil || !strings.Contains(string(out), "PASS") {
		t.Fatalf("%v\n%s", err, out)
	}
}

// TestLiftGatedRejects: a pair that is not the same shape is refused before anything is lifted.
func TestLiftGatedRejects(t *testing.T) {
	l := NewArm64Lifter(map[uint64]bool{})
	inst := disasm.Instruction{Address: 0x1000, Inst: decodeHex(t, "4981c700ffffff")}
	if _, err := l.LiftGatedToBuf(inst, decodeHex(t, "4981c400ffffff"), "_g", 0x1007, nil, nil); err == nil {
		t.Fatal("a pair on different registers was lifted")
	}
}
