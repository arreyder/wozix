package prof

import (
	"bytes"
	"os"
	"strings"
	"testing"

	"github.com/google/pprof/profile"
)

// testdata/proftest.trace is a MAME 0.285 capture of apps/proftest
// (A2_PROFILE_START=mark, A2_PROFILE_STOP=mark:2). Expected values are
// the analytic W65C02 counts documented in apps/proftest/cycles.s.
func loadProftest(t *testing.T) *Result {
	t.Helper()
	st := NewSymtab()
	if _, err := st.Load("main", "testdata/proftest.dbg"); err != nil {
		t.Fatal(err)
	}
	f, err := os.Open("testdata/proftest.trace")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	r, err := Run(f, Options{Syms: st})
	if err != nil {
		t.Fatal(err)
	}
	return r
}

func TestAnalyticCycles(t *testing.T) {
	r := loadProftest(t)
	fs := map[string]FuncStat{}
	for _, f := range r.Functions() {
		fs[f.Name] = f
	}
	cases := []struct {
		name      string
		flat, cum uint64
		calls     uint64
		why       string
	}{
		{"t_loop", 57, 57, 1, "taken/not-taken branches"},
		{"t_absx", 19, 19, 1, "abs,X page-cross +1"},
		// Datasheet: ASL abs,X is 6 (+1 on page cross) on the 65C02, so 30.
		// MAME 0.285's W65C02 charges 7 without a crossing (see
		// docs/architecture/emulator-fidelity.md); the profiler reports
		// what MAME executed.
		{"t_rmw", 31, 31, 1, "65C02 RMW abs,X (MAME timing)"},
		{"t_dec", 17, 17, 1, "decimal-mode ADC +1"},
		// datasheet 26; MAME charges LSR/ROL/ROR abs,X 7 without a crossing
		{"t_shift", 29, 29, 1, "shift/rotate abs,X (MAME timing)"},
		{"t_brx", 12, 12, 1, "taken branch crossing a page +2"},
		{"t_zpy", 14, 14, 1, "(zp),Y page-cross +1"},
		{"t_outer", 12, 20, 1, "exclusive vs inclusive"},
		{"t_leaf", 8, 8, 1, "leaf"},
		{"handler", 16, 16, 0, "user IRQ handler (entered via ROM, not JSR)"},
		{"aux.b03:$0600", 8, 8, 1, "code executed from RAMWorks bank 3 (80STORE+PAGE2)"},
	}
	for _, c := range cases {
		f, ok := fs[c.name]
		if !ok {
			t.Errorf("%s: missing", c.name)
			continue
		}
		if f.Flat != c.flat || f.Cum != c.cum || f.Calls != c.calls {
			t.Errorf("%s (%s): flat %d cum %d calls %d, want %d %d %d", c.name, c.why, f.Flat, f.Cum, f.Calls, c.flat, c.cum, c.calls)
		}
	}
	if len(r.BankSwitches) != 2 || r.BankSwitches[0].To != 3 || r.BankSwitches[1].To != 0 {
		t.Errorf("bank switches %+v", r.BankSwitches)
	}
	if ls := r.Locs[Loc{"aux.b03", 0x0600}]; ls == nil || ls.Class != "app" {
		t.Errorf("aux code loc %+v", ls)
	}
	if r.IRQs != 1 || r.IRQEntryCycles != 7 {
		t.Errorf("interrupts %d entry %d, want 1 and 7", r.IRQs, r.IRQEntryCycles)
	}
	// the IIe ROM IRQ path: the user handler's RTI returns into the ROM,
	// the ROM's RTS at $C4C0 jumps (pushed address) to its $01F1 stack
	// trampoline, and only the trampoline's RTI closes the frame
	if r.UnmatchedReturns != 0 || r.StackJumps != 2 {
		t.Errorf("returns above window %d, stack jumps %d; want 0, 2", r.UnmatchedReturns, r.StackJumps)
	}
	// the window is fully attributed: cycles = last - first
	if r.Cycles != r.LastCycle-r.FirstCycle {
		t.Errorf("cycles %d != window %d", r.Cycles, r.LastCycle-r.FirstCycle)
	}
	var classSum uint64
	for _, c := range r.ByClass {
		classSum += c.Cycles
	}
	if classSum != r.Cycles {
		t.Errorf("class sum %d != %d", classSum, r.Cycles)
	}
	// the handler runs under the interrupt frame, so its class is irq
	h, _ := r.Syms.Lookup("main", 0x2000)
	for _, s := range r.Syms.Funcs("main") {
		if s.Name == "handler" {
			h = s
		}
	}
	if ls := r.Locs[Loc{"main", h.Addr}]; h.Name != "handler" || ls == nil || ls.Class != "irq" {
		t.Errorf("handler not classed irq: %+v %+v", h, ls)
	}
	// t_irq inclusive covers the interrupt it waited for
	if fs["t_irq"].Cum < fs["t_irq"].Flat+fs["handler"].Flat+7 {
		t.Errorf("t_irq cum %d does not include the interrupt", fs["t_irq"].Cum)
	}
}

