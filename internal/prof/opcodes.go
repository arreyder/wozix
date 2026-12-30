// Package prof turns MAME debugger traces of an Apple IIe into profiles:
// per-instruction cycles (MAME's own counter), call stacks, symbols,
// bank context, memory statistics, coverage, pprof export.
package prof

// Mode is a 65C02 addressing mode.
type Mode uint8

const (
	Imp Mode = iota
	Acc
	Imm
	Zp
	Zpx
	Zpy
	Abs
	Absx
	Absy
	Ind     // JMP (abs)
	Indx    // (zp,X)
	Indy    // (zp),Y
	Zpi     // (zp)
	Rel     // branches
	AbsxInd // JMP (abs,X)
	ZpRel   // BBR/BBS zp,rel
)

var modeLen = [...]uint8{Imp: 1, Acc: 1, Imm: 2, Zp: 2, Zpx: 2, Zpy: 2, Abs: 3, Absx: 3, Absy: 3,
	Ind: 3, Indx: 2, Indy: 2, Zpi: 2, Rel: 2, AbsxInd: 3, ZpRel: 3}

// Flow classifies control transfer.
type Flow uint8

const (
	FlowNone   Flow = iota
	FlowBranch      // conditional: target or fall-through
	FlowJump        // JMP abs / (abs) / (abs,X), BRA
	FlowCall        // JSR
	FlowReturn      // RTS
	FlowRTI         // RTI
	FlowBRK         // BRK (software interrupt)
	FlowStop        // STP / WAI
)

// Op describes one opcode as implemented by MAME's W65C02 (the enhanced
// IIe's 65C02 superset; NCR/GTE parts lack the Rockwell/WDC extras).
type Op struct {
	Mnem  string
	Mode  Mode
	Len   uint8
	Flow  Flow
	Stack int8 // change of S for non-flow ops (PHA -1, PLA +1, ...); flows handled separately
	TXS   bool // S := X
}

// Ops is the opcode table.
var Ops [256]Op

