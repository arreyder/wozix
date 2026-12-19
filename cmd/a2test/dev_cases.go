package main

import (
	"context"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strings"
	"time"

	"apple2-lab/internal/ccsvc"
	"apple2-lab/internal/emu"
	"apple2-lab/internal/netgw"
	"apple2-lab/internal/prodos"
	"apple2-lab/internal/prof"
)

func mauxSDKPollCase(kernel, expected string) emuCase {
	return emuCase{
		Name: "maux-sdk-poll-" + kernel, Frames: 5400,
		Disk: "build/disks/maux-poll-" + kernel + ".po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=2100"},
		Keys: "cpoll; echo POLL-CC=$?\r{w:1800}lcpoll; echo POLL-LLVM=$?\r",
		Post: func(r *emu.Result) []string {
			var bad []string
			text := r.ScreenText()
			for _, want := range []string{"CPOLL cc65 " + expected, "CPOLL llvm " + expected, "POLL-CC=0", "POLL-LLVM=0"} {
				if !strings.Contains(text, want) {
					bad = append(bad, fmt.Sprintf("screen lacks %q", want))
				}
			}
			if strings.Contains(text, "FAIL") {
				bad = append(bad, "poll probe printed a failure marker")
			}
			return bad
		},
	}
}

// startA2CCFixture runs the real Linux cross-compilation service (ccsvc) on a
// loopback TCP socket bridged into MAME's emulated 6551 SSC via a2netgw.
func startA2CCFixture(ctx context.Context, o *emu.Options) (*tcpFixture, error) {
	// One fresh cache per run: cases run concurrently (emu -j), and a shared
	// cache let one case's compile turn another's expected miss into a hit.
	// (Not inside o.OutDir: the emulator run recreates that directory.)
	if o.OutDir == "" {
		return nil, fmt.Errorf("a2cc fixture: no output directory to name its cache")
	}
	cacheDir := p("build", "a2cc-e2e-cache", filepath.Base(o.OutDir))
	_ = os.RemoveAll(cacheDir)
	svc, err := ccsvc.New(ccsvc.Config{
		Root:     root,
		CacheDir: cacheDir,
		Timeout:  30 * time.Second,
		MaxJobs:  2,
	})
	if err != nil {
		return nil, err
	}
	ccLis, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		return nil, err
	}
	var trace *fileStdioTrace
	if filepath.Base(o.OutDir) == "maux-dev-e2e-file-stdio" {
		trace, err = newFileStdioTrace(p("build", "a2-066", "transport-trace.log"))
		if err != nil {
			ccLis.Close()
			return nil, err
		}
		trace.event("fixture_start")
		ccLis = fileStdioListener{Listener: ccLis, trace: trace}
	}
	go svc.Serve(ctx, ccLis)

	gwLis, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		ccLis.Close()
		return nil, err
	}
	g := netgw.New(netgw.Config{
		Policy:  netgw.Policy{Allow: []netgw.Rule{tcpRule(ccLis)}},
		BufSize: 256,
		OutSize: 128,
	})
	go func() {
		c, err := gwLis.Accept()
		if err == nil {
			if trace != nil {
				trace.event("gateway_serial_accept")
			}
			stop := context.AfterFunc(ctx, func() {
				if trace != nil {
					trace.event("context_cancel_close_serial err=%v stats=%+v", ctx.Err(), g.Stats())
				}
				c.Close()
			})
			g.Serve(c)
			if trace != nil {
				trace.event("gateway_serve_return stats=%+v", g.Stats())
			}
			stop()
		}
	}()
	useSerialFixture(o, gwLis)
	o.Seconds = 950
	o.Keys = strings.ReplaceAll(o.Keys, "@A2CC@", tcpURL(ccLis))
	return &tcpFixture{
		stats: g.Stats,
		check: func(s netgw.Stats) []string {
			st := svc.Stats()
			var bad []string
			if st.Compiles < 3 {
				bad = append(bad, fmt.Sprintf("expected >=3 compiles on a2cc, got %+v", st))
			}
			if st.CacheHits < 1 {
				bad = append(bad, fmt.Sprintf("expected >=1 cache hit on a2cc, got %+v", st))
			}
			if st.Failures < 1 {
				bad = append(bad, fmt.Sprintf("expected >=1 compile error check on a2cc, got %+v", st))
			}
			if st.Rejected != 0 {
				bad = append(bad, fmt.Sprintf("unexpected rejected requests: %+v", st))
			}
			if s.BytesFromApple == 0 || s.BytesToApple == 0 {
				bad = append(bad, fmt.Sprintf("no TCP traffic observed: %+v", s))
			}
			return bad
		},
		stop: func() {
			if trace != nil {
				trace.event("fixture_stop stats=%+v", g.Stats())
			}
			gwLis.Close()
			g.Close()
			ccLis.Close()
		},
	}, nil
}

