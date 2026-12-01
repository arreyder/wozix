package prof

import (
	"fmt"
	"io"
	"regexp"
	"sort"
	"strings"
)

// Loc is an executed address in a memory context.
type Loc struct {
	Ctx string
	PC  uint16
}

func (l Loc) String() string { return fmt.Sprintf("%s:%04X", l.Ctx, l.PC) }

// Synthetic locations used in stacks.
var (
	LocIRQ      = Loc{Ctx: "[interrupt]"} // boundary between interrupted code and handler
	LocIRQEntry = Loc{Ctx: "[irq entry]"} // the 7 cycles of interrupt entry
)

// LocStat accumulates one location.
type LocStat struct {
	Count, Cycles  uint64
	MinCyc, MaxCyc uint64
	Op             byte
	Disasm         string
	Class          string
}

// StackStat accumulates one distinct call stack (leaf first).
type StackStat struct {
	Locs          []Loc
	Class         string
	Cycles, Insns uint64
}

// OpStat accumulates per opcode byte.
type OpStat struct {
	Count, Cycles  uint64
	MinCyc, MaxCyc uint64
}

// RW counts memory accesses at one address.
type RW struct{ Reads, Writes uint64 }

// BankSwitch is a RAMWorks bank register change.
type BankSwitch struct {
	Cycle uint64 `json:"cycle"`
	From  byte   `json:"from"`
	To    byte   `json:"to"`
}

// Counter is a cycles/instructions pair.
type Counter struct{ Cycles, Insns uint64 }

type frameKind uint8

const (
	kCall frameKind = iota
	kIRQ
	kBRK
)

type frame struct {
	kind     frameKind
	callSite Loc
	entry    *Loc
	retSP    uint16
	minSP    uint16
	key      string // stack key of this frame and its parents
	parent   *frame
}

// Result is a finished profile.
type Result struct {
	CPU                   string
	FirstCycle, LastCycle uint64
	Insns, Cycles         uint64
	Locs                  map[Loc]*LocStat
	Stacks                map[string]*StackStat
	Calls                 map[string]uint64 // by callee display name
	ByClass               map[string]*Counter
	Ops                   [256]*OpStat
	MinSP                 uint16
	MaxDepth              map[string]int // bytes of hardware stack, by function
	IRQs, BRKs            uint64
	IRQEntryCycles        uint64
	IRQMaskedCycles       uint64              // executed instructions beginning with I set
	MaxIRQMaskedCycles    uint64              // longest observed run of such instructions
	UnmatchedReturns      uint64              // RTS/RTI with no open frame (returned above the window)
	StackJumps            uint64              // RTS/RTI that closed no frame
	StackSwitches         uint64              // instructions that changed the stack page (ALTZP/bank)
	ByContext             map[string]*Counter // memory context -> cycles (per maux process: aux.bNN)
	Discontinuities       uint64
	BankSwitches          []BankSwitch
	Mem                   map[uint16]*RW
	Snapshot              bool
	Windows               []*Window
	Timing                *TimingAudit
	TailExcluded          bool
	Syms                  *Symtab
}

// Rule maps memory to an accounting class. First match wins.
type Rule struct {
	Class      string `json:"class"`
	Ctx        string `json:"ctx"`                  // context prefix ("main", "aux.b", "lc.", "rom", "slot", ...)
	Lo         uint16 `json:"lo"`                   // inclusive
	Hi         uint16 `json:"hi"`                   // inclusive (0 = $FFFF)
	Symbolized bool   `json:"symbolized,omitempty"` // only addresses covered by a loaded symbol
	Not        string `json:"not_ctx,omitempty"`    // exclude this context prefix
}

// DefaultRules: a ProDOS 8 application loaded from main RAM.
var DefaultRules = []Rule{
	{Class: "app", Ctx: "main", Symbolized: true},
	{Class: "kernel", Ctx: "main", Lo: 0xBF00, Hi: 0xBFFF},
	{Class: "kernel", Ctx: "lc."},
	{Class: "firmware", Ctx: "rom"},
	{Class: "firmware", Ctx: "intcx"},
	{Class: "peripheral", Ctx: "slot"},
	{Class: "peripheral", Ctx: "c8."},
	{Class: "app", Ctx: "main", Lo: 0x0800, Hi: 0xBEFF},
	{Class: "app", Ctx: "aux."}, // code run from aux / RAMWorks banks
}

// Options configure a run.
type Options struct {
	CPU      string // 65C02 (default) or NMOS 6502
	Syms     *Symtab
	Rules    []Rule
	MarkAddr uint16 // timing-mark byte (default $037C); odd writes open, even close a window
}

