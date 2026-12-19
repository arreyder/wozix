package main

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"apple2-lab/internal/emu"
	"apple2-lab/internal/prof"
)

// Symbols and image for profiling an emu case (repo-relative paths).
type profTarget struct {
	Syms   string
	SymCtx string // memory context for Syms (default "main"; "aux.b*" for maux processes)
	Base   string // emu case providing disk/env (default: the target's own name)
	Keys   string // override the case's typed keys
	Post   int    // override A2_POST_FRAMES
	Frames int    // override the case's frame count
	Image  string // for coverage; AppleSingle or raw SYS at $2000
	Start  string // default A2_PROFILE_START
	Stop   string // default A2_PROFILE_STOP
	// LC marks a Language Card image sharing the crt0-lc prologue: msh and
	// awk collide on the default 16-byte entry signature (A2-131), so the
	// automatic signature extends past it. No baked-in program bytes.
	LC bool
}

// entrySigLen is the default automatic entry-signature length; LC images
// extend past the shared 16-byte prologue. 20 bytes separates every
// registered LC pair on the known inputs (msh vs awk differ at byte 16).
const (
	entrySigLen   = 16
	lcEntrySigLen = 20
)

// entryStart derives the automatic entry signature from loaded image bytes.
// Explicit start strings never reach here.
func entryStart(t profTarget, im *prof.Image) string {
	n := entrySigLen
	if t.LC {
		n = lcEntrySigLen
	}
	return fmt.Sprintf("entry:%04X:%X", im.Base, im.Data[:min(n, len(im.Data))])
}

// entryBankWildcard is the only SymCtx rewritten to an observed bank.
const entryBankWildcard = "aux.b*"

// idleBank is the RAMWorks bank the harness leaves selected while idle; an
// entry snapshot showing it means the start trigger missed the app.
const idleBank = 0x02

// entryBankCtx scopes a wildcarded aux-bank symbol context to the bank in
// the trace's initial entry snapshot. Only the first snapshot counts; later
// bank switches are lifecycle, not entry. A missing, unparseable, or idle
// bank value is an error so output never silently claims a scoped bank.
func entryBankCtx(tracePath string) (string, error) {
	f, err := os.Open(tracePath)
	if err != nil {
		return "", err
	}
	defer f.Close()
	rd := prof.NewReader(f)
	for {
		rec, err := rd.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return "", err
		}
		if rec.Snapshot == "" {
			continue
		}
		if !strings.Contains(rec.Snapshot, "rwbank=") {
			return "", fmt.Errorf("entry snapshot has no rwbank field")
		}
		var ms prof.MemState
		if err := ms.ApplySnapshot(rec.Snapshot); err != nil {
			return "", fmt.Errorf("bad entry snapshot: %w", err)
		}
		if ms.RWBank == idleBank {
			return "", fmt.Errorf("entry snapshot shows idle bank %02X: start trigger may have missed the app", ms.RWBank)
		}
		return fmt.Sprintf("aux.b%02X", ms.RWBank), nil
	}
	return "", fmt.Errorf("no entry snapshot in trace (need snapshot events for bank-scoped symbols)")
}

