package prof

import (
	"fmt"
	"sort"
)

// Expected returns the W65C02S datasheet cycle count for an executed
// instruction (WDC W65C02S data sheet, table 5-7 notes: +1 page crossing
// on indexed reads, +1 taken branch, +1 branch to another page, +1 decimal
// ADC/SBC). takenTo is the next executed PC. ok=false where the model does
// not claim to know (BBR/BBS, WAI/STP, operand unknown).
func Expected(in *Insn, nextPC uint16) (cyc int, ok bool) {
	op := Ops[in.Op]
	if !in.HasOperand && (op.Mode == Absx || op.Mode == Absy || op.Mode == Indy || op.Mode == Rel) {
		return 0, false
	}
	m := op.Mnem
	store := m == "sta" || m == "stx" || m == "sty" || m == "stz"
	rmw := map[string]bool{"asl": true, "lsr": true, "rol": true, "ror": true, "inc": true, "dec": true, "tsb": true, "trb": true}[m]
	shift := m == "asl" || m == "lsr" || m == "rol" || m == "ror"
	lo := func(a uint16, i byte) bool { return uint16(a&0xFF)+uint16(i) > 0xFF }
	dec := 0
	if (m == "adc" || m == "sbc") && in.P&0x08 != 0 {
		dec = 1
	}
	switch op.Mode {
	case Imp:
		switch m {
		case "pha", "php", "phx", "phy":
			return 3, true
		case "pla", "plp", "plx", "ply":
			return 4, true
		case "rts", "rti":
			return 6, true
		case "brk":
			return 7, true
		case "wai", "stp":
			return 0, false
		case "nop":
			if in.Op != 0xEA { // 65C02 one-byte reserved opcodes: 1 cycle
				return 1, true
			}
		}
		return 2, true
	case Acc:
		return 2, true
	case Imm:
		return 2 + dec, true
	case Zp:
		switch {
		case rmw, m[:3] == "rmb", m[:3] == "smb":
			return 5, true
		}
		return 3 + dec, true
	case Zpx, Zpy:
		if rmw {
			return 6, true
		}
		return 4 + dec, true
	case Abs:
		switch {
		case m == "jmp":
			return 3, true
		case m == "jsr":
			return 6, true
		case rmw:
			return 6, true
		case in.Op == 0x5C: // reserved 3-byte NOP
			return 8, true
		}
		return 4 + dec, true
	case Absx, Absy:
		idx := in.X
		if op.Mode == Absy {
			idx = in.Y
		}
		cross := lo(in.Operand, idx)
		switch {
		case store:
			return 5, true
		case m == "inc" || m == "dec":
			return 7, true
		case shift:
			if cross {
				return 7, true
			}
			return 6, true
		case in.Op == 0xDC || in.Op == 0xFC: // reserved abs NOPs
			return 4, true
		}
		if cross {
			return 5 + dec, true
		}
		return 4 + dec, true
	case Ind, AbsxInd:
		return 6, true
	case Indx:
		return 6 + dec, true
	case Indy:
		if store {
			return 6, true
		}
		if lo(in.Ptr, in.Y) {
			return 6 + dec, true
		}
		return 5 + dec, true
	case Zpi:
		return 5 + dec, true
	case Rel:
		after := in.PC + 2
		target := uint16(int32(after) + int32(int8(in.Operand&0xFF)))
		switch {
		case target == after && op.Flow == FlowBranch:
			return 0, false // offset 0: taken and not taken look alike
		case nextPC == after && op.Flow == FlowBranch:
			return 2, true
		case nextPC != target:
			return 0, false
		case after&0xFF00 != target&0xFF00:
			return 4, true
		}
		return 3, true
	}
	return 0, false
}

// TimingDiff is one (opcode, case) where MAME differs from the datasheet model.
type TimingDiff struct {
	Op       string `json:"op"`
	Disasm   string `json:"example"`
	PC       string `json:"example_pc"`
	Expected int    `json:"datasheet"`
	Observed uint64 `json:"mame"`
	Count    uint64 `json:"count"`
}

type timingKey struct {
	op       byte
	exp      int
	observed uint64
}

type timingAudit struct {
	checked, unknown uint64
	diffs            map[timingKey]*TimingDiff
}

func (a *timingAudit) add(in *Insn, nextPC uint16, cyc uint64) {
	exp, ok := Expected(in, nextPC)
	if !ok {
		a.unknown++
		return
	}
	a.checked++
	if uint64(exp) == cyc {
		return
	}
	k := timingKey{in.Op, exp, cyc}
	d := a.diffs[k]
	if d == nil {
		d = &TimingDiff{Op: fmt.Sprintf("%02X %s", in.Op, Ops[in.Op].Mnem), Disasm: in.Disasm,
			PC: fmt.Sprintf("$%04X", in.PC), Expected: exp, Observed: cyc}
		a.diffs[k] = d
	}
	d.Count++
}

// TimingAudit summarizes the comparison with the datasheet model.
type TimingAudit struct {
	Checked uint64       `json:"checked"`
	Unknown uint64       `json:"not_modelled"`
	Diffs   []TimingDiff `json:"differences"`
}

func (a *timingAudit) result() *TimingAudit {
	out := &TimingAudit{Checked: a.checked, Unknown: a.unknown}
	for _, d := range a.diffs {
		out.Diffs = append(out.Diffs, *d)
	}
	sort.Slice(out.Diffs, func(i, j int) bool { return out.Diffs[i].Count > out.Diffs[j].Count })
	return out
}