// Window is the code between timing marks 2k+1 and 2k+2 (one benchmark
// kernel). It includes the opening mark store and excludes the closing one.
type Window struct {
	Kernel     int               `json:"kernel"` // k
	StartCycle uint64            `json:"start_cycle"`
	Cycles     uint64            `json:"cycles"`
	Insns      uint64            `json:"instructions"`
	StackBytes int               `json:"hw_stack_bytes"` // deepest S below S at the opening mark
	IRQs       uint64            `json:"interrupts"`
	Closed     bool              `json:"closed"`
	Funcs      map[string]uint64 `json:"-"`
	Top        []NameCycles      `json:"top_functions"`
	startSP    uint16
	minSP      uint16
}

// NameCycles is a (function, flat cycles) pair.
type NameCycles struct {
	Name   string `json:"name"`
	Cycles uint64 `json:"cycles"`
}

type profiler struct {
	o           Options
	r           *Result
	st          MemState
	maskedRun   uint64
	frames      *frame
	cur         *Insn
	curCtx      string
	interrupted bool
	curStack    string
	stacks      map[string]*frame // frame list per physical stack page
	suspect     map[string]bool   // page just switched to: S may still be the old page's
	audit       timingAudit
	win         *Window
	nameTok     *regexp.Regexp
}

// Run profiles a whole trace.
func Run(rd io.Reader, o Options) (*Result, error) {
	if o.Syms == nil {
		o.Syms = NewSymtab()
	}
	if o.Rules == nil {
		o.Rules = DefaultRules
	}
	if o.CPU == "" {
		o.CPU = "65C02"
	}
	if o.MarkAddr == 0 {
		o.MarkAddr = 0x037C
	}
	p := &profiler{o: o, st: PowerOn(), audit: timingAudit{diffs: map[timingKey]*TimingDiff{}}, stacks: map[string]*frame{}, suspect: map[string]bool{}, nameTok: regexp.MustCompile(`([A-Za-z0-9_]+:[A-Za-z_][A-Za-z0-9_]*)`),
		r: &Result{CPU: o.CPU, Locs: map[Loc]*LocStat{}, Stacks: map[string]*StackStat{}, Calls: map[string]uint64{},
			ByClass: map[string]*Counter{}, ByContext: map[string]*Counter{}, MaxDepth: map[string]int{}, Mem: map[uint16]*RW{}, MinSP: 0x1FF, Syms: o.Syms}}
	tr := NewReader(rd)
	for {
		rec, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, err
		}
		switch {
		case rec.Snapshot != "":
			if err := p.st.ApplySnapshot(rec.Snapshot); err != nil {
				return nil, err
			}
			p.r.Snapshot = true
		case rec.Interrupt:
			p.interrupted = true
		case rec.Event != nil:
			p.event(rec.Event)
		case rec.Insn != nil:
			if p.cur != nil {
				p.step(rec.Insn)
			} else {
				p.r.FirstCycle = rec.Insn.Cycles
			}
			p.cur, p.curCtx, p.curStack = rec.Insn, p.st.Context(rec.Insn.PC), p.st.StackKey()
		}
	}
	if p.cur != nil {
		p.r.TailExcluded = true // last instruction: no successor, cost unknown
		p.r.LastCycle = p.cur.Cycles
	}
	if o.CPU == "65C02" {
		p.r.Timing = p.audit.result()
	}
	if p.cur != nil {
		p.stacks[p.curStack] = p.frames
	}
	for _, top := range p.stacks { // still-open frames
		for f := top; f != nil; f = f.parent {
			p.closeFrame(f)
		}
	}
	return p.r, nil
}

func (p *profiler) mark(e *Event) {
	if e.Data == 0 {
		return
	}
	if e.Data&1 == 1 {
		sp := uint16(0x1FF)
		if p.cur != nil {
			sp = p.cur.SP
		}
		p.win = &Window{Kernel: int(e.Data-1) / 2, StartCycle: e.Cycles, Funcs: map[string]uint64{}, startSP: sp, minSP: sp}
		p.r.Windows = append(p.r.Windows, p.win)
		return
	}
	if w := p.win; w != nil && w.Kernel == int(e.Data-2)/2 {
		w.Closed = true
		w.StackBytes = int(w.startSP) - int(w.minSP)
		for n, c := range w.Funcs {
			w.Top = append(w.Top, NameCycles{n, c})
		}
		sort.Slice(w.Top, func(i, j int) bool {
			if w.Top[i].Cycles != w.Top[j].Cycles {
				return w.Top[i].Cycles > w.Top[j].Cycles
			}
			return w.Top[i].Name < w.Top[j].Name
		})
		if len(w.Top) > 8 {
			w.Top = w.Top[:8]
		}
		p.win = nil
	}
}