func readDiskText(disk *prodos.Image, files []prodos.Entry, path string) (string, bool) {
	want := strings.ToUpper(strings.TrimPrefix(path, "/"))
	for _, f := range files {
		if strings.ToUpper(f.Path) == want {
			b, err := disk.ReadFile(f)
			if err != nil {
				return "", false
			}
			s, _ := mauxText(b)
			return s, true
		}
	}
	return "", false
}

func checkDevE2E(r *emu.Result) []string {
	data, err := os.ReadFile(filepath.Join(r.OutDir, "disk.hdv"))
	if err != nil {
		return []string{err.Error()}
	}
	disk := &prodos.Image{Data: data}
	files, err := disk.Walk()
	if err != nil {
		return []string{err.Error()}
	}
	var bad []string
	checkEq := func(path, want string) {
		got, ok := readDiskText(disk, files, path)
		if !ok {
			bad = append(bad, "missing "+path)
			return
		}
		if strings.TrimSpace(got) != strings.TrimSpace(want) {
			bad = append(bad, fmt.Sprintf("%s=%q, want %q", path, got, want))
		}
	}
	checkSub := func(path, sub string) {
		got, ok := readDiskText(disk, files, path)
		if !ok {
			bad = append(bad, "missing "+path)
			return
		}
		if !strings.Contains(got, sub) {
			bad = append(bad, fmt.Sprintf("%s=%q lacks %q", path, got, sub))
		}
	}

	// 1. Native editors created/edited valid C sources on ProDOS.
	checkSub("TMP/V.C", "vi ok")
	checkSub("TMP/H.C", "Hello, Apple IIe!")

	// 2. Compiled binaries executed natively on the emulated 65C02!
	checkEq("TMP/O1", "Hello, world!")
	checkEq("TMP/O2", "Hello, world!")
	checkEq("TMP/O3", "Hello, Apple IIe!")
	checkEq("TMP/MO", "Hello, Apple IIe!")

	// 3. Verify cache miss -> cache hit (same BuildID) -> invalidation after edit.
	log1, ok1 := readDiskText(disk, files, "TMP/L1")
	log2, ok2 := readDiskText(disk, files, "TMP/L2")
	log3, ok3 := readDiskText(disk, files, "TMP/L3")
	log4, ok4 := readDiskText(disk, files, "TMP/L4")
	if !ok1 || !ok2 || !ok3 || !ok4 {
		bad = append(bad, "missing one of TMP/L1..L4")
	} else {
		reID := regexp.MustCompile(`\[([0-9a-f]{16}) `)
		m1 := reID.FindStringSubmatch(log1)
		m2 := reID.FindStringSubmatch(log2)
		m3 := reID.FindStringSubmatch(log3)
		m4 := reID.FindStringSubmatch(log4)
		if !strings.Contains(log1, "cc65") || !strings.Contains(log1, "cache=miss") {
			bad = append(bad, "L1 expected cc65 cache=miss: "+log1)
		}
		if !strings.Contains(log2, "llvm-mos") || !strings.Contains(log2, "cache=miss") {
			bad = append(bad, "L2 expected llvm-mos cache=miss: "+log2)
		}
		if len(m1) == 2 && len(m2) == 2 && m1[1] == m2[1] {
			bad = append(bad, "cc65 and llvm-mos produced identical BuildID")
		}
		if !strings.Contains(log3, "cc65") || !strings.Contains(log3, "cache=hit") {
			bad = append(bad, "L3 expected cc65 cache=hit: "+log3)
		}
		if len(m1) == 2 && len(m3) == 2 && m1[1] != m3[1] {
			bad = append(bad, fmt.Sprintf("cache hit BuildID changed: %s vs %s", m1[1], m3[1]))
		}
		if !strings.Contains(log4, "cc65") || !strings.Contains(log4, "cache=miss") {
			bad = append(bad, "L4 expected cc65 cache=miss after edit: "+log4)
		}
		if len(m1) == 2 && len(m4) == 2 && m1[1] == m4[1] {
			bad = append(bad, "BuildID did not change after editing h.c")
		}
	}

	// 4. Verify syntax error returned diagnostics + nonzero exit and no output bin.
	checkSub("TMP/BE", "b.c")
	checkSub("TMP/BE", "nope")
	checkEq("TMP/BR", "1")
	if _, exists := readDiskText(disk, files, "TMP/B"); exists {
		bad = append(bad, "TMP/B should not exist after compile failure")
	}
	return bad
}

