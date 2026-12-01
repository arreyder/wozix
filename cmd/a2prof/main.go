// Command a2prof turns an A2_PROFILE trace (emulator/mame/harness.lua) into
// a pprof profile, a JSON summary and annotated assembly.
//
//	a2prof -trace T [-sym main=prog.lbl] [-sym aux.b03=x.elf] [-image prog.sys@2000]
//	       [-pprof out.pb.gz] [-json out.json] [-annotate out.txt] [-mem io|zp|all]
//	a2prof diff -base a.json -new b.json [-thresholds t.json]
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"strconv"
	"strings"

	"apple2-lab/internal/prof"
)

type multi []string

func (m *multi) String() string     { return strings.Join(*m, ",") }
func (m *multi) Set(v string) error { *m = append(*m, v); return nil }

func main() {
	if len(os.Args) > 1 && os.Args[1] == "diff" {
		os.Exit(diffMain(os.Args[2:]))
	}
	var syms multi
	trace := flag.String("trace", "", "trace file written by A2_PROFILE")
	flag.Var(&syms, "sym", "ctx=path symbols (ld65 -Ln labels, or .elf); ctx defaults to main")
	image := flag.String("image", "", "path@hexaddr of the loaded binary, for coverage")
	pp := flag.String("pprof", "", "write gzipped pprof protobuf")
	js := flag.String("json", "", "write JSON summary (- = stdout)")
	ann := flag.String("annotate", "", "write annotated assembly")
	annN := flag.Int("annotate-funcs", 40, "functions in annotated output")
	mem := flag.String("mem", "io", "what the capture watched: io, zp or all")
	cpu := flag.String("cpu", "65C02", "trace CPU model (65C02 or 6502)")
	rules := flag.String("rules", "", "JSON file with accounting rules (default: ProDOS app)")
	flag.Parse()
	if *trace == "" {
		flag.Usage()
		os.Exit(2)
	}
	if *cpu != "6502" && *cpu != "65C02" {
		fmt.Fprintln(os.Stderr, "a2prof: unsupported CPU model")
		os.Exit(2)
	}
	if err := run(*cpu, *trace, syms, *image, *pp, *js, *ann, *annN, *mem, *rules); err != nil {
		fmt.Fprintln(os.Stderr, "a2prof:", err)
		os.Exit(1)
	}
}

func run(cpu, trace string, syms []string, image, pp, js, ann string, annN int, mem, rulesPath string) error {
	st := prof.NewSymtab()
	for _, s := range syms {
		ctx, path, ok := strings.Cut(s, "=")
		if !ok {
			ctx, path = "main", s
		}
		if _, err := st.Load(ctx, path); err != nil {
			return fmt.Errorf("symbols %s: %w", s, err)
		}
	}
	o := prof.Options{CPU: cpu, Syms: st}
	if rulesPath != "" {
		b, err := os.ReadFile(rulesPath)
		if err != nil {
			return err
		}
		if err := json.Unmarshal(b, &o.Rules); err != nil {
			return fmt.Errorf("%s: %w", rulesPath, err)
		}
	}
	var img *prof.Image
	if image != "" {
		path, at, ok := strings.Cut(image, "@")
		base, err := strconv.ParseUint(at, 16, 16)
		if !ok || err != nil {
			return fmt.Errorf("-image wants path@hexaddr")
		}
		b, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		img = &prof.Image{Base: uint16(base), Data: b}
	}
	f, err := os.Open(trace)
	if err != nil {
		return err
	}
	defer f.Close()
	res, err := prof.Run(f, o)
	if err != nil {
		return err
	}
	if res.Insns == 0 {
		return fmt.Errorf("%s: no instructions traced", trace)
	}
	if pp != "" {
		out, err := os.Create(pp)
		if err != nil {
			return err
		}
		if err := res.WritePprof(out); err != nil {
			return err
		}
		if err := out.Close(); err != nil {
			return err
		}
	}
	if ann != "" {
		out, err := os.Create(ann)
		if err != nil {
			return err
		}
		res.Annotate(out, annN)
		if err := out.Close(); err != nil {
			return err
		}
	}
	sum := res.Summarize(img, mem == "zp" || mem == "all", mem == "all")
	if js != "" {
		b, _ := json.MarshalIndent(sum, "", "  ")
		b = append(b, '\n')
		if js == "-" {
			_, err = os.Stdout.Write(b)
			return err
		}
		return os.WriteFile(js, b, 0o644)
	}
	fmt.Printf("%d cycles, %d instructions, %d interrupts\n", sum.Cycles, sum.Insns, sum.IRQs)
	for c, v := range sum.ByClass {
		fmt.Printf("  %-11s %10d cycles %9d insns\n", c, v.Cycles, v.Insns)
	}
	for i, fn := range sum.Functions {
		if i == 15 {
			break
		}
		fmt.Printf("  %-28s flat %9d  cum %9d  calls %d\n", fn.Name, fn.Flat, fn.Cum, fn.Calls)
	}
	return nil
}
