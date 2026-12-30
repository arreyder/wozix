package prof

import (
	"fmt"
	"io"
	"sort"

	"github.com/google/pprof/profile"
)

// WritePprof writes the profile as gzipped pprof protobuf. Sample values:
// emulated CPU cycles (default) and instructions. Each sample carries a
// "class" label (app, kernel, firmware, peripheral, irq, other). Locations
// are (memory context, address); their "file" is the context and their
// "line" the address, so `pprof -list`/`-disasm` show addresses.
func (r *Result) WritePprof(w io.Writer) error {
	p := &profile.Profile{
		SampleType:        []*profile.ValueType{{Type: "cycles", Unit: "count"}, {Type: "instructions", Unit: "count"}},
		PeriodType:        &profile.ValueType{Type: "cycles", Unit: "count"},
		Period:            1,
		DefaultSampleType: "cycles",
		Comments:          []string{fmt.Sprintf("apple2-lab: MAME %s trace; cycles = MAME totalcycles deltas", r.CPU)},
	}
	m := &profile.Mapping{ID: 1, Start: 0, Limit: 0x10000, File: "apple2", HasFunctions: true, HasFilenames: true, HasLineNumbers: true}
	p.Mapping = []*profile.Mapping{m}
	funcs := map[string]*profile.Function{}
	locs := map[Loc]*profile.Location{}
	fn := func(name, file string) *profile.Function {
		if f, ok := funcs[name]; ok {
			return f
		}
		f := &profile.Function{ID: uint64(len(funcs) + 1), Name: name, SystemName: name, Filename: file}
		funcs[name] = f
		p.Function = append(p.Function, f)
		return f
	}
	loc := func(l Loc) *profile.Location {
		if x, ok := locs[l]; ok {
			return x
		}
		var name string
		switch l {
		case LocIRQ, LocIRQEntry:
			name = l.Ctx
		default:
			name, _ = r.Syms.Name(l.Ctx, l.PC)
		}
		x := &profile.Location{ID: uint64(len(locs) + 1), Mapping: m, Address: uint64(l.PC),
			Line: []profile.Line{{Function: fn(name, l.Ctx), Line: int64(l.PC)}}}
		locs[l] = x
		p.Location = append(p.Location, x)
		return x
	}
	keys := make([]string, 0, len(r.Stacks))
	for k := range r.Stacks {
		keys = append(keys, k)
	}
	sort.Strings(keys) // deterministic output
	for _, k := range keys {
		s := r.Stacks[k]
		if s.Cycles == 0 && s.Insns == 0 {
			continue
		}
		smp := &profile.Sample{Value: []int64{int64(s.Cycles), int64(s.Insns)}, Label: map[string][]string{"class": {s.Class}}}
		for _, l := range s.Locs {
			smp.Location = append(smp.Location, loc(l))
		}
		p.Sample = append(p.Sample, smp)
	}
	if err := p.CheckValid(); err != nil {
		return fmt.Errorf("pprof: %w", err)
	}
	return p.Write(w)
}