func (p *profiler) event(e *Event) {
	if e.Write && e.Addr == p.o.MarkAddr {
		p.mark(e)
	}
	rw := p.r.Mem[e.Addr]
	if rw == nil {
		rw = &RW{}
		p.r.Mem[e.Addr] = rw
	}
	if e.Write {
		rw.Writes++
	} else {
		rw.Reads++
	}
	if e.Addr >= 0xC000 && e.Addr <= 0xC0FF {
		old := p.st.RWBank
		if p.st.Apply(e) {
			p.r.BankSwitches = append(p.r.BankSwitches, BankSwitch{Cycle: e.Cycles, From: old, To: p.st.RWBank})
		}
	}
}

func (p *profiler) classify(ctx string, pc uint16) string {
	for _, r := range p.o.Rules {
		if !strings.HasPrefix(ctx, r.Ctx) || (r.Not != "" && strings.HasPrefix(ctx, r.Not)) {
			continue
		}
		hi := r.Hi
		if hi == 0 {
			hi = 0xFFFF
		}
		if pc < r.Lo || pc > hi {
			continue
		}
		if r.Symbolized {
			if _, ok := p.o.Syms.Lookup(ctx, pc); !ok {
				continue
			}
		}
		return r.Class
	}
	return "other"
}

func (p *profiler) inIRQ() bool {
	for f := p.frames; f != nil; f = f.parent {
		if f.kind == kIRQ {
			return true
		}
	}
	return false
}

func (p *profiler) sample(leaf Loc, class string, cycles, insns uint64) {
	key := leaf.String()
	if p.frames != nil {
		key += "|" + p.frames.key
	}
	s := p.r.Stacks[key]
	if s == nil {
		locs := []Loc{leaf}
		for f := p.frames; f != nil; f = f.parent {
			if f.kind == kIRQ {
				locs = append(locs, LocIRQ)
			}
			locs = append(locs, f.callSite)
		}
		s = &StackStat{Locs: locs, Class: class}
		p.r.Stacks[key] = s
	}
	s.Cycles += cycles
	s.Insns += insns
}

func (p *profiler) push(kind frameKind, callSite Loc, retSP uint16) {
	f := &frame{kind: kind, callSite: callSite, retSP: retSP, minSP: retSP, parent: p.frames}
	k := callSite.String()
	if kind == kIRQ {
		k = LocIRQ.String() + "|" + k
	}
	if p.frames != nil {
		k += "|" + p.frames.key
	}
	f.key = k
	p.frames = f
}

func (p *profiler) closeFrame(f *frame) {
	if f.entry == nil {
		return
	}
	name, _ := p.o.Syms.Name(f.entry.Ctx, f.entry.PC)
	if d := int(f.retSP) - int(f.minSP); d > p.r.MaxDepth[name] {
		p.r.MaxDepth[name] = d
	}
}

func (p *profiler) charge(class string, cyc, insns uint64) {
	c := p.r.ByClass[class]
	if c == nil {
		c = &Counter{}
		p.r.ByClass[class] = c
	}
	c.Cycles += cyc
	c.Insns += insns
	p.r.Cycles += cyc
	p.r.Insns += insns
}

func (p *profiler) step(next *Insn) {
	// frames live on the stack page cur executed with; save them back for
	// whichever page runs next (a maux task switch flips ALTZP/bank)
	p.frames = p.stacks[p.curStack]
	defer func(k string) { p.stacks[k] = p.frames }(p.curStack)
	p.stepFrames(next)
}

