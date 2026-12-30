package prof

import (
	"fmt"
	"io"
	"sort"
	"strings"
)

// FuncStat is a per-function summary.
type FuncStat struct {
	Name      string `json:"name"`
	Flat      uint64 `json:"flat_cycles"` // exclusive
	Cum       uint64 `json:"cum_cycles"`  // inclusive
	FlatInsns uint64 `json:"flat_insns"`
	Calls     uint64 `json:"calls"`
	MaxStack  int    `json:"max_stack_bytes,omitempty"`
}

// OpSummary is per-opcode timing.
type OpSummary struct {
	Op     string `json:"op"`
	Mnem   string `json:"mnemonic"`
	Count  uint64 `json:"count"`
	Cycles uint64 `json:"cycles"`
	Min    uint64 `json:"min_cycles"`
	Max    uint64 `json:"max_cycles"`
}

// Coverage of one function.
type FuncCoverage struct {
	Name      string   `json:"name"`
	Insns     int      `json:"insns"`
	Executed  int      `json:"executed"`
	Percent   float64  `json:"percent"`
	Unreached []string `json:"unreached,omitempty"` // addresses of never-executed instructions
}

// Summary is the machine-readable report.
type Summary struct {
	CPU    string `json:"cpu_model"`
	Window struct {
		FirstCycle uint64 `json:"first_cycle"`
		LastCycle  uint64 `json:"last_cycle"`
	} `json:"window"`
	Cycles           uint64              `json:"cycles"`
	Insns            uint64              `json:"instructions"`
	ByClass          map[string]*Counter `json:"by_class"`
	ByContext        map[string]*Counter `json:"by_context"` // memory context (main, aux.bNN, lc.*, rom, slotN ...)
	Functions        []FuncStat          `json:"functions"`
	Opcodes          []OpSummary         `json:"opcodes"`
	MinSP            string              `json:"min_sp"`
	StackBytesUsed   int                 `json:"stack_bytes_used_from_ff"`
	IRQs             uint64              `json:"interrupts"`
	IRQEntryCycles   uint64              `json:"interrupt_entry_cycles"`
	IRQMaskedCycles  uint64              `json:"interrupt_masked_cycles"`
	MaxIRQMasked     uint64              `json:"max_interrupt_masked_run_cycles"`
	BRKs             uint64              `json:"brk"`
	UnmatchedReturns uint64              `json:"returns_above_window"`
	StackJumps       uint64              `json:"stack_jump_returns"`
	StackSwitches    uint64              `json:"stack_page_switches"`
	Discontinuities  uint64              `json:"discontinuities"`
	BankSwitches     []BankSwitch        `json:"ramworks_bank_switches"`
	IOAccesses       map[string]*RW      `json:"io_accesses"`
	ZeroPage         struct {
		Used    int            `json:"addresses_used"`
		Watched bool           `json:"watched"`
		Hot     map[string]*RW `json:"accesses,omitempty"`
	} `json:"zero_page"`
	MemWatched   bool           `json:"memory_watched"`
	HotMemory    map[string]*RW `json:"hot_memory,omitempty"` // top addresses outside I/O
	Coverage     []FuncCoverage `json:"coverage,omitempty"`
	Windows      []*Window      `json:"mark_windows,omitempty"`
	Timing       *TimingAudit   `json:"timing_audit,omitempty"` // MAME vs W65C02S datasheet model
	TailExcluded bool           `json:"tail_instruction_excluded"`
	Notes        []string       `json:"notes"`
}

// stackNames maps a stack to unique function names (cumulative attribution).
func (r *Result) locName(l Loc) string {
	if l == LocIRQ || l == LocIRQEntry {
		return l.Ctx
	}
	n, _ := r.Syms.Name(l.Ctx, l.PC)
	return n
}

// Functions computes flat/cumulative attribution.
func (r *Result) Functions() []FuncStat {
	m := map[string]*FuncStat{}
	get := func(n string) *FuncStat {
		if m[n] == nil {
			m[n] = &FuncStat{Name: n}
		}
		return m[n]
	}
	for _, s := range r.Stacks {
		leaf := get(r.locName(s.Locs[0]))
		leaf.Flat += s.Cycles
		leaf.FlatInsns += s.Insns
		seen := map[string]bool{}
		for _, l := range s.Locs {
			n := r.locName(l)
			if !seen[n] {
				seen[n] = true
				get(n).Cum += s.Cycles
			}
		}
	}
	for n, c := range r.Calls {
		get(n).Calls = c
	}
	for n, d := range r.MaxDepth {
		get(n).MaxStack = d
	}
	out := make([]FuncStat, 0, len(m))
	for _, f := range m {
		out = append(out, *f)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Flat != out[j].Flat {
			return out[i].Flat > out[j].Flat
		}
		return out[i].Name < out[j].Name
	})
	return out
}