func TestStackDepth(t *testing.T) {
	r := loadProftest(t)
	fs := map[string]FuncStat{}
	for _, f := range r.Functions() {
		fs[f.Name] = f
	}
	if fs["t_outer"].MaxStack != 4 || fs["t_leaf"].MaxStack != 2 {
		t.Errorf("stack: t_outer %d t_leaf %d, want 4 and 2", fs["t_outer"].MaxStack, fs["t_leaf"].MaxStack)
	}
}

func TestInterruptMaskAccounting(t *testing.T) {
	trace := `100|78|0|0|0|FF|20 2000: SEI
102|EA|0|0|0|FF|24 2001: NOP
104|EA|0|0|0|FF|24 2002: NOP
106|58|0|0|0|FF|24 2003: CLI
108|EA|0|0|0|FF|20 2004: NOP
110|78|0|0|0|FF|20 2005: SEI
112|EA|0|0|0|FF|24 2006: NOP
114|EA|0|0|0|FF|24 2007: NOP
`
	r, err := Run(strings.NewReader(trace), Options{})
	if err != nil {
		t.Fatal(err)
	}
	if r.IRQMaskedCycles != 8 || r.MaxIRQMaskedCycles != 6 {
		t.Fatalf("masked cycles %d, max run %d, want 8 and 6", r.IRQMaskedCycles, r.MaxIRQMaskedCycles)
	}
}

func TestPprofRoundTrip(t *testing.T) {
	r := loadProftest(t)
	var b bytes.Buffer
	if err := r.WritePprof(&b); err != nil {
		t.Fatal(err)
	}
	p, err := profile.Parse(&b)
	if err != nil {
		t.Fatal(err)
	}
	var total int64
	var sawNested bool
	for _, s := range p.Sample {
		total += s.Value[0]
		if len(s.Location) == 3 && s.Location[0].Line[0].Function.Name == "t_leaf" &&
			s.Location[1].Line[0].Function.Name == "t_outer" && s.Location[2].Line[0].Function.Name == "main" {
			sawNested = true
		}
	}
	if uint64(total) != r.Cycles {
		t.Errorf("pprof total %d != %d", total, r.Cycles)
	}
	if !sawNested {
		t.Error("no t_leaf <- t_outer <- main stack in pprof")
	}
}

func TestCoverageAndAnnotate(t *testing.T) {
	r := loadProftest(t)
	data, err := os.ReadFile("testdata/proftest.sys")
	if err != nil {
		t.Fatal(err)
	}
	cov := map[string]FuncCoverage{}
	for _, c := range r.Coverage(&Image{Base: 0x2000, Data: data}) {
		cov[c.Name] = c
	}
	// t_brx skips 4 NOPs: 3 of 7 instructions run
	if c := cov["t_brx"]; c.Insns != 7 || c.Executed != 3 {
		t.Errorf("t_brx coverage %+v", c)
	}
	if c := cov["t_loop"]; c.Percent != 100 {
		t.Errorf("t_loop coverage %+v", c)
	}
	var b strings.Builder
	r.Annotate(&b, 100)
	if !strings.Contains(b.String(), "asl $2401, x") {
		t.Error("annotation lacks disassembly")
	}
}

