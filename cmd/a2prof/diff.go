package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"sort"

	"apple2-lab/internal/prof"
)

// Thresholds decide what counts as a regression (CI). Emulated cycles are
// the primary metric; a change must exceed BOTH the percentage and the
// absolute floor to fail.
type Thresholds struct {
	TotalCyclesPct    float64 `json:"total_cycles_pct"`
	FunctionCyclesPct float64 `json:"function_cycles_pct"`
	MinCycles         uint64  `json:"min_cycles"`       // ignore changes smaller than this
	StackBytes        int     `json:"stack_bytes"`      // allowed growth of stack use
	Instructions      float64 `json:"instructions_pct"` // 0 = informational only
}

var defaultThresholds = Thresholds{TotalCyclesPct: 1, FunctionCyclesPct: 5, MinCycles: 50, StackBytes: 0}

func load[T any](path string) (*T, error) {
	b, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var v T
	if err := json.Unmarshal(b, &v); err != nil {
		return nil, fmt.Errorf("%s: %w", path, err)
	}
	return &v, nil
}

func pct(a, b uint64) float64 {
	if a == 0 {
		if b == 0 {
			return 0
		}
		return 100
	}
	return (float64(b) - float64(a)) * 100 / float64(a)
}

func diffMain(args []string) int {
	fs := flag.NewFlagSet("diff", flag.ExitOnError)
	base := fs.String("base", "", "baseline JSON summary")
	nw := fs.String("new", "", "new JSON summary")
	th := fs.String("thresholds", "", "thresholds JSON (default: total 1%, function 5%, floor 50 cycles, stack +0)")
	fs.Parse(args)
	if *base == "" || *nw == "" {
		fs.Usage()
		return 2
	}
	a, err := load[prof.Summary](*base)
	if err == nil {
		var b *prof.Summary
		if b, err = load[prof.Summary](*nw); err == nil {
			t := &defaultThresholds
			if *th != "" {
				if t, err = load[Thresholds](*th); err != nil {
					fmt.Fprintln(os.Stderr, "a2prof diff:", err)
					return 2
				}
			}
			return report(a, b, t)
		}
	}
	fmt.Fprintln(os.Stderr, "a2prof diff:", err)
	return 2
}

func report(a, b *prof.Summary, t *Thresholds) int {
	fails := 0
	check := func(what string, x, y uint64, limit float64) {
		p := pct(x, y)
		mark := "  "
		if y > x && y-x >= t.MinCycles && p > limit {
			mark = "✗ "
			fails++
		} else if y < x {
			mark = "↓ "
		}
		fmt.Printf("%s%-30s %10d -> %10d  %+7.2f%%\n", mark, what, x, y, p)
	}
	check("total cycles", a.Cycles, b.Cycles, t.TotalCyclesPct)
	if t.Instructions > 0 {
		check("instructions", a.Insns, b.Insns, t.Instructions)
	} else {
		fmt.Printf("  %-30s %10d -> %10d  %+7.2f%%\n", "instructions", a.Insns, b.Insns, pct(a.Insns, b.Insns))
	}
	if d := b.StackBytesUsed - a.StackBytesUsed; d > t.StackBytes {
		fmt.Printf("✗ %-30s %10d -> %10d bytes\n", "stack used", a.StackBytesUsed, b.StackBytesUsed)
		fails++
	}
	am := map[string]prof.FuncStat{}
	for _, f := range a.Functions {
		am[f.Name] = f
	}
	names := map[string]bool{}
	for _, f := range a.Functions {
		names[f.Name] = true
	}
	for _, f := range b.Functions {
		names[f.Name] = true
	}
	bm := map[string]prof.FuncStat{}
	for _, f := range b.Functions {
		bm[f.Name] = f
	}
	var list []string
	for n := range names {
		if am[n].Cum != bm[n].Cum {
			list = append(list, n)
		}
	}
	sort.Slice(list, func(i, j int) bool {
		di := int64(bm[list[i]].Cum) - int64(am[list[i]].Cum)
		dj := int64(bm[list[j]].Cum) - int64(am[list[j]].Cum)
		return di > dj
	})
	for _, n := range list {
		check("fn "+n+" (cum)", am[n].Cum, bm[n].Cum, t.FunctionCyclesPct)
	}
	if fails > 0 {
		fmt.Printf("%d regression(s) over threshold\n", fails)
		return 1
	}
	fmt.Println("no regressions over threshold")
	return 0
}