var profTargets = map[string]profTarget{
	"hello-asm":  {Syms: "build/bin/asm/hello.dbg", Image: "build/bin/asm/hello.sys"},
	"hello-cc65": {Syms: "build/bin/cc65/hello.dbg", Image: "build/bin/cc65/hello.as"},
	"hello-llvm": {Syms: "build/bin/llvm/hello.sys.elf", Image: "build/bin/llvm/hello.sys"},
	"text80":     {Syms: "build/bin/asm/text80.dbg", Image: "build/bin/asm/text80.sys"},
	"hgr":        {Syms: "build/bin/asm/hgr.dbg", Image: "build/bin/asm/hgr.sys"},
	"dhgr":       {Syms: "build/bin/asm/dhgr.dbg", Image: "build/bin/asm/dhgr.sys"},
	"bankprobe":  {Syms: "build/bin/asm/bankprobe.dbg", Image: "build/bin/asm/bankprobe.sys"},
	"bench-cc65": {Syms: "build/bin/cc65/bench.dbg", Image: "build/bin/cc65/bench.as", Start: "mark"},
	"bench-llvm": {Syms: "build/bin/llvm/bench.sys.elf", Image: "build/bin/llvm/bench.sys", Start: "mark"},
	"proftest":   {Syms: "build/bin/asm/proftest.dbg", Image: "build/bin/asm/proftest.sys", Start: "mark", Stop: "mark:2"},
	// a maux process: CHELLO (cc65) from the SDK image, in whatever bank it
	// gets; the trace includes the maux kernel and every other process
	"maux-chello": {Base: "maux-sdk", Syms: "build/bin/maux/chello.dbg", SymCtx: "aux.b*",
		Image: "build/bin/maux/chello.bin@0800", Keys: "chello One two\r", Post: 300, Frames: 1, Stop: "end"},
	// bsort (LLVM-MOS) sorting 1200 lines through the data pool
	"maux-bsort": {Syms: "build/bin/maux-llvm/bsort.bin.elf", SymCtx: "aux.b*",
		Image: "build/bin/maux-llvm/bsort.bin@0800", Stop: "end"},
	// sbase sha256sum (LLVM-MOS port) hashing a 4 KiB file
	"maux-sha256sum": {Base: "maux-ports", Syms: "build/bin/ports/sha256sum.bin.elf", SymCtx: "aux.b*",
		Image: "build/bin/ports/sha256sum.bin@0800", Stop: "end"},
	// rgrep ERE matching 120 lines (LLVM-MOS vs cc65)
	"maux-rgrep-llvm": {Base: "maux-bsort", Syms: "build/bin/maux-llvm/rgrep.bin.elf", SymCtx: "aux.b*",
		Image: "build/bin/maux-llvm/rgrep.bin@0800", Keys: "head -n 120 /tmp/w1 > /tmp/w2; lrgrep -E '^[a-f].*e$' /tmp/w2 > /tmp/rgout\r", Post: 900, Frames: 3600, Stop: "end"},
	"maux-rgrep-cc65": {Base: "maux-bsort", Syms: "build/bin/maux/rgrep.dbg", SymCtx: "aux.b*",
		Image: "build/bin/maux/rgrep.bin@0800", Keys: "head -n 120 /tmp/w1 > /tmp/w2; rgrep -E '^[a-f].*e$' /tmp/w2 > /tmp/rgout\r", Post: 900, Frames: 3600, Stop: "end"},
	// awk bytecode VM + associative array aggregation over piped input
	"maux-awk": {Base: "maux-msh", Syms: "build/bin/maux-llvm/awk.bin.elf", SymCtx: "aux.b*",
		Image: "build/bin/maux-llvm/awk.bin@0800", Keys: "seq 1 60 | awk '{s+=$1; c[$1%7]++} END{print s, c[0]}'\r", Post: 480, Frames: 2600, Stop: "end", LC: true},
	// msh spawning a 4-stage concurrent pipeline (seq | tac | rev | wc -l)
	"maux-pipe-msh": {Base: "maux-msh", Syms: "build/bin/maux-llvm/msh.bin.elf", SymCtx: "aux.b*",
		Image: "build/bin/maux-llvm/msh.bin@0800", Keys: "msh -c \"seq 1 80 | tac | rev | wc -l\"\r", Post: 480, Frames: 2600, Stop: "end", LC: true},
	// Native editors head-to-head: stock 65C02 assembly vi vs C evi creating/editing/saving hello.c
	"maux-vi-edit": {Base: "maux-msh", SymCtx: "aux.b*",
		Image: "third_party/src/maux-patched/build/vi.bin@0800",
		Keys:  "vi /tmp/edprof.c\r{w:180}i#include <stdio.h>\rint main(void){\r  printf(\"Hi\\n\");\r  return 0;\r}\x1b:%s/Hi/OK/g\r:wq\r", Post: 480, Frames: 2600, Stop: "end"},
	"maux-evi-edit": {Base: "maux-msh", Syms: "build/bin/maux-llvm/evi.bin.elf", SymCtx: "aux.b*",
		Image: "build/bin/maux-llvm/evi.bin@0800",
		Keys:  "evi /tmp/edprof.c\r{w:180}i#include <stdio.h>\rint main(void){\r  printf(\"Hi\\n\");\r  return 0;\r}\x1b:%s/Hi/OK/g\r:wq\r", Post: 480, Frames: 2600, Stop: "end"},
}

// Programs without symbols (maux, a2osx, ...) still profile: functions are
// then named by memory context and page (main:$2D00, lc.main:$E600, ...).