func TestParse(t *testing.T) {
	in := "@S lcram=1 rwbank=3\n10|20|1|2|3|1FF|30 2000: jsr $2100\n@W 13 C073 5\n\n   (interrupted at 2100, IRQ 0)\n\n"
	rd := NewReader(strings.NewReader(in))
	var kinds []string
	for {
		rec, err := rd.Next()
		if err != nil {
			break
		}
		switch {
		case rec.Snapshot != "":
			kinds = append(kinds, "S")
		case rec.Interrupt:
			kinds = append(kinds, "I")
		case rec.Event != nil:
			if !rec.Event.Write || rec.Event.Addr != 0xC073 || rec.Event.Data != 5 {
				t.Errorf("event %+v", rec.Event)
			}
			kinds = append(kinds, "E")
		case rec.Insn != nil:
			in := rec.Insn
			if in.Cycles != 10 || in.Op != 0x20 || in.SP != 0x1FF || in.PC != 0x2000 || in.Disasm != "jsr $2100" {
				t.Errorf("insn %+v", in)
			}
			kinds = append(kinds, "N")
		}
	}
	if got := strings.Join(kinds, ""); got != "SNEI" {
		t.Errorf("kinds %q", got)
	}
	if _, err := NewReader(strings.NewReader("garbage line\n")).Next(); err == nil {
		t.Error("malformed line accepted")
	}
}

func TestMemState(t *testing.T) {
	m := PowerOn()
	if m.Context(0xD000) != "rom" {
		t.Fatal(m.Context(0xD000))
	}
	// LC: two reads of $C08B -> bank 1 RAM read, write enabled
	m.Apply(&Event{Addr: 0xC08B})
	m.Apply(&Event{Addr: 0xC08B})
	if !m.LCRam || m.LCBank2 || !m.LCWrite || m.Context(0xD123) != "lc.b1.main" || m.Context(0xE000) != "lc.main" {
		t.Errorf("LC: %+v %s", m, m.Context(0xD123))
	}
	if !m.Apply(&Event{Write: true, Addr: 0xC073, Data: 3}) {
		t.Error("bank switch not reported")
	}
	m.Apply(&Event{Write: true, Addr: 0xC003}) // RAMRD on
	if m.Context(0x4000) != "aux.b03" {
		t.Error(m.Context(0x4000))
	}
	m.Apply(&Event{Write: true, Addr: 0xC001}) // 80STORE
	m.Apply(&Event{Addr: 0xC054})              // PAGE1
	if m.Context(0x0400) != "main" || m.Context(0x2000) != "aux.b03" {
		t.Error("80STORE text page", m.Context(0x0400), m.Context(0x2000))
	}
	m.Apply(&Event{Addr: 0xC057}) // HIRES
	if m.Context(0x2000) != "main" {
		t.Error("80STORE+HIRES", m.Context(0x2000))
	}
	m.Apply(&Event{Write: true, Addr: 0xC007}) // INTCXROM
	if m.Context(0xC600) != "intcx" {
		t.Error(m.Context(0xC600))
	}
	m.Apply(&Event{Write: true, Addr: 0xC006})
	if m.Context(0xC600) != "slot6" || m.Context(0xC900) != "c8.slot6" {
		t.Error(m.Context(0xC600), m.Context(0xC900))
	}
}

// The datasheet model must agree with MAME on everything in the capture
// except the known shift/rotate abs,X deviation (one each of ASL/LSR/ROL/ROR).
func TestTimingAudit(t *testing.T) {
	r := loadProftest(t)
	a := r.Timing
	if a.Checked == 0 || a.Unknown != 0 {
		t.Fatalf("audit checked %d, unknown %d", a.Checked, a.Unknown)
	}
	got := map[string]bool{}
	for _, d := range a.Diffs {
		if d.Expected != 6 || d.Observed != 7 || d.Count != 1 {
			t.Errorf("unexpected difference %+v", d)
		}
		got[d.Op] = true
	}
	for _, op := range []string{"1E asl", "5E lsr", "3E rol", "7E ror"} {
		if !got[op] {
			t.Errorf("missing known deviation %s (have %v)", op, got)
		}
	}
	if len(a.Diffs) != 4 {
		t.Errorf("%d differences, want 4", len(a.Diffs))
	}
}

