package main

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"apple2-lab/internal/emu"
	"apple2-lab/internal/prof"
)

// A benchmark variant: one bench build run under the MAME profiler.
type benchVariant struct {
	Tool   string // toolchain of the C kernels
	Disk   string // repo-relative
	Syms   string // repo-relative symbols (ld65 .dbg or ELF)
	Prefix string // C symbol prefix ("_" for cc65)
}

var benchVariants = []benchVariant{
	{Tool: "cc65", Disk: "build/disks/bench-cc65.po", Syms: "build/bin/cc65/bench.dbg", Prefix: "_"},
	{Tool: "llvm-mos", Disk: "build/disks/bench-llvm.po", Syms: "build/bin/llvm/bench.sys.elf"},
}

// KernelResult is one kernel implementation measured by the profiler.
type KernelResult struct {
	Kernel    string `json:"kernel"`
	Impl      string `json:"impl"`      // c | asm
	Toolchain string `json:"toolchain"` // cc65 | llvm-mos | ca65
	// Primary metric: emulated CPU cycles between the kernel's marks
	// (MAME totalcycles; includes the call and timer-probe floor).
	Cycles    uint64 `json:"cycles"`
	NetCycles int64  `json:"net_cycles"` // cycles - same build's null kernel
	Insns     uint64 `json:"instructions"`
	HWStack   int    `json:"hw_stack_bytes"` // profiler: deepest S below S at the opening mark
	SWStack   int    `json:"sw_stack_bytes"` // program's own soft-stack paint (cc65 only)
	FnBytes   int    `json:"fn_bytes"`       // the kernel function's code size
	// Code executed in the window: the sized functions it touched (kernel +
	// runtime helpers) minus those the null kernel touches (probe code),
	// summed once each. Unsized symbols (cc65 runtime labels) are not counted.
	ExecBytes int               `json:"exec_fn_bytes"`
	Cksum     string            `json:"cksum"`
	Correct   bool              `json:"correct"`
	Top       []prof.NameCycles `json:"top_functions"`
	VIACycles *uint64           `json:"via_cycles,omitempty"` // program's own Mockingboard T2 measurement
}

// BenchmarkReport is build/reports/benchmark.json.
type BenchmarkReport struct {
	Time    time.Time      `json:"time"`
	Source  string         `json:"cycle_source"`
	Kernels []KernelResult `json:"kernels"`
	Pass    bool           `json:"pass"`
	Errors  []string       `json:"errors,omitempty"`
}

func runBenchmark(jsonPath, mdPath string) int {
	if !emu.ROMsInstalled(root) {
		fmt.Println("BLOCKED benchmark:", emu.ErrNoROMs)
		return 3
	}
	want, err := oracle()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	rep := BenchmarkReport{Time: time.Now().UTC(), Pass: true,
		Source: "MAME 0.285 apple2ee debugger trace (totalcycles), apps/bench marks 2k+1..2k+2; see docs/profiling.md"}
	for _, v := range benchVariants {
		ks, err := benchOne(v, want)
		if err != nil {
			rep.Pass = false
			rep.Errors = append(rep.Errors, v.Tool+": "+err.Error())
			fmt.Fprintln(os.Stderr, v.Tool+":", err)
			continue
		}
		rep.Kernels = append(rep.Kernels, ks...)
	}
	for _, k := range rep.Kernels {
		if !k.Correct {
			rep.Pass = false
		}
	}
	sort.SliceStable(rep.Kernels, func(i, j int) bool { return rep.Kernels[i].Kernel < rep.Kernels[j].Kernel })
	writeJSON(jsonPath, rep)
	if err := os.WriteFile(mdPath, []byte(benchMarkdown(&rep)), 0o644); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	fmt.Print(benchMarkdown(&rep))
	if !rep.Pass {
		return 1
	}
	return 0
}