// profileLinkRecord associates a deterministic MAME profile with an a2cc BuildID.
type profileLinkRecord struct {
	BuildID         string             `json:"build_id"`
	Compiler        string             `json:"compiler"`
	CompilerVersion string             `json:"compiler_version"`
	Opt             string             `json:"opt"`
	SDKHash         string             `json:"sdk_hash"`
	Sources         []ccsvc.SourceFile `json:"sources"`
	BinarySHA256    string             `json:"binary_sha256"`
	RawSize         int                `json:"raw_size"`
	ZX02Size        int                `json:"zx02_size"`
	CompileMS       int64              `json:"compile_ms"`
	SymbolFile      string             `json:"symbol_file"`
	TotalCycles     uint64             `json:"total_cycles"`
	ActiveCycles    uint64             `json:"active_cycles"`
	ActiveSeconds   float64            `json:"active_seconds"`
	TotalInsns      uint64             `json:"total_insns"`
	CPI             float64            `json:"cpi"`
	MaxStackBytes   int                `json:"max_stack_bytes"`
	OutputLine      string             `json:"output_line"`
	TopFunctions    []prof.FuncStat    `json:"top_functions"`
}

// runProfileBuild compiles srcPath with BOTH cc65 and llvm-mos via ccsvc,
// profiles both resulting binaries in MAME 0.285 using the cached symbol files,
// and saves profile-link.json under each BuildID in build/a2cc-prof-cache.
func runProfileBuild(srcPath, opt string) int {
	if !emu.ROMsInstalled(root) {
		fmt.Println("BLOCKED profile-build:", emu.ErrNoROMs)
		return 3
	}
	if srcPath == "" {
		srcPath = "benchmarks/workloads/prime_cc.c"
	}
	if opt == "" {
		opt = "-O2"
	}
	srcBytes, err := os.ReadFile(p(srcPath))
	if err != nil {
		fmt.Fprintln(os.Stderr, "profile-build:", err)
		return 1
	}
	cacheDir := p("build", "a2cc-prof-cache")
	svc, err := ccsvc.New(ccsvc.Config{Root: root, CacheDir: cacheDir, Timeout: 30 * time.Second})
	if err != nil {
		fmt.Fprintln(os.Stderr, "profile-build:", err)
		return 1
	}
	acx := p("toolchains", ".install", "bin", "acx")
	baseDisk := p("build", "disks", "maux-unix.po")

	var recs []profileLinkRecord
	for _, compiler := range []string{"cc65", "llvm-mos"} {
		req := &ccsvc.Request{
			Compiler: compiler,
			Opt:      opt,
			Out:      "benchrun",
			Compress: "zx02",
			WantMap:  true,
			Files:    []ccsvc.SourceFile{{Name: filepath.Base(srcPath), Content: srcBytes}},
		}
		resp := svc.Build(context.Background(), req)
		if resp.ExitCode != 0 {
			fmt.Fprintf(os.Stderr, "profile-build (%s) failed:\n%s\n", compiler, resp.Diagnostics)
			return 1
		}
		meta, err := ccsvc.LoadBuildMeta(cacheDir, resp.BuildID)
		if err != nil {
			fmt.Fprintln(os.Stderr, "profile-build meta:", err)
			return 1
		}
		entryDir := filepath.Join(cacheDir, resp.BuildID)
		binPath := filepath.Join(entryDir, "output.bin")
		symPath := filepath.Join(entryDir, meta.SymbolFile)

		// Stage compiled binary onto a fresh copy of maux-unix.po as /BIN/BENCHRUN.
		workDir := p("build", "emu", "prof-build-"+compiler)
		diskPath := p("build", "emu", "prof-build-"+compiler+".po")
		_ = os.MkdirAll(filepath.Dir(diskPath), 0o755)
		baseBytes, err := os.ReadFile(baseDisk)
		if err != nil {
			fmt.Fprintln(os.Stderr, "profile-build read base disk:", err)
			return 1
		}
		if err := os.WriteFile(diskPath, baseBytes, 0o644); err != nil {
			fmt.Fprintln(os.Stderr, "profile-build write disk:", err)
			return 1
		}
		cmd := exec.Command(acx, "import", "-d", diskPath, "--raw", "-t", "BIN", "-a", "0x0800", "--dir=BIN", "-n", "BENCHRUN", binPath)
		if out, err := cmd.CombinedOutput(); err != nil {
			fmt.Fprintf(os.Stderr, "acx import failed: %v: %s\n", err, out)
			return 1
		}

		// Entry-triggered deterministic MAME 0.285 profile.
		im, err := prof.LoadImage(binPath, 0x0800)
		if err != nil {
			fmt.Fprintln(os.Stderr, "LoadImage:", err)
			return 1
		}
		startCond := fmt.Sprintf("entry:%04X:%X", im.Base, im.Data[:min(16, len(im.Data))])
		outRel := filepath.Join("build", "prof", "build-"+compiler)
		_ = os.MkdirAll(p(outRel), 0o755)
		traceRel := filepath.Join(outRel, "trace")
		_ = os.Remove(p(traceRel))

		env := []string{
			"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=600",
			"A2_PROFILE=" + traceRel, "A2_PROFILE_START=" + startCond,
			"A2_PROFILE_STOP=end", "A2_PROFILE_MEM=io",
		}
		ctx, cancel := context.WithTimeout(context.Background(), 15*time.Minute)
		r, err := emu.Run(ctx, emu.Options{
			Root: root, Image: diskPath, OutDir: workDir,
			Frames: 2600, Profile: "target", Env: env,
			Keys: "benchrun > /tmp/bout\r",
		})
		cancel()
		if err != nil {
			fmt.Fprintln(os.Stderr, "profile-build emu:", err)
			return 1
		}
		st := prof.NewSymtab()
		if _, err := st.Load("aux.b*", symPath); err != nil {
			fmt.Fprintln(os.Stderr, "profile-build syms:", err)
			return 1
		}
		f, err := os.Open(p(traceRel))
		if err != nil {
			fmt.Fprintln(os.Stderr, "profile-build open trace:", err)
			return 1
		}
		res, err := prof.Run(f, prof.Options{Syms: st})
		f.Close()
		if err != nil {
			fmt.Fprintln(os.Stderr, "profile-build prof.Run:", err)
			return 1
		}
		if err := writeProfileOutputs(res, p(outRel)); err != nil {
			fmt.Fprintln(os.Stderr, "profile-build writeProfileOutputs:", err)
			return 1
		}
		sum := res.Summarize(im, true, false)
		sb, _ := json.MarshalIndent(sum, "", "  ")
		_ = os.WriteFile(p(outRel, "summary.json"), append(sb, '\n'), 0o644)

		// Compute active (non-idle) cycles excluding aux.b02 idle/shell wait.
		var idleCyc uint64
		for _, fn := range sum.Functions {
			if fn.Name == "aux.b02:$9F00" || fn.Name == "aux.b02:$9500" {
				idleCyc += fn.Flat
			}
		}
		active := sum.Cycles - idleCyc

		// Extract program stdout from disk.hdv /TMP/BOUT.
		outLine := ""
		if hd, err := os.ReadFile(filepath.Join(r.OutDir, "disk.hdv")); err == nil {
			dimg := &prodos.Image{Data: hd}
			if fl, err := dimg.Walk(); err == nil {
				if s, ok := readDiskText(dimg, fl, "TMP/BOUT"); ok {
					outLine = strings.TrimSpace(s)
				}
			}
		}

		topN := 8
		if len(sum.Functions) < topN {
			topN = len(sum.Functions)
		}
		rec := profileLinkRecord{
			BuildID:         meta.BuildID,
			Compiler:        meta.Compiler,
			CompilerVersion: meta.CompilerVersion,
			Opt:             meta.Opt,
			SDKHash:         meta.SDKHash,
			Sources:         meta.Sources,
			BinarySHA256:    meta.SHA256,
			RawSize:         meta.RawSize,
			ZX02Size:        meta.ZX02Size,
			CompileMS:       meta.CompileMS,
			SymbolFile:      meta.SymbolFile,
			TotalCycles:     sum.Cycles,
			ActiveCycles:    active,
			ActiveSeconds:   float64(active) / 1023000.0,
			TotalInsns:      sum.Insns,
			CPI:             float64(sum.Cycles) / float64(max(sum.Insns, 1)),
			MaxStackBytes:   sum.StackBytesUsed,
			OutputLine:      outLine,
			TopFunctions:    sum.Functions[:topN],
		}
		rb, _ := json.MarshalIndent(rec, "", "  ")
		_ = os.WriteFile(filepath.Join(entryDir, "profile-link.json"), append(rb, '\n'), 0o644)
		recs = append(recs, rec)
	}

	// Print summary comparison table.
	fmt.Printf("\n# a2cc BuildID-Linked Profile Comparison (%s, %s)\n\n", srcPath, opt)
	fmt.Printf("| Metric | %s (`%s`) | %s (`%s`) |\n", recs[0].Compiler, recs[0].BuildID, recs[1].Compiler, recs[1].BuildID)
	fmt.Printf("|---|---:|---:|\n")
	fmt.Printf("| Output | `%s` | `%s` |\n", recs[0].OutputLine, recs[1].OutputLine)
	fmt.Printf("| Binary size | %d B | %d B |\n", recs[0].RawSize, recs[1].RawSize)
	fmt.Printf("| ZX02-4K wire size | %d B (%.1f%%) | %d B (%.1f%%) |\n",
		recs[0].ZX02Size, 100*float64(recs[0].ZX02Size)/float64(recs[0].RawSize),
		recs[1].ZX02Size, 100*float64(recs[1].ZX02Size)/float64(recs[1].RawSize))
	fmt.Printf("| Active cycles (MAME 0.285) | %d | %d |\n", recs[0].ActiveCycles, recs[1].ActiveCycles)
	fmt.Printf("| Active time (@1.023 MHz) | %.3f s | %.3f s |\n", recs[0].ActiveSeconds, recs[1].ActiveSeconds)
	fmt.Printf("| Max HW stack | %d B | %d B |\n", recs[0].MaxStackBytes, recs[1].MaxStackBytes)
	fmt.Printf("| Symbol file | `%s` | `%s` |\n", recs[0].SymbolFile, recs[1].SymbolFile)
	fmt.Printf("| Binary SHA-256 | `%s` | `%s` |\n", recs[0].BinarySHA256[:16], recs[1].BinarySHA256[:16])
	if recs[0].OutputLine == "" || recs[0].OutputLine != recs[1].OutputLine {
		fmt.Fprintf(os.Stderr, "profile-build: output mismatch (%q vs %q)\n", recs[0].OutputLine, recs[1].OutputLine)
		return 1
	}
	return 0
}