func TestExpectedModel(t *testing.T) {
	cases := []struct {
		in   Insn
		next uint16
		want int
	}{
		{Insn{Op: 0xBD, X: 0x10, Operand: 0x21F8, HasOperand: true}, 0, 5},       // lda abs,X cross
		{Insn{Op: 0xBD, X: 0x01, Operand: 0x2300, HasOperand: true}, 0, 4},       // no cross
		{Insn{Op: 0x9D, X: 0x10, Operand: 0x21F8, HasOperand: true}, 0, 5},       // sta abs,X always 5
		{Insn{Op: 0xB1, Y: 0xFF, Ptr: 0x2380, HasOperand: true}, 0, 6},           // lda (zp),Y cross
		{Insn{Op: 0x91, Y: 0xFF, Ptr: 0x2380, HasOperand: true}, 0, 6},           // sta (zp),Y always 6
		{Insn{Op: 0x69, P: 0x08}, 0, 3},                                          // decimal adc #
		{Insn{Op: 0xF0, PC: 0x22FC, Operand: 0x04, HasOperand: true}, 0x2302, 4}, // beq taken, crosses
		{Insn{Op: 0xF0, PC: 0x22FC, Operand: 0x04, HasOperand: true}, 0x22FE, 2}, // not taken
		{Insn{Op: 0xD0, PC: 0x2105, Operand: 0xFD, HasOperand: true}, 0x2104, 3}, // bne back, same page
		{Insn{Op: 0xFE, X: 0, Operand: 0x2400, HasOperand: true}, 0, 7},          // inc abs,X always 7
		{Insn{Op: 0x1E, X: 0, Operand: 0x2400, HasOperand: true}, 0, 6},          // asl abs,X datasheet 6
		{Insn{Op: 0x1E, X: 0xFF, Operand: 0x2401, HasOperand: true}, 0, 7},       // crossing 7
		{Insn{Op: 0x03}, 0, 1}, // reserved 1-byte NOP
	}
	for _, c := range cases {
		got, ok := Expected(&c.in, c.next)
		if !ok || got != c.want {
			t.Errorf("%02X %s: got %d ok=%v, want %d", c.in.Op, Ops[c.in.Op].Mnem, got, ok, c.want)
		}
	}
}

func TestDisasm(t *testing.T) {
	cases := []struct {
		b    []byte
		pc   uint16
		want string
		n    int
	}{
		{[]byte{0x20, 0x58, 0xFC}, 0x2000, "jsr $FC58", 3},
		{[]byte{0xBD, 0x6E, 0x20}, 0, "lda $206E,x", 3},
		{[]byte{0xB1, 0x88}, 0, "lda ($88),y", 2},
		{[]byte{0xD0, 0xFB}, 0x2B96, "bne $2B93", 2},
		{[]byte{0x7C, 0x00, 0x30}, 0, "jmp ($3000,x)", 3},
		{[]byte{0x0A}, 0, "asl a", 1},
		{[]byte{0x00, 0x01}, 0, "brk", 1},
		{[]byte{0x20, 0x58}, 0, ".byte $20", 1},
	}
	for _, c := range cases {
		got, n := Disasm(c.b, c.pc)
		if got != c.want || n != c.n {
			t.Errorf("% X: %q/%d, want %q/%d", c.b, got, n, c.want, c.n)
		}
	}
}

// maux-style kernel round trip: the process (aux stack page, bank 4) calls
// a function; inside it the "kernel" flips ALTZP to main, runs on its own
// stack, flips back and only then restores S with TXS. The stale S between
// the flip and the TXS must not unwind the process's frame.
func TestStackPagesAndStaleS(t *testing.T) {
	tr := `@S lcbank2=0 lcram=1 ramrd=1 ramwrt=1 intcx=0 altzp=1 slotc3=0 store80=0 page2=0 hires=0 rwbank=4
100|20|0|0|0|1F0|30 0800: jsr $0900
106|8D|0|0|0|1EE|30 0900: sta $c008
@W 108 C008 0
110|A2|0|0|0|1EE|30 0903: ldx #$ff
112|9A|0|FF|0|1EE|30 0905: txs
114|48|0|FF|0|1FF|30 0906: pha
117|68|0|FF|0|1FE|30 0907: pla
121|8D|0|FF|0|1FF|30 0908: sta $c009
@W 123 C009 0
125|A2|0|FF|0|1FF|30 090B: ldx #$ee
127|9A|0|EE|0|1FF|30 090D: txs
129|60|0|EE|0|1EE|30 090E: rts
135|EA|0|EE|0|1F0|30 0803: nop
137|EA|0|EE|0|1F0|30 0804: nop
`
	r, err := Run(strings.NewReader(tr), Options{})
	if err != nil {
		t.Fatal(err)
	}
	if r.UnmatchedReturns != 0 || r.StackJumps != 0 {
		t.Errorf("the RTS should close the process frame: above-window %d, stack jumps %d", r.UnmatchedReturns, r.StackJumps)
	}
	if r.StackSwitches != 2 {
		t.Errorf("stack page switches %d, want 2", r.StackSwitches)
	}
	if c := r.ByContext["aux.b04"]; c == nil || c.Insns == 0 {
		t.Errorf("by_context lacks aux.b04: %+v", r.ByContext)
	}
}
