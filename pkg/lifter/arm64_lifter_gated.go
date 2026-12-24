package lifter

import (
	"fmt"
	"strconv"

	"ps4-recomp/pkg/disasm"

	"golang.org/x/arch/x86/x86asm"
)

// Gated instruction variants: one guest instruction lifted twice, the original and a
// replacement, with a branch on a host word between them. The word is chosen at run time (by a
// profile setting), so one build serves both behaviours and the original stays the default.
//
//	adrp x16, <gate>@PAGE
//	ldr  w16, [x16, <gate>@PAGEOFF]
//	cbnz w16, L_gate_on
//	<original>
//	b    L_gate_end
//	L_gate_on:
//	<replacement>
//	L_gate_end:
//
// x16 is free at an instruction boundary (it is every lowering's scratch register), and the
// load and CBNZ leave NZCV alone. Both variants must leave the lifter in the same state (the
// carry sense), so only same-shape pairs are taken: same operation, same length, the same
// operand kinds with only immediates differing, no control flow.

// CheckGatedPair reports why orig and repl cannot be lifted as a gated pair, nil if they can.
func CheckGatedPair(orig, repl x86asm.Inst) error {
	if orig.Op != repl.Op {
		return fmt.Errorf("operations differ (%v, %v)", orig.Op, repl.Op)
	}
	if orig.Len != repl.Len {
		return fmt.Errorf("lengths differ (%d, %d)", orig.Len, repl.Len)
	}
	switch orig.Op {
	case x86asm.CALL, x86asm.JMP, x86asm.RET, x86asm.LCALL, x86asm.LJMP, x86asm.LRET, x86asm.IRET,
		x86asm.IRETD, x86asm.IRETQ, x86asm.SYSCALL, x86asm.LOOP, x86asm.LOOPE, x86asm.LOOPNE,
		x86asm.JA, x86asm.JAE, x86asm.JB, x86asm.JBE, x86asm.JCXZ, x86asm.JE, x86asm.JECXZ, x86asm.JG,
		x86asm.JGE, x86asm.JL, x86asm.JLE, x86asm.JNE, x86asm.JNO, x86asm.JNP, x86asm.JNS, x86asm.JO,
		x86asm.JP, x86asm.JRCXZ, x86asm.JS:
		return fmt.Errorf("%v is control flow", orig.Op)
	}
	if orig.Prefix != repl.Prefix || orig.DataSize != repl.DataSize || orig.AddrSize != repl.AddrSize {
		return fmt.Errorf("prefixes or operand sizes differ")
	}
	for i := range orig.Args {
		a, b := orig.Args[i], repl.Args[i]
		if a == nil && b == nil {
			continue
		}
		_, ai := a.(x86asm.Imm)
		_, bi := b.(x86asm.Imm)
		if ai && bi {
			continue
		}
		if _, rel := a.(x86asm.Rel); rel {
			return fmt.Errorf("argument %d is relative", i)
		}
		if a != b {
			return fmt.Errorf("argument %d differs (%v, %v); only immediates may", i, a, b)
		}
	}
	return nil
}

// LiftGatedToBuf lifts inst (the original) and repl (the replacement encoding of the same
// instruction) behind the host word gateSym (an assembly symbol: non-zero selects repl). The
// liveness bits of inst apply to both.
func (l *Arm64Lifter) LiftGatedToBuf(inst disasm.Instruction, repl x86asm.Inst, gateSym string, nextPC uint64,
	fn *disasm.Function, dst []string) ([]string, error) {
	if err := CheckGatedPair(inst.Inst, repl); err != nil {
		return dst, fmt.Errorf("gated 0x%x: %w", inst.Address, err)
	}
	id := strconv.FormatUint(l.labelCounter, 10)
	l.labelCounter++
	on := fmt.Sprintf("L_gate_0x%x_%s_on", inst.Address, id)
	end := fmt.Sprintf("L_gate_0x%x_%s_end", inst.Address, id)
	before := l.cpol
	dst = append(dst,
		fmt.Sprintf("    // 0x%x: gated by %s", inst.Address, gateSym),
		"    adrp x16, "+gateSym+"@PAGE",
		"    ldr w16, [x16, "+gateSym+"@PAGEOFF]",
		"    cbnz w16, "+on)
	dst, err := l.LiftInstructionToBuf(inst, nextPC, fn, dst)
	if err != nil {
		return dst, err
	}
	after := l.cpol
	dst = append(dst, "    b "+end, on+":")
	l.cpol = before
	alt := inst
	alt.Inst = repl
	dst, err = l.LiftInstructionToBuf(alt, nextPC, fn, dst)
	if err != nil {
		return dst, err
	}
	if l.cpol != after {
		return dst, fmt.Errorf("gated 0x%x: the variants leave different carry senses", inst.Address)
	}
	return append(dst, end+":"), nil
}
