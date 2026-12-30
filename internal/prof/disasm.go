package prof

import "fmt"

// Disasm formats the instruction at pc from b (b[0] is the opcode; b may
// be longer). It returns the text and the instruction length.
func Disasm(b []byte, pc uint16) (string, int) {
	if len(b) == 0 {
		return "", 0
	}
	op := Ops[b[0]]
	n := int(op.Len)
	if op.Flow == FlowBRK {
		n = 1 // show BRK alone; its signature byte is skipped by the CPU
	}
	if len(b) < n {
		return fmt.Sprintf(".byte $%02X", b[0]), 1
	}
	var w uint16
	if n == 3 {
		w = uint16(b[1]) | uint16(b[2])<<8
	}
	var arg string
	switch op.Mode {
	case Imp:
	case Acc:
		arg = "a"
	case Imm:
		arg = fmt.Sprintf("#$%02X", b[1])
	case Zp:
		arg = fmt.Sprintf("$%02X", b[1])
	case Zpx:
		arg = fmt.Sprintf("$%02X,x", b[1])
	case Zpy:
		arg = fmt.Sprintf("$%02X,y", b[1])
	case Abs:
		arg = fmt.Sprintf("$%04X", w)
	case Absx:
		arg = fmt.Sprintf("$%04X,x", w)
	case Absy:
		arg = fmt.Sprintf("$%04X,y", w)
	case Ind:
		arg = fmt.Sprintf("($%04X)", w)
	case AbsxInd:
		arg = fmt.Sprintf("($%04X,x)", w)
	case Indx:
		arg = fmt.Sprintf("($%02X,x)", b[1])
	case Indy:
		arg = fmt.Sprintf("($%02X),y", b[1])
	case Zpi:
		arg = fmt.Sprintf("($%02X)", b[1])
	case Rel:
		arg = fmt.Sprintf("$%04X", uint16(int32(pc)+2+int32(int8(b[1]))))
	case ZpRel:
		arg = fmt.Sprintf("$%02X,$%04X", b[1], uint16(int32(pc)+3+int32(int8(b[2]))))
	}
	if arg == "" {
		return op.Mnem, n
	}
	return op.Mnem + " " + arg, n
}