func benchOne(v benchVariant, want map[string]uint16) ([]KernelResult, error) {
	name := "bench-" + v.Tool
	outRel := filepath.Join("build", "prof", name)
	os.MkdirAll(p(outRel), 0o755)
	traceRel := filepath.Join(outRel, "trace")
	os.Remove(p(traceRel))
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Minute)
	defer cancel()
	r, err := emu.Run(ctx, emu.Options{Root: root, Image: p(v.Disk), OutDir: p("build", "emu", "prof-"+name),
		Frames: 1500, Env: []string{"A2_PROFILE=" + traceRel, "A2_PROFILE_START=mark"}})
	if err != nil {
		return nil, err
	}
	if r.Mailbox == nil || !r.Mailbox.Valid || r.Mailbox.State != 2 {
		return nil, fmt.Errorf("bench did not finish (mailbox %+v)", r.Mailbox)
	}
	st := prof.NewSymtab()
	if _, err := st.Load("main", p(v.Syms)); err != nil {
		return nil, err
	}
	f, err := os.Open(p(traceRel))
	if err != nil {
		return nil, err
	}
	res, err := prof.Run(f, prof.Options{Syms: st})
	f.Close()
	if err != nil {
		return nil, err
	}
	if err := writeProfileOutputs(res, p(outRel)); err != nil {
		return nil, err
	}
	rows := r.Mailbox.Rows
	if len(res.Windows) != len(rows) {
		return nil, fmt.Errorf("%d mark windows but %d mailbox rows", len(res.Windows), len(rows))
	}
	sizes := map[string]int{}
	for _, s := range st.Funcs("main") {
		if s.Size > 0 {
			sizes[s.Name] = int(s.Size)
		}
	}
	var null uint64
	nullFns := map[string]bool{}
	var out []KernelResult
	for i, w := range res.Windows {
		row := rows[i]
		if !w.Closed {
			return nil, fmt.Errorf("kernel %d window not closed", i)
		}
		if row.Kernel == "null" {
			null = w.Cycles
			for n := range w.Funcs {
				nullFns[n] = true
			}
			continue
		}
		tool := v.Tool
		if row.Impl == "asm" {
			tool = "ca65"
		}
		fn := v.Prefix + "k_" + row.Kernel + "_" + row.Impl
		k := KernelResult{Kernel: row.Kernel, Impl: row.Impl, Toolchain: tool, Cycles: w.Cycles,
			NetCycles: int64(w.Cycles) - int64(null), Insns: w.Insns, HWStack: w.StackBytes, SWStack: row.SW,
			FnBytes: sizes[fn], Cksum: fmt.Sprintf("%04X", row.Cksum), Top: w.Top, VIACycles: row.Cycles}
		for n := range w.Funcs {
			if !nullFns[n] { // the probe floor's own code is not the kernel's
				k.ExecBytes += sizes[n]
			}
		}
		k.Correct = want[row.Kernel] == row.Cksum && r.Mailbox.Fails == 0
		out = append(out, k)
	}
	return out, nil
}

// writeProfileOutputs writes profile.pb.gz, summary.json, annotated.txt.
func writeProfileOutputs(res *prof.Result, dir string) error {
	pf, err := os.Create(filepath.Join(dir, "profile.pb.gz"))
	if err != nil {
		return err
	}
	if err := res.WritePprof(pf); err != nil {
		pf.Close()
		return err
	}
	pf.Close()
	af, err := os.Create(filepath.Join(dir, "annotated.txt"))
	if err != nil {
		return err
	}
	res.Annotate(af, 60)
	af.Close()
	b, _ := json.MarshalIndent(res.Summarize(nil, false, false), "", "  ")
	return os.WriteFile(filepath.Join(dir, "summary.json"), append(b, '\n'), 0o644)
}

func benchMarkdown(r *BenchmarkReport) string {
	var sb strings.Builder
	sb.WriteString("# apple2-lab benchmark (profiler)\n\n")
	fmt.Fprintf(&sb, "Generated %s. Cycle source: %s.\n\n", r.Time.Format(time.RFC3339), r.Source)
	sb.WriteString("`net` subtracts the same build's `null` kernel (call + probe floor). `fn` = kernel function bytes; `exec` = bytes of sized functions executed in the window beyond the null kernel's (kernel + compiler helpers; cc65 runtime labels are unsized and not counted, so cc65 `exec` is a lower bound).\n\n")
	sb.WriteString("| kernel | impl | toolchain | cycles | net | insns | cyc/insn | hw stack | sw stack | fn bytes | exec bytes | correct |\n|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|\n")
	for _, k := range r.Kernels {
		cpi := 0.0
		if k.Insns > 0 {
			cpi = float64(k.Cycles) / float64(k.Insns)
		}
		ok := "yes"
		if !k.Correct {
			ok = "**NO**"
		}
		fmt.Fprintf(&sb, "| %s | %s | %s | %d | %d | %d | %.2f | %d | %d | %d | %d | %s |\n", k.Kernel, k.Impl, k.Toolchain,
			k.Cycles, k.NetCycles, k.Insns, cpi, k.HWStack, k.SWStack, k.FnBytes, k.ExecBytes, ok)
	}
	sb.WriteString("\n## Where the cycles go (top functions per kernel)\n\n")
	for _, k := range r.Kernels {
		var parts []string
		for i, t := range k.Top {
			if i == 4 {
				break
			}
			parts = append(parts, fmt.Sprintf("%s %.0f%%", t.Name, float64(t.Cycles)*100/float64(max(k.Cycles, 1))))
		}
		fmt.Fprintf(&sb, "- **%s/%s (%s)**: %s\n", k.Kernel, k.Impl, k.Toolchain, strings.Join(parts, ", "))
	}
	if len(r.Errors) > 0 {
		sb.WriteString("\n## Errors\n\n")
		for _, e := range r.Errors {
			fmt.Fprintf(&sb, "- %s\n", e)
		}
	}
	return sb.String()
}