func (p *profiler) stepFrames(next *Insn) {
	cur, ctx := p.cur, p.curCtx
	op := Ops[cur.Op]
	cyc := next.Cycles - cur.Cycles
	p.r.LastCycle = next.Cycles
	loc := Loc{ctx, cur.PC}

	if p.interrupted {
		// cur was fetched but not executed: the delta is interrupt entry
		// (7 cycles on the 65C02). It re-executes after RTI.
		p.interrupted = false
		p.r.IRQs++
		p.push(kIRQ, loc, cur.SP)
		p.r.IRQEntryCycles += cyc
		p.sample(LocIRQEntry, "irq", cyc, 0)
		p.charge("irq", cyc, 0)
		if w := p.win; w != nil {
			w.Cycles += cyc
			w.IRQs++
		}
		return
	}
	if cur.P&0x04 != 0 {
		p.maskedRun += cyc
		p.r.IRQMaskedCycles += cyc
		p.r.MaxIRQMaskedCycles = max(p.r.MaxIRQMaskedCycles, p.maskedRun)
	} else {
		p.maskedRun = 0
	}

	// lazily bind the callee entry of the innermost frame
	if p.frames != nil && p.frames.entry == nil {
		e := loc
		p.frames.entry = &e
		if p.frames.kind == kCall {
			name, _ := p.o.Syms.Name(ctx, cur.PC)
			p.r.Calls[name]++
		}
	}

	class := p.classify(ctx, cur.PC)
	if p.inIRQ() {
		class = "irq"
	}
	if p.o.CPU == "65C02" {
		p.audit.add(cur, next.PC, cyc)
	}
	ls := p.r.Locs[loc]
	if ls == nil {
		ls = &LocStat{Op: cur.Op, Disasm: cur.Disasm, MinCyc: cyc, Class: class}
		p.r.Locs[loc] = ls
	}
	ls.Count++
	ls.Cycles += cyc
	ls.MinCyc, ls.MaxCyc = min(ls.MinCyc, cyc), max(ls.MaxCyc, cyc)
	os := p.r.Ops[cur.Op]
	if os == nil {
		os = &OpStat{MinCyc: cyc}
		p.r.Ops[cur.Op] = os
	}
	os.Count++
	os.Cycles += cyc
	os.MinCyc, os.MaxCyc = min(os.MinCyc, cyc), max(os.MaxCyc, cyc)
	p.charge(class, cyc, 1)
	bc := p.r.ByContext[ctx]
	if bc == nil {
		bc = &Counter{}
		p.r.ByContext[ctx] = bc
	}
	bc.Cycles += cyc
	bc.Insns++
	p.sample(loc, class, cyc, 1)
	if w := p.win; w != nil {
		w.Cycles += cyc
		w.Insns++
		w.minSP = min(w.minSP, cur.SP)
		name, _ := p.o.Syms.Name(ctx, cur.PC)
		w.Funcs[name] += cyc
	}
	p.r.MinSP = min(p.r.MinSP, cur.SP)
	if p.frames != nil {
		p.frames.minSP = min(p.frames.minSP, cur.SP)
	}

	// learn ROM/firmware names MAME prints for call/jump targets
	if op.Flow == FlowCall || op.Flow == FlowJump {
		if m := p.nameTok.FindString(cur.Disasm); m != "" {
			p.o.Syms.Learn(p.st.Context(next.PC), next.PC, m)
		}
	}

	// unwind: S at or above a frame's return S means it has returned
	popped := false
	if nk := p.st.StackKey(); nk != p.curStack {
		// cur switched stack pages: next.SP belongs to another stack, so
		// it says nothing about this one's frames. On the new page S may
		// still hold the old page's value (maux flips ALTZP, then TXS), so
		// don't unwind there until S is established (TXS or a stack op).
		p.r.StackSwitches++
		p.suspect[nk] = true
		return
	}
	if p.suspect[p.curStack] {
		if !op.TXS && op.Stack == 0 && op.Flow != FlowCall && op.Flow != FlowReturn &&
			op.Flow != FlowRTI && op.Flow != FlowBRK {
			return
		}
		delete(p.suspect, p.curStack)
		if !op.TXS {
			// a stack op with S already valid: fall through and unwind
		} else {
			return // TXS establishes S for the next instruction
		}
	}
	for p.frames != nil && next.SP >= p.frames.retSP {
		f := p.frames
		p.frames = f.parent
		if p.frames != nil {
			p.frames.minSP = min(p.frames.minSP, f.minSP)
		}
		p.closeFrame(f)
		popped = true
	}
	if (op.Flow == FlowReturn || op.Flow == FlowRTI) && !popped {
		if p.frames == nil {
			p.r.UnmatchedReturns++ // returned above the traced window
		} else {
			p.r.StackJumps++ // RTS dispatch, ROM IRQ trampolines, pushed-address tricks
		}
	}
	switch op.Flow {
	case FlowCall:
		p.push(kCall, loc, cur.SP)
	case FlowBRK:
		p.r.BRKs++
		p.push(kBRK, loc, cur.SP)
	case FlowNone:
		if next.PC != cur.PC+uint16(op.Len) {
			p.r.Discontinuities++
		}
	}
}