func runProfile(name, start, stop, mem string, coverage bool) int {
	t := profTargets[name]
	caseName := name
	if t.Base != "" {
		caseName = t.Base
	}
	var c *emuCase
	for i := range emuCases {
		if emuCases[i].Name == caseName {
			cc := emuCases[i]
			c = &cc
		}
	}
	if c == nil || c.Monitor {
		var names []string
		for _, e := range emuCases {
			if !e.Monitor {
				names = append(names, e.Name)
			}
		}
		fmt.Fprintf(os.Stderr, "profile: unknown or unsupported case %q; one of: %s\n", name, strings.Join(names, " "))
		return 2
	}
	if !emu.ROMsInstalled(root) {
		fmt.Println("BLOCKED profile:", emu.ErrNoROMs)
		return 3
	}
	if c != nil && t.Keys != "" {
		c.Keys = t.Keys
	}
	if c != nil && t.Frames > 0 {
		c.Frames = t.Frames
	}
	if c != nil && t.Post > 0 {
		var env []string
		for _, e := range c.Env {
			if !strings.HasPrefix(e, "A2_POST_FRAMES=") {
				env = append(env, e)
			}
		}
		c.Env = append(env, fmt.Sprintf("A2_POST_FRAMES=%d", t.Post))
	}
	if start == "" {
		start = t.Start
	}
	autoEntry := false
	if (start == "" || start == "entry") && t.Image != "" {
		im, err := loadProfImage(t.Image)
		if err != nil {
			fmt.Fprintln(os.Stderr, "profile:", err)
			return 1
		}
		start = entryStart(t, im)
		autoEntry = true
	}
	if start == "" || start == "entry" {
		start = "boot"
	}
	if stop == "" {
		stop = t.Stop
	}
	if stop == "" {
		stop = "done"
	}
	outRel := filepath.Join("build", "prof", name)
	os.MkdirAll(p(outRel), 0o755)
	traceRel := filepath.Join(outRel, "trace")
	os.Remove(p(traceRel))
	img := c.Disk
	if img == "" {
		img = filepath.Join("build", "disks", caseName+".po")
	}
	if !filepath.IsAbs(img) {
		img = p(img)
	}
	env := append(append([]string{}, c.Env...), "A2_PROFILE="+traceRel, "A2_PROFILE_START="+start,
		"A2_PROFILE_STOP="+stop, "A2_PROFILE_MEM="+mem)
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Minute)
	defer cancel()
	t0 := time.Now()
	r, err := emu.Run(ctx, emu.Options{Root: root, Image: img, OutDir: p("build", "emu", "prof-"+name),
		Frames: c.Frames, Profile: c.Profile, RomPath: c.RomPath, Env: env, Keys: c.Keys})
	if err != nil {
		fmt.Fprintln(os.Stderr, "profile:", err)
		return 1
	}
	st := prof.NewSymtab()
	if t.Syms != "" {
		ctx := t.SymCtx
		if ctx == "" {
			ctx = "main"
		}
		if autoEntry && ctx == entryBankWildcard {
			var err error
			if ctx, err = entryBankCtx(p(traceRel)); err != nil {
				fmt.Fprintln(os.Stderr, "profile:", err)
				return 1
			}
		}
		if _, err := st.Load(ctx, p(t.Syms)); err != nil {
			fmt.Fprintln(os.Stderr, "profile: symbols:", err)
			return 1
		}
	}
	f, err := os.Open(p(traceRel))
	if err != nil {
		fmt.Fprintln(os.Stderr, "profile: no trace (did the start condition trigger?):", err)
		return 1
	}
	res, err := prof.Run(f, prof.Options{Syms: st})
	f.Close()
	if err != nil {
		fmt.Fprintln(os.Stderr, "profile:", err)
		return 1
	}
	if res.Insns == 0 {
		fmt.Fprintln(os.Stderr, "profile: trace is empty (start condition never triggered?)")
		return 1
	}
	if err := writeProfileOutputs(res, p(outRel)); err != nil {
		fmt.Fprintln(os.Stderr, "profile:", err)
		return 1
	}
	var image *prof.Image
	if coverage || t.Image != "" {
		if t.Image == "" {
			fmt.Fprintln(os.Stderr, "profile: no image registered for coverage of", name)
			return 1
		}
		if image, err = loadProfImage(t.Image); err != nil {
			fmt.Fprintln(os.Stderr, "profile:", err)
			return 1
		}
	}
	sum := res.Summarize(image, mem != "io", mem == "all")
	b, _ := json.MarshalIndent(sum, "", "  ")
	os.WriteFile(p(outRel, "summary.json"), append(b, '\n'), 0o644)
	fmt.Printf("%s: %d cycles, %d instructions, %d interrupts, stack %d bytes, run %s (complete=%v)\n",
		name, sum.Cycles, sum.Insns, sum.IRQs, sum.StackBytesUsed, time.Since(t0).Round(time.Second), r.Complete)
	for c, v := range sum.ByClass {
		fmt.Printf("  %-11s %10d cycles (%5.1f%%)\n", c, v.Cycles, float64(v.Cycles)*100/float64(max(sum.Cycles, 1)))
	}
	for i, fn := range sum.Functions {
		if i == 12 {
			break
		}
		fmt.Printf("  %-30s flat %9d  cum %9d  calls %d\n", fn.Name, fn.Flat, fn.Cum, fn.Calls)
	}
	if coverage {
		fmt.Println("coverage (main-context symbols in the program image):")
		tot, ex := 0, 0
		for _, c := range sum.Coverage {
			tot += c.Insns
			ex += c.Executed
			fmt.Printf("  %-30s %3d/%3d %5.1f%%\n", c.Name, c.Executed, c.Insns, c.Percent)
		}
		if tot > 0 {
			fmt.Printf("  %-30s %3d/%3d %5.1f%%\n", "TOTAL", ex, tot, float64(ex)*100/float64(tot))
		}
	}
	fmt.Printf("outputs: %s/{profile.pb.gz,summary.json,annotated.txt}\n", outRel)
	fmt.Printf("view: go tool pprof -top %s/profile.pb.gz   (or -http=: for a flame graph)\n", outRel)
	return 0
}

// loadProfImage reads "path" (SYS at $2000 / AppleSingle) or "path@HEX".
func loadProfImage(spec string) (*prof.Image, error) {
	path, at, ok := strings.Cut(spec, "@")
	base := uint64(0x2000)
	if ok {
		var err error
		if base, err = strconv.ParseUint(at, 16, 16); err != nil {
			return nil, fmt.Errorf("image %q: %w", spec, err)
		}
	}
	return prof.LoadImage(p(path), uint16(base))
}