// Image is a binary loaded at Base in the "main" context (for coverage).
type Image struct {
	Base uint16
	Data []byte
}

// Summarize builds the JSON report. img may be nil (no coverage).
func (r *Result) Summarize(img *Image, zpWatched, memWatched bool) *Summary {
	s := &Summary{CPU: r.CPU, Cycles: r.Cycles, Insns: r.Insns, ByClass: r.ByClass, ByContext: r.ByContext, Functions: r.Functions(),
		IRQs: r.IRQs, IRQEntryCycles: r.IRQEntryCycles, BRKs: r.BRKs, UnmatchedReturns: r.UnmatchedReturns, StackJumps: r.StackJumps, StackSwitches: r.StackSwitches,
		IRQMaskedCycles: r.IRQMaskedCycles, MaxIRQMasked: r.MaxIRQMaskedCycles,
		Discontinuities: r.Discontinuities, BankSwitches: r.BankSwitches, TailExcluded: r.TailExcluded, Windows: r.Windows, Timing: r.Timing,
		MemWatched: memWatched}
	s.Window.FirstCycle, s.Window.LastCycle = r.FirstCycle, r.LastCycle
	s.MinSP = fmt.Sprintf("$%04X", r.MinSP)
	s.StackBytesUsed = 0x1FF - int(r.MinSP)
	for op, st := range r.Ops {
		if st != nil {
			s.Opcodes = append(s.Opcodes, OpSummary{Op: fmt.Sprintf("%02X", op), Mnem: Ops[op].Mnem,
				Count: st.Count, Cycles: st.Cycles, Min: st.MinCyc, Max: st.MaxCyc})
		}
	}
	sort.Slice(s.Opcodes, func(i, j int) bool { return s.Opcodes[i].Cycles > s.Opcodes[j].Cycles })
	s.IOAccesses = map[string]*RW{}
	s.ZeroPage.Watched = zpWatched
	if zpWatched {
		s.ZeroPage.Hot = map[string]*RW{}
	}
	type hot struct {
		a  uint16
		rw *RW
	}
	var mem []hot
	for a, rw := range r.Mem {
		switch {
		case a >= 0xC000 && a <= 0xC0FF:
			s.IOAccesses[fmt.Sprintf("$%04X", a)] = rw
		case a < 0x100:
			s.ZeroPage.Used++
			if zpWatched {
				s.ZeroPage.Hot[fmt.Sprintf("$%02X", a)] = rw
			}
		default:
			mem = append(mem, hot{a, rw})
		}
	}
	if memWatched {
		sort.Slice(mem, func(i, j int) bool {
			return mem[i].rw.Reads+mem[i].rw.Writes > mem[j].rw.Reads+mem[j].rw.Writes
		})
		s.HotMemory = map[string]*RW{}
		for i := 0; i < len(mem) && i < 32; i++ {
			s.HotMemory[fmt.Sprintf("$%04X", mem[i].a)] = mem[i].rw
		}
	}
	if img != nil {
		s.Coverage = r.Coverage(img)
	}
	s.Notes = []string{
		"cycles are MAME 0.285 totalcycles deltas per instruction (page crossing, taken branches and 65C02 timing included); interrupt entry (7) is charged to [irq entry]",
		"call stacks follow the hardware stack: JSR/RTS, BRK, interrupt entry (detected as S dropping 3 more than the instruction explains) and RTI; frames are unwound when S reaches their return S",
		"code that discards its return address (PLA PLA) is unwound when S passes the frame; RTS dispatch / pushed-address returns that close no frame are counted as stack_jump_returns and attributed to the enclosing frame",
		"memory contexts (main/aux bank/LC/ROM/slot) come from watched soft-switch accesses; the $C800 owner is inferred from the last $Cn page executed",
	}
	return s
}

