package prof

import (
	"bufio"
	"fmt"
	"io"
	"strconv"
	"strings"
)

// Insn is one executed instruction from the trace. Cycles is MAME's
// totalcycles BEFORE the instruction; registers are the state before it.
type Insn struct {
	Cycles uint64
	Op     byte
	A, X   byte
	Y      byte
	SP     uint16 // $0100 | S
	P      byte
	PC     uint16
	Disasm string
	// Operand is the word after the opcode and Ptr the word at the zero-page
	// address in the operand's low byte (both from the debugger, before the
	// instruction). Valid when HasOperand (9-field traces).
	Operand, Ptr uint16
	HasOperand   bool
}

// Event is a watchpoint hit (memory access) in trace order.
type Event struct {
	Cycles uint64
	Write  bool
	Addr   uint16
	Data   byte
}

// Record is an instruction, an event, or a soft-switch snapshot ("@S ...").
type Record struct {
	Insn     *Insn
	Event    *Event
	Snapshot string
	// Interrupt: MAME's "(interrupted at XXXX, IRQ n)" marker. The
	// preceding instruction line was fetched but NOT executed; its cycle
	// delta is the interrupt entry sequence.
	Interrupt bool
}

// Reader streams a trace written by emulator/mame/harness.lua (A2_PROFILE).
type Reader struct {
	sc   *bufio.Scanner
	line int
}

func NewReader(r io.Reader) *Reader {
	sc := bufio.NewScanner(r)
	sc.Buffer(make([]byte, 64*1024), 1<<20)
	return &Reader{sc: sc}
}

// Next returns the next record, io.EOF at the end.
func (r *Reader) Next() (Record, error) {
	for r.sc.Scan() {
		r.line++
		l := r.sc.Text()
		if l == "" {
			continue
		}
		if t := strings.TrimSpace(l); strings.HasPrefix(t, "(interrupted at ") {
			return Record{Interrupt: true}, nil
		}
		if strings.HasPrefix(l, "@S") {
			return Record{Snapshot: l}, nil
		}
		if l[0] == '@' {
			e, err := parseEvent(l)
			if err != nil {
				return Record{}, fmt.Errorf("trace line %d: %w", r.line, err)
			}
			return Record{Event: e}, nil
		}
		in, err := parseInsn(l)
		if err != nil {
			return Record{}, fmt.Errorf("trace line %d: %w", r.line, err)
		}
		return Record{Insn: in}, nil
	}
	if err := r.sc.Err(); err != nil {
		return Record{}, err
	}
	return Record{}, io.EOF
}

func parseEvent(l string) (*Event, error) {
	f := strings.Fields(l)
	if len(f) != 4 || (f[0] != "@R" && f[0] != "@W") {
		return nil, fmt.Errorf("bad event %q", l)
	}
	c, e1 := strconv.ParseUint(f[1], 10, 64)
	a, e2 := strconv.ParseUint(f[2], 16, 16)
	d, e3 := strconv.ParseUint(f[3], 16, 8)
	if e1 != nil || e2 != nil || e3 != nil {
		return nil, fmt.Errorf("bad event %q", l)
	}
	return &Event{Cycles: c, Write: f[0] == "@W", Addr: uint16(a), Data: byte(d)}, nil
}

func parseInsn(l string) (*Insn, error) {
	sp := strings.IndexByte(l, ' ')
	if sp < 0 {
		return nil, fmt.Errorf("bad line %q", l)
	}
	f := strings.Split(l[:sp], "|")
	rest := l[sp+1:]
	colon := strings.Index(rest, ": ")
	if (len(f) != 7 && len(f) != 9) || colon < 0 {
		return nil, fmt.Errorf("bad instruction line %q (is A2_PROFILE's tracelog format current?)", l)
	}
	var v [9]uint64
	var err error
	if v[0], err = strconv.ParseUint(f[0], 10, 64); err != nil {
		return nil, err
	}
	for i := 1; i < len(f); i++ {
		if v[i], err = strconv.ParseUint(f[i], 16, 32); err != nil {
			return nil, fmt.Errorf("field %d of %q: %w", i, l, err)
		}
	}
	pc, err := strconv.ParseUint(rest[:colon], 16, 16)
	if err != nil {
		return nil, fmt.Errorf("pc in %q: %w", l, err)
	}
	return &Insn{Cycles: v[0], Op: byte(v[1]), A: byte(v[2]), X: byte(v[3]), Y: byte(v[4]),
		SP: uint16(v[5]), P: byte(v[6]), PC: uint16(pc), Disasm: rest[colon+2:],
		Operand: uint16(v[7]), Ptr: uint16(v[8]), HasOperand: len(f) == 9}, nil
}