func init() {
	type e struct {
		m    string
		mode Mode
	}
	rows := [16][16]e{
		{{"brk", Imp}, {"ora", Indx}, {"nop", Imm}, {"nop", Imp}, {"tsb", Zp}, {"ora", Zp}, {"asl", Zp}, {"rmb0", Zp}, {"php", Imp}, {"ora", Imm}, {"asl", Acc}, {"nop", Imp}, {"tsb", Abs}, {"ora", Abs}, {"asl", Abs}, {"bbr0", ZpRel}},
		{{"bpl", Rel}, {"ora", Indy}, {"ora", Zpi}, {"nop", Imp}, {"trb", Zp}, {"ora", Zpx}, {"asl", Zpx}, {"rmb1", Zp}, {"clc", Imp}, {"ora", Absy}, {"inc", Acc}, {"nop", Imp}, {"trb", Abs}, {"ora", Absx}, {"asl", Absx}, {"bbr1", ZpRel}},
		{{"jsr", Abs}, {"and", Indx}, {"nop", Imm}, {"nop", Imp}, {"bit", Zp}, {"and", Zp}, {"rol", Zp}, {"rmb2", Zp}, {"plp", Imp}, {"and", Imm}, {"rol", Acc}, {"nop", Imp}, {"bit", Abs}, {"and", Abs}, {"rol", Abs}, {"bbr2", ZpRel}},
		{{"bmi", Rel}, {"and", Indy}, {"and", Zpi}, {"nop", Imp}, {"bit", Zpx}, {"and", Zpx}, {"rol", Zpx}, {"rmb3", Zp}, {"sec", Imp}, {"and", Absy}, {"dec", Acc}, {"nop", Imp}, {"bit", Absx}, {"and", Absx}, {"rol", Absx}, {"bbr3", ZpRel}},
		{{"rti", Imp}, {"eor", Indx}, {"nop", Imm}, {"nop", Imp}, {"nop", Zp}, {"eor", Zp}, {"lsr", Zp}, {"rmb4", Zp}, {"pha", Imp}, {"eor", Imm}, {"lsr", Acc}, {"nop", Imp}, {"jmp", Abs}, {"eor", Abs}, {"lsr", Abs}, {"bbr4", ZpRel}},
		{{"bvc", Rel}, {"eor", Indy}, {"eor", Zpi}, {"nop", Imp}, {"nop", Zpx}, {"eor", Zpx}, {"lsr", Zpx}, {"rmb5", Zp}, {"cli", Imp}, {"eor", Absy}, {"phy", Imp}, {"nop", Imp}, {"nop", Abs}, {"eor", Absx}, {"lsr", Absx}, {"bbr5", ZpRel}},
		{{"rts", Imp}, {"adc", Indx}, {"nop", Imm}, {"nop", Imp}, {"stz", Zp}, {"adc", Zp}, {"ror", Zp}, {"rmb6", Zp}, {"pla", Imp}, {"adc", Imm}, {"ror", Acc}, {"nop", Imp}, {"jmp", Ind}, {"adc", Abs}, {"ror", Abs}, {"bbr6", ZpRel}},
		{{"bvs", Rel}, {"adc", Indy}, {"adc", Zpi}, {"nop", Imp}, {"stz", Zpx}, {"adc", Zpx}, {"ror", Zpx}, {"rmb7", Zp}, {"sei", Imp}, {"adc", Absy}, {"ply", Imp}, {"nop", Imp}, {"jmp", AbsxInd}, {"adc", Absx}, {"ror", Absx}, {"bbr7", ZpRel}},
		{{"bra", Rel}, {"sta", Indx}, {"nop", Imm}, {"nop", Imp}, {"sty", Zp}, {"sta", Zp}, {"stx", Zp}, {"smb0", Zp}, {"dey", Imp}, {"bit", Imm}, {"txa", Imp}, {"nop", Imp}, {"sty", Abs}, {"sta", Abs}, {"stx", Abs}, {"bbs0", ZpRel}},
		{{"bcc", Rel}, {"sta", Indy}, {"sta", Zpi}, {"nop", Imp}, {"sty", Zpx}, {"sta", Zpx}, {"stx", Zpy}, {"smb1", Zp}, {"tya", Imp}, {"sta", Absy}, {"txs", Imp}, {"nop", Imp}, {"stz", Abs}, {"sta", Absx}, {"stz", Absx}, {"bbs1", ZpRel}},
		{{"ldy", Imm}, {"lda", Indx}, {"ldx", Imm}, {"nop", Imp}, {"ldy", Zp}, {"lda", Zp}, {"ldx", Zp}, {"smb2", Zp}, {"tay", Imp}, {"lda", Imm}, {"tax", Imp}, {"nop", Imp}, {"ldy", Abs}, {"lda", Abs}, {"ldx", Abs}, {"bbs2", ZpRel}},
		{{"bcs", Rel}, {"lda", Indy}, {"lda", Zpi}, {"nop", Imp}, {"ldy", Zpx}, {"lda", Zpx}, {"ldx", Zpy}, {"smb3", Zp}, {"clv", Imp}, {"lda", Absy}, {"tsx", Imp}, {"nop", Imp}, {"ldy", Absx}, {"lda", Absx}, {"ldx", Absy}, {"bbs3", ZpRel}},
		{{"cpy", Imm}, {"cmp", Indx}, {"nop", Imm}, {"nop", Imp}, {"cpy", Zp}, {"cmp", Zp}, {"dec", Zp}, {"smb4", Zp}, {"iny", Imp}, {"cmp", Imm}, {"dex", Imp}, {"wai", Imp}, {"cpy", Abs}, {"cmp", Abs}, {"dec", Abs}, {"bbs4", ZpRel}},
		{{"bne", Rel}, {"cmp", Indy}, {"cmp", Zpi}, {"nop", Imp}, {"nop", Zpx}, {"cmp", Zpx}, {"dec", Zpx}, {"smb5", Zp}, {"cld", Imp}, {"cmp", Absy}, {"phx", Imp}, {"stp", Imp}, {"nop", Abs}, {"cmp", Absx}, {"dec", Absx}, {"bbs5", ZpRel}},
		{{"cpx", Imm}, {"sbc", Indx}, {"nop", Imm}, {"nop", Imp}, {"cpx", Zp}, {"sbc", Zp}, {"inc", Zp}, {"smb6", Zp}, {"inx", Imp}, {"sbc", Imm}, {"nop", Imp}, {"nop", Imp}, {"cpx", Abs}, {"sbc", Abs}, {"inc", Abs}, {"bbs6", ZpRel}},
		{{"beq", Rel}, {"sbc", Indy}, {"sbc", Zpi}, {"nop", Imp}, {"nop", Zpx}, {"sbc", Zpx}, {"inc", Zpx}, {"smb7", Zp}, {"sed", Imp}, {"sbc", Absy}, {"plx", Imp}, {"nop", Imp}, {"nop", Abs}, {"sbc", Absx}, {"inc", Absx}, {"bbs7", ZpRel}},
	}
	for hi := 0; hi < 16; hi++ {
		for lo := 0; lo < 16; lo++ {
			r := rows[hi][lo]
			op := Op{Mnem: r.m, Mode: r.mode, Len: modeLen[r.mode]}
			switch {
			case r.mode == Rel && r.m == "bra":
				op.Flow = FlowJump
			case r.mode == Rel || r.mode == ZpRel:
				op.Flow = FlowBranch
			}
			switch r.m {
			case "jsr":
				op.Flow = FlowCall
			case "rts":
				op.Flow = FlowReturn
			case "rti":
				op.Flow = FlowRTI
			case "brk":
				op.Flow = FlowBRK
				op.Len = 2 // BRK skips a signature byte
			case "jmp":
				op.Flow = FlowJump
			case "stp", "wai":
				op.Flow = FlowStop
			case "pha", "php", "phx", "phy":
				op.Stack = -1
			case "pla", "plp", "plx", "ply":
				op.Stack = 1
			case "txs":
				op.TXS = true
			}
			Ops[hi<<4|lo] = op
		}
	}
}