// Coverage linearly disassembles each main-context symbol inside img and
// reports which instruction addresses executed. Without symbol sizes a
// function ends at an unconditional terminator (RTS/RTI/JMP/BRA/BRK/STP)
// that no branch inside it jumps past. Data embedded in code is decoded as
// instructions (documented limitation).
func (r *Result) Coverage(img *Image) []FuncCoverage {
	syms := r.Syms.Funcs("main")
	end := uint32(img.Base) + uint32(len(img.Data))
	var out []FuncCoverage
	for i, sym := range syms {
		if uint32(sym.Addr) < uint32(img.Base) || uint32(sym.Addr) >= end {
			continue
		}
		stop := end
		if sym.Size != 0 {
			stop = min(stop, uint32(sym.Addr)+uint32(sym.Size))
		} else if i+1 < len(syms) {
			stop = min(stop, uint32(syms[i+1].Addr))
		}
		fc := FuncCoverage{Name: sym.Name}
		reach := uint32(sym.Addr) // furthest in-function branch target
		for a := uint32(sym.Addr); a < stop; {
			off := a - uint32(img.Base)
			o := Ops[img.Data[off]]
			fc.Insns++
			if _, ok := r.Locs[Loc{"main", uint16(a)}]; ok {
				fc.Executed++
			} else if len(fc.Unreached) < 64 {
				fc.Unreached = append(fc.Unreached, fmt.Sprintf("$%04X", a))
			}
			next := a + uint32(o.Len)
			if next > end {
				break
			}
			var tgt uint32
			switch {
			case o.Mode == Rel:
				tgt = uint32(int32(next) + int32(int8(img.Data[off+1])))
			case o.Mode == ZpRel:
				tgt = uint32(int32(next) + int32(int8(img.Data[off+2])))
			case o.Mnem == "jmp" && o.Mode == Abs:
				tgt = uint32(img.Data[off+1]) | uint32(img.Data[off+2])<<8
			}
			if tgt > reach && tgt < stop {
				reach = tgt
			}
			term := o.Flow == FlowReturn || o.Flow == FlowRTI || o.Flow == FlowBRK || o.Flow == FlowStop ||
				(o.Flow == FlowJump && o.Mnem != "bbr" && o.Mnem != "bbs")
			if term && next > reach {
				break
			}
			a = next
		}
		if fc.Insns > 0 {
			fc.Percent = float64(fc.Executed) * 100 / float64(fc.Insns)
			out = append(out, fc)
		}
	}
	return out
}

// Annotate writes per-function annotated assembly for executed code,
// hottest functions first: address, count, total/avg/min-max cycles, text.
func (r *Result) Annotate(w io.Writer, maxFuncs int) {
	byFunc := map[string][]Loc{}
	for l := range r.Locs {
		n := r.locName(l)
		byFunc[n] = append(byFunc[n], l)
	}
	funcs := r.Functions()
	fmt.Fprintf(w, "; apple2-lab annotated profile: %d cycles, %d instructions\n", r.Cycles, r.Insns)
	fmt.Fprintf(w, "; columns: address  count  cycles  avg  [min-max]  disassembly (MAME)\n")
	n := 0
	for _, f := range funcs {
		locs := byFunc[f.Name]
		if len(locs) == 0 {
			continue
		}
		if n == maxFuncs {
			break
		}
		n++
		sort.Slice(locs, func(i, j int) bool {
			if locs[i].Ctx != locs[j].Ctx {
				return locs[i].Ctx < locs[j].Ctx
			}
			return locs[i].PC < locs[j].PC
		})
		pct := 0.0
		if r.Cycles > 0 {
			pct = float64(f.Flat) * 100 / float64(r.Cycles)
		}
		fmt.Fprintf(w, "\n%s  flat %d (%.1f%%)  cum %d  calls %d\n", f.Name, f.Flat, pct, f.Cum, f.Calls)
		fmt.Fprintln(w, strings.Repeat("-", 72))
		for _, l := range locs {
			ls := r.Locs[l]
			rng := fmt.Sprintf("%d", ls.MinCyc)
			if ls.MaxCyc != ls.MinCyc {
				rng = fmt.Sprintf("%d-%d", ls.MinCyc, ls.MaxCyc)
			}
			fmt.Fprintf(w, "  %04X %9d %10d %5.2f [%5s]  %s\n", l.PC, ls.Count, ls.Cycles,
				float64(ls.Cycles)/float64(ls.Count), rng, ls.Disasm)
		}
	}
}