// maux-dev-e2e-files: the same ten-step workstation demo, with the script
// shell holding three extra ProDOS files open (exec 5< 6< 7<) for its whole
// run. Each cc/evi/make child inherits them, so five or more files are open
// at once and patch 0009's four resident MLI I/O buffers must be lent
// (docs/integration/kernel-memory.md). Same checks and frame budget.
func init() {
	for _, c := range emuCases {
		if c.Name != "maux-dev-e2e" {
			continue
		}
		const run = "msh /tmp/d.sh\r"
		if !strings.Contains(c.Keys, run) {
			panic("maux-dev-e2e-files: maux-dev-e2e keys changed")
		}
		v := c
		v.Name = "maux-dev-e2e-files"
		v.Keys = strings.Replace(c.Keys, run,
			"printf x >/tmp/f5\r{w:30}printf x >/tmp/f6\r{w:30}printf x >/tmp/f7\r{w:30}"+
				"printf 'exec 5</tmp/f5 6</tmp/f6 7</tmp/f7\\n' >/tmp/d2.sh\r{w:60}"+
				"printf 'cat <&5 >/tmp/fdchk\\n' >>/tmp/d2.sh\r{w:60}"+
				"cat /tmp/d.sh >>/tmp/d2.sh\r{w:60}msh /tmp/d2.sh\r", 1)
		v.Post = func(r *emu.Result) []string {
			bad := checkDevE2E(r)
			// The held descriptors must really be open: fd 5 reads /tmp/f5.
			data, err := os.ReadFile(filepath.Join(r.OutDir, "disk.hdv"))
			if err != nil {
				return append(bad, err.Error())
			}
			disk := &prodos.Image{Data: data}
			files, err := disk.Walk()
			if err != nil {
				return append(bad, err.Error())
			}
			if got, ok := readDiskText(disk, files, "TMP/FDCHK"); !ok || !strings.HasPrefix(got, "x") {
				bad = append(bad, fmt.Sprintf("held fd 5 not readable: /tmp/fdchk %q", got))
			}
			return bad
		}
		emuCases = append(emuCases, v)
		return
	}
	panic("maux-dev-e2e-files: maux-dev-e2e missing")
}