// Regression thresholds for CI (benchmarks/thresholds.json). Emulated
// cycles are primary; a regression must exceed both the percentage and the
// absolute floor.
type benchThresholds struct {
	CyclesPct  float64 `json:"cycles_pct"`
	MinCycles  uint64  `json:"min_cycles"`
	InsnsPct   float64 `json:"instructions_pct"` // 0 = not checked
	StackBytes int     `json:"stack_bytes"`      // allowed hw stack growth
	SizeBytes  int     `json:"fn_bytes"`         // allowed kernel size growth; <0 = not checked
}

func runBenchDiff(basePath, newPath, thPath string) int {
	var a, b BenchmarkReport
	var t benchThresholds
	for _, x := range []struct {
		path string
		v    any
	}{{basePath, &a}, {newPath, &b}, {thPath, &t}} {
		raw, err := os.ReadFile(x.path)
		if err == nil {
			err = json.Unmarshal(raw, x.v)
		}
		if err != nil {
			fmt.Fprintln(os.Stderr, x.path+":", err)
			return 2
		}
	}
	key := func(k KernelResult) string { return k.Kernel + "/" + k.Impl + "/" + k.Toolchain }
	base := map[string]KernelResult{}
	for _, k := range a.Kernels {
		base[key(k)] = k
	}
	fails := 0
	fmt.Printf("%-24s %10s %10s %8s  %s\n", "kernel", "base", "new", "delta", "checks")
	for _, k := range b.Kernels {
		o, ok := base[key(k)]
		if !ok {
			fmt.Printf("%-24s %10s %10d %8s  new kernel\n", key(k), "-", k.Cycles, "")
			continue
		}
		var why []string
		d := float64(k.Cycles)/float64(max(o.Cycles, 1))*100 - 100
		if k.Cycles > o.Cycles && k.Cycles-o.Cycles >= t.MinCycles && d > t.CyclesPct {
			why = append(why, fmt.Sprintf("cycles +%.2f%% > %.2f%%", d, t.CyclesPct))
		}
		if t.InsnsPct > 0 {
			di := float64(k.Insns)/float64(max(o.Insns, 1))*100 - 100
			if di > t.InsnsPct {
				why = append(why, fmt.Sprintf("instructions +%.2f%%", di))
			}
		}
		if k.HWStack-o.HWStack > t.StackBytes {
			why = append(why, fmt.Sprintf("hw stack %d -> %d", o.HWStack, k.HWStack))
		}
		if t.SizeBytes >= 0 && k.FnBytes-o.FnBytes > t.SizeBytes {
			why = append(why, fmt.Sprintf("fn bytes %d -> %d", o.FnBytes, k.FnBytes))
		}
		if !k.Correct {
			why = append(why, "INCORRECT")
		}
		mark := "ok"
		if len(why) > 0 {
			mark = "REGRESSION: " + strings.Join(why, "; ")
			fails++
		}
		fmt.Printf("%-24s %10d %10d %+7.2f%%  %s\n", key(k), o.Cycles, k.Cycles, d, mark)
	}
	for kk := range base {
		found := false
		for _, k := range b.Kernels {
			found = found || key(k) == kk
		}
		if !found {
			fmt.Printf("%-24s missing from new results\n", kk)
			fails++
		}
	}
	if fails > 0 {
		fmt.Printf("%d regression(s)\n", fails)
		return 1
	}
	fmt.Println("no regressions over threshold")
	return 0
}
