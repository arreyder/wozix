// Command a2test runs apple2-lab's automated checks and writes
// machine-readable reports.
//
//	a2test sim  [-report FILE]   sim65 + mos-sim benchmarks vs host oracle
//	a2test emu  [-report FILE]   boot every test image in MAME, check results
//	a2test report [-out FILE]    combine reports into a Markdown table
//
//	a2test difftest [-spec FILE] [-report FILE] [-image FILE] [-out FILE]
//	                             native commands vs Linux host; -image
//	                             overrides the suite's disk image, -out
//	                             writes a Markdown summary (both optional)
//	a2test publish -root DIR IMAGE...   immutable, checksummed image publish
//	a2test tnfs-check -addr H:P -root DIR   fetch every latest image over TNFS, verify sha256
//
// Exit status: 0 pass, 1 fail, 3 blocked (prerequisite missing, e.g. ROMs).
package main

import (
	"bytes"
	"context"
	"crypto/sha256"
	"crypto/x509"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"sort"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"apple2-lab/internal/bench"
	"apple2-lab/internal/emu"
	"apple2-lab/internal/netgw"
	"apple2-lab/internal/prodos"
	"apple2-lab/internal/publish"
	"apple2-lab/internal/tnfs"
)

var root = func() string {
	if r := os.Getenv("A2LAB_ROOT"); r != "" {
		return r
	}
	wd, _ := os.Getwd()
	return wd
}()

func p(parts ...string) string { return filepath.Join(append([]string{root}, parts...)...) }

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: a2test sim|emu|difftest|compat|report|publish|tnfs-check|benchmark|bench-diff|netbench|netbench-check|scale-audit|a2cc-peer [flags]")
		os.Exit(2)
	}
	cmd := os.Args[1]
	fs := flag.NewFlagSet(cmd, flag.ExitOnError)
	report := fs.String("report", "", "write JSON report here")
	out := fs.String("out", p("build", "reports", "bench.md"), "markdown output (report)")
	pubRoot := fs.String("root", p("build", "tnfs-root"), "publish root (publish)")
	jobs := fs.Int("j", 4, "parallel emulator runs")
	addr := fs.String("addr", "127.0.0.1:16384", "TNFS server (tnfs-check)")
	only := fs.String("only", "", "emu: comma-separated case names to run")
	repeat := fs.Int("repeat", 1, "netbench: captures per workload")
	soak := fs.Bool("soak", false, "netbench: include extended transfers and lifecycle cases")
	window := fs.Int("window", 1, "netbench: serial reply credit window (1 to 8)")
	netDisk := fs.String("disk", p("build", "disks", "maux-pool.po"), "netbench/scale-audit: play image to copy for each capture")
	scaleFrames := fs.Int("frames", 0, "scale-audit: extended diagnostic frame budget")
	peerSerial := fs.String("serial", "", "scale-audit/a2cc-peer: physical serial device (9600 8N1) host-peer mode")
	peerListen := fs.String("listen", "", "scale-audit/a2cc-peer: loopback TCP bridge host:port host-peer mode")
	peerTimeout := fs.Duration("timeout", 180*time.Second, "scale-audit/a2cc-peer: host-peer wait bound")
	a2ccPort := fs.Int("cc-port", 7700, "a2cc-peer: ccsvc loopback port (0 = ephemeral)")
	a2ccCache := fs.String("cache", "", "a2cc-peer: explicit cache dir (default fresh temp)")
	a2ccRoot := fs.String("cc-root", root, "a2cc-peer: worktree root for ccsvc (sdk, toolchains)")
	benchJSON := fs.String("json", p("build", "reports", "benchmark.json"), "benchmark: JSON results")
	base := fs.String("base", p("benchmarks", "baseline.json"), "bench-diff: baseline results")
	newer := fs.String("new", p("build", "reports", "benchmark.json"), "bench-diff: new results")
	pstart := fs.String("start", "", "profile: boot | mark | mark:N (default per program)")
	pstop := fs.String("stop", "", "profile: done | end | mark:N")
	pmem := fs.String("mem", "io", "profile: io | zp | all (memory watched)")
	pcov := fs.Bool("coverage", false, "profile: print code coverage")
	th := fs.String("thresholds", p("benchmarks", "thresholds.json"), "bench-diff: thresholds")
	spec := fs.String("spec", "", "difftest/unix-accept: suite spec")
	uaShell := fs.String("shell", "", "unix-accept: override shell binary (e.g. sh or msh)")
	diskImage := fs.String("image", "", "unix-accept/difftest: override disk image path")
	pbSrc := fs.String("src", "benchmarks/workloads/prime_cc.c", "profile-build: C source file to compile & profile")
	pbOpt := fs.String("opt", "-O2", "profile-build: optimization flag")
	fs.Parse(os.Args[2:])
	hostPeer := (cmd == "scale-audit" || cmd == "a2cc-peer") && (*peerSerial != "" || *peerListen != "")
	if !hostPeer && slices.Contains([]string{"emu", "profile", "profile-build", "coverage", "benchmark", "netbench", "scale-audit"}, cmd) {
		lock, err := lockEmulatorReports()
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
		defer lock.Close()
	}

	var code int
	switch cmd {
	case "difftest":
		// -image and -out are global flags shared with other subcommands;
		// only honor -out here when it was explicitly passed, so default
		// runs keep writing nothing but the JSON report. -image already
		// defaults to "" (unset).
		visited := map[string]bool{}
		fs.Visit(func(f *flag.Flag) { visited[f.Name] = true })
		mdOut := ""
		if visited["out"] {
			mdOut = *out
		}
		code = runDifftest(*spec, *report, *diskImage, mdOut)
	case "unix-accept":
		code = runUnixAccept(*spec, *report, *uaShell, *diskImage)
	case "profile-build":
		code = runProfileBuild(*pbSrc, *pbOpt)
	case "compat":
		code = runCompat(p("build", "disks", "maux-ports.po"), p("docs", "compat-matrix.md"))
	case "sim":
		code = runSim(*report)
	case "cases":
		// The registered emulator case names, one per line (integration
		// gate manifest check, docs/integration/gate.md).
		for _, c := range emuCases {
			fmt.Println(c.Name)
		}
		return
	case "emu":
		code = runEmu(*report, *jobs, *only)
	case "a2cc-peer":
		code = runA2CCPeer(*peerSerial, *peerListen, *report, *peerTimeout, *a2ccPort, *a2ccCache, *a2ccRoot)
	case "scale-audit":
		if hostPeer {
			code = runScaleAuditPeer(*peerSerial, *peerListen, *report, *peerTimeout)
		} else {
			code = runScaleAudit(*report, *netDisk, *scaleFrames)
		}
	case "netbench":
		code = runNetBench(*report, *jobs, *repeat, *only, *soak, *window, *netDisk)
	case "netbench-check":
		limits := *th
		if limits == p("benchmarks", "thresholds.json") {
			limits = p("benchmarks", "netbench-thresholds.json")
		}
		capture := *benchJSON
		if capture == p("build", "reports", "benchmark.json") {
			capture = p("build", "reports", "netbench.json")
		}
		code = checkNetBench(capture, limits)
	case "report":
		code = runReport(*out)
	case "publish":
		code = runPublish(*pubRoot, fs.Args())
	case "benchmark":
		md := *out
		if md == p("build", "reports", "bench.md") {
			md = p("build", "reports", "benchmark.md")
		}
		code = runBenchmark(*benchJSON, md)
	case "profile":
		code = runProfile(*only, *pstart, *pstop, *pmem, *pcov)
	case "bench-diff":
		code = runBenchDiff(*base, *newer, *th)
	case "tnfs-check":
		code = runTnfsCheck(*addr, *pubRoot)
	default:
		fmt.Fprintln(os.Stderr, "unknown command", cmd)
		code = 2
	}
	os.Exit(code)
}

// These commands recreate fixed capture directories and update the
// canonical reports. Reserve them per checkout, across processes.
func lockEmulatorReports() (*os.File, error) {
	dir := p("build", "run")
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, err
	}
	f, err := os.OpenFile(filepath.Join(dir, "a2test-mame.lock"), os.O_CREATE|os.O_RDWR, 0o644)
	if err != nil {
		return nil, err
	}
	if err := syscall.Flock(int(f.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		f.Close()
		return nil, fmt.Errorf("a2test MAME capture lease: %w (another capture command may be running in this checkout)", err)
	}
	return f, nil
}

func writeJSON(path string, v any) {
	if path == "" {
		return
	}
	os.MkdirAll(filepath.Dir(path), 0o755)
	b, _ := json.MarshalIndent(v, "", "  ")
	os.WriteFile(path, append(b, '\n'), 0o644)
	fmt.Fprintf(os.Stderr, "report: %s\n", path)
}

// ---------------------------------------------------------------- sim

type check struct {
	Name   string `json:"name"`
	Pass   bool   `json:"pass"`
	Status string `json:"status"` // pass | fail | blocked
	Detail string `json:"detail,omitempty"`
}

func oracle() (map[string]uint16, error) {
	out, err := exec.Command(p("build", "bin", "host", "bench")).Output()
	if err != nil {
		return nil, fmt.Errorf("host oracle: %w (run make host)", err)
	}
	r, err := bench.ParseOutput(string(out))
	if err != nil {
		return nil, err
	}
	m := map[string]uint16{}
	for _, row := range r.Rows {
		m[row.Kernel] = row.Cksum
	}
	return m, nil
}

func verifyRows(rows []bench.Row, want map[string]uint16) []string {
	var bad []string
	for _, r := range rows {
		if w, ok := want[r.Kernel]; !ok || w != r.Cksum {
			bad = append(bad, fmt.Sprintf("%s: cksum %04X, oracle %04X", r.Key(), r.Cksum, w))
		}
	}
	return bad
}

type simReport struct {
	Time   time.Time             `json:"time"`
	Oracle map[string]uint16     `json:"oracle"`
	Runs   map[string]*bench.Run `json:"runs"`
	Checks []check               `json:"checks"`
	Pass   bool                  `json:"pass"`
}

func runSim(reportPath string) int {
	rep := simReport{Time: time.Now().UTC(), Runs: map[string]*bench.Run{}, Pass: true}
	want, err := oracle()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	rep.Oracle = want
	sims := []struct {
		name string
		argv []string
	}{
		{"cc65/sim65", []string{p("toolchains", ".install", "cc65", "bin", "sim65"), p("build", "bin", "sim", "bench-cc65.sim")}},
		{"llvm-mos/mos-sim", []string{p("toolchains", ".install", "llvm-mos", "bin", "mos-sim"), "--cmos", p("build", "bin", "sim", "bench-llvm.sim")}},
	}
	for _, s := range sims {
		c := check{Name: s.name}
		out, err := exec.Command(s.argv[0], s.argv[1:]...).Output()
		run, perr := bench.ParseOutput(string(out))
		switch {
		case err != nil:
			c.Detail = fmt.Sprintf("simulator exit: %v", err)
		case perr != nil:
			c.Detail = perr.Error()
		case !run.Complete || run.Fails != 0:
			c.Detail = fmt.Sprintf("complete=%v on-target fails=%d", run.Complete, run.Fails)
		default:
			if bad := verifyRows(run.Rows, want); len(bad) > 0 {
				c.Detail = strings.Join(bad, "; ")
			} else {
				c.Pass = true
			}
		}
		if run != nil {
			rep.Runs[s.name] = run
		}
		c.Status = map[bool]string{true: "pass", false: "fail"}[c.Pass]
		rep.Pass = rep.Pass && c.Pass
		rep.Checks = append(rep.Checks, c)
		fmt.Printf("%-5s %-18s %s\n", strings.ToUpper(c.Status), c.Name, c.Detail)
	}
	writeJSON(reportPath, rep)
	if !rep.Pass {
		return 1
	}
	return 0
}

// ---------------------------------------------------------------- emu

func caseWallBudget(c emuCase) time.Duration {
	if c.WallSeconds > 0 {
		return time.Duration(c.WallSeconds) * time.Second
	}
	return 5 * time.Minute
}

func applyCaseTimeBudget(c emuCase, o *emu.Options) {
	if c.Seconds > 0 {
		o.Seconds = c.Seconds
	}
}

type emuCase struct {
	Name        string
	Frames      int
	Seconds     int // optional case-specific MAME ceiling, after fixture defaults
	WallSeconds int // optional case-specific wall-clock deadline
	Tool        string
	Payload     string          // expected mailbox payload (non-bench)
	Screen      []string        // substrings expected on the 40-col text page
	Switches    map[string]bool // expected display soft-switch state
	Bench       bool
	Profile     string
	RomPath     string
	Disk        string   // default build/disks/<Name>.po; else a repo-relative or absolute path
	Env         []string // harness variables (A2_CAPS=off, A2_KEY_DELAY=...)
	MemDump     string
	Keys        string                       // typed after A2_KEY_DELAY frames
	Post        func(r *emu.Result) []string // extra checks (replace the mailbox checks)
	NMOS        bool                         // diskless A2MON on the stock apple2e driver
	Monitor     bool                         // run `a2mon selftest` against the live serial socket
	NetGW       bool                         // serve internal/netgw + a test HTTP server on the serial socket; @HTTP@ in Keys = its URL
	TCPGW       string                       // native TCP fixture, with URLs substituted into Keys
	MonArgs     []string                     // extra a2mon flags (e.g. -resident)
	Uthernet    bool                         // emu-run -U: Uthernet + private TAP network
	Speed       int                          // throttle (x real time); networked cases need real time
	MonExpect   []string                     // substrings the selftest output must contain
	MonReject   []string                     // ...and must not contain
	MonTool     string                       // host tool for Monitor cases (default a2mon)
	MonCommand  string                       // monitor subcommand; default selftest
}

var emuCases = []emuCase{
	{Name: "hello-asm", Frames: 300, Tool: "asm", Payload: "HELLO", Screen: []string{"HELLO FROM HANDWRITTEN 65C02"}},
	{Name: "hello-cc65", Frames: 300, Tool: "cc65", Payload: "HELLO", Screen: []string{"HELLO FROM C", "TOOLCHAIN: CC65"}},
	{Name: "hello-llvm", Frames: 300, Tool: "llvm-mos", Payload: "HELLO", Screen: []string{"HELLO FROM C", "TOOLCHAIN: LLVM-MOS"}},
	{Name: "text80", Frames: 300, Tool: "asm", Payload: "TEXT80", Switches: map[string]bool{"80col": true, "text": true}},
	{Name: "hgr", Frames: 300, Tool: "asm", Payload: "HGR", Switches: map[string]bool{"text": false, "hires": true, "page2": true, "80col": false}},
	{Name: "dhgr", Frames: 300, Tool: "asm", Payload: "DHGR", Switches: map[string]bool{"text": false, "hires": true, "page2": true, "80col": true},
		Post: checkDHGRColours},
	// Built only by `make iipix-demo` (ii-pix toolchain); BLOCKED otherwise.
	{Name: "dhrview", Frames: 300, Tool: "asm", Payload: "DHRVIEW", Switches: map[string]bool{"text": false, "hires": true, "page2": true, "80col": true}},
	{Name: "bench-cc65", Frames: 1500, Tool: "cc65", Bench: true, Screen: []string{"END 0"}},
	{Name: "bench-llvm", Frames: 1500, Tool: "llvm-mos", Bench: true, Screen: []string{"END 0"}},
	// ROM dumper end-to-end: ROMDUMP.SYSTEM streams over an emulated SSC
	// (placeholder card ROM) to a null-modem file; the stitched CD/EF images
	// must hash-match MAME's system ROMs exactly.
	// maux v1.0 release image on the target profile (built-in 80-col, no
	// UltraTerm): boots to sh, runs uname. Image from make third-party.
	{Name: "maux", Frames: 1500, Disk: "third_party/cache/maux-1.0.po",
		Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=300"}, Keys: "uname -a\r",
		Post: func(r *emu.Result) []string {
			var bad []string
			txt := r.ScreenText()
			for _, w := range []string{"maux 1.0 (apple2e)", "maux apple2e 1.0 1.0 65c02"} {
				if !strings.Contains(txt, w) {
					bad = append(bad, fmt.Sprintf("screen lacks %q", w))
				}
			}
			if !r.Switches["80col"] {
				bad = append(bad, "expected 80-column console")
			}
			return bad
		}},
	// cc65 C program built with the maux SDK (sdk/maux): argv with case,
	// stdout, a stdin line (exercises the maux 1.0 tty READ overrun
	// workaround), and the exit status reaching sh.
	mauxSDKCase("maux-sdk", "", "CC65"),
	mauxSDKCase("maux-sdk-llvm", "l", "LLVM-MOS"),
	// SDK extras (apps/maux/cproc.c, both toolchains): getenv on an
	// exported sh variable, argv[argc] == NULL, spawn/wait with exit
	// status, pipes from a C child and from maux's /bin/echo, dup2, readdir.
	{Name: "maux-sdk-proc", Frames: 3600, Disk: "build/disks/maux-sdk.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=1800"},
		Keys: "FOO=hello\rexport FOO\rcproc\r{w:900}lcproc\r",
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			if n := strings.Count(txt, "CPROC OK"); n != 2 {
				bad = append(bad, fmt.Sprintf("CPROC OK seen %d times, want 2 (cc65, LLVM-MOS)", n))
			}
			if strings.Contains(txt, "FAIL") {
				bad = append(bad, "a check failed (see screen)")
			}
			return bad
		}},
	// POSIX layer (sdk/maux/POSIX.md): CPOSIX / LCPOSIX, same source.
	{Name: "maux-sdk-posix", Frames: 4200, Disk: "build/disks/maux-sdk.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=2400"},
		Keys: "cposix -a -b val -cxyz rest\r{w:1500}lcposix -a -b val -cxyz rest\r",
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			if n := strings.Count(txt, "CPOSIX OK"); n != 2 {
				bad = append(bad, fmt.Sprintf("CPOSIX OK seen %d times, want 2 (cc65, LLVM-MOS)", n))
			}
			if strings.Contains(txt, "FAIL") {
				bad = append(bad, "a check failed (see screen)")
			}
			return bad
		}},
	{Name: "maux-sdk-posix2", Frames: 3600, Disk: "build/disks/maux-sdk.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=1800"},
		Keys: "cposix2\r{w:1200}lcposix2\r",
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			if n := strings.Count(txt, "CPOSIX2 OK"); n != 2 {
				bad = append(bad, fmt.Sprintf("CPOSIX2 OK seen %d times, want 2 (cc65, LLVM-MOS)", n))
			}
			if strings.Contains(txt, "FAIL") {
				bad = append(bad, "a check failed (see screen)")
			}
			return bad
		}},
	mauxSDKPollCase("stock", "NOSYS 1 checks (OK)"),
	mauxSDKPollCase("patched", "OK 25 checks"),
	// Interactive msh (apps/maux/msh.c): launches msh interactively, tests
	// prompt, arithmetic, pipeline, and clean exit back to stock sh.
	{Name: "maux-msh", Frames: 3600, Disk: "build/disks/maux-unix.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=1800"},
		Keys: "msh\r{w:400}echo MSH-OK $((6*7))\r{w:400}printf 'b\\na\\n' | sort\r{w:400}exit\r{w:300}echo BACK-OK\r",
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			for _, want := range []string{"msh$", "MSH-OK 42", "BACK-OK"} {
				if !strings.Contains(txt, want) {
					bad = append(bad, "screen lacks "+want)
				}
			}
			return bad
		}},
	// Native sysadmin tools backed by SYS_KSTAT (patch 0008): uptime, free,
	// ups, top -b, vmstat, iostat, and read-only netstat.
	{Name: "maux-sysadmin", Frames: 6000, Disk: "build/disks/maux-unix.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=2400"},
		Keys: "uptime; free; ups -e; top -b -n 2 -d 1; vmstat 1 2; iostat; netstat; echo SYSADMIN-OK\r",
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			for _, want := range []string{"prodos-mli", "ipc-pipe", "Network transport", "SYSADMIN-OK"} {
				if !strings.Contains(txt, want) {
					bad = append(bad, "screen lacks "+want)
				}
			}
			if strings.Contains(txt, "SYS_KSTAT unavailable") {
				bad = append(bad, "SYS_KSTAT unavailable on patched kernel")
			}
			return bad
		}},
	// End-to-end native maux workstation + remote compilation workflow:
	// msh + vi + evi + cc (real TCP over SSC/a2netgw -> Linux a2cc) +
	// ZX02-4K + CRC-32 + cc65 & llvm-mos + cache hit + edit/recompile +
	// diagnostics + native /bin/make orchestration.
	{Name: "maux-dev-e2e", Frames: 45000, Disk: "build/disks/maux-unix.po", TCPGW: "a2cc",
		Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=18000", "A2_SSC_IRQ=on"},
		Keys: "msh\r{w:180}" +
			"export CC_SERVER=@A2CC@\r{w:30}" +
			"vi /tmp/v.c\r{w:180}i/* vi ok */\x1b:wq\r{w:180}" +
			"evi /tmp/h.c\r{w:180}i#include <stdio.h>\rint main(void){\r  printf(\"Hello, world!\\n\");\rreturn 0;\r}\x1b:wq\r{w:180}" +
			"printf 'int main(){return nope;}\\n' >/tmp/b.c\r{w:60}" +
			"printf 'all: /tmp/hm\\n\\n/tmp/hm: /tmp/h.c\\n\\tcc --compiler=cc65 -O2 --window=8 /tmp/h.c -o /tmp/hm\\n' >/tmp/mk\r{w:60}" +
			"printf 'cc --compiler=cc65 -O2 --window=8 /tmp/h.c -o /tmp/h1 >/tmp/l1 && /tmp/h1 >/tmp/o1\\n' >/tmp/d.sh\r{w:60}" +
			"printf 'cc --compiler=llvm-mos -O2 --window=8 /tmp/h.c -o /tmp/h2 >/tmp/l2 && /tmp/h2 >/tmp/o2\\n' >>/tmp/d.sh\r{w:60}" +
			"printf 'cc --compiler=cc65 -O2 --window=8 /tmp/h.c -o /tmp/h3 >/tmp/l3\\nevi +3 /tmp/h.c\\n' >>/tmp/d.sh\r{w:60}" +
			"printf 'cc --compiler=cc65 -O2 --window=8 /tmp/h.c -o /tmp/h1 >/tmp/l4 && /tmp/h1 >/tmp/o3\\n' >>/tmp/d.sh\r{w:60}" +
			"printf 'cc --window=8 /tmp/b.c -o /tmp/b 2>/tmp/be; echo $? >/tmp/br\\nmake -f /tmp/mk && /tmp/hm >/tmp/mo\\n' >>/tmp/d.sh\r{w:60}" +
			"msh /tmp/d.sh\r{w:18500}:%s/world/Apple IIe/g\r:wq\r",
		Speed: 4,
		Post:  checkDevE2E},
	// Ports (ports/): sbase sha256sum on a 4 KiB fixture, checked against
	// the host's own hash of the same file. Also the profile base for
	// `make profile PROG=maux-sha256sum`.
	{Name: "maux-ports", Frames: 2400, Disk: "build/disks/maux-ports.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=1500"},
		Keys: "sha256sum /tmp/rand4k\r",
		Post: func(r *emu.Result) []string {
			b, err := os.ReadFile(p("benchmarks", "fixtures", "rand4k.bin"))
			if err != nil {
				return []string{err.Error()}
			}
			want := fmt.Sprintf("%x  /tmp/rand4k", sha256.Sum256(b))
			if !strings.Contains(r.ScreenText(), want) {
				return []string{"screen lacks " + want}
			}
			return nil
		}},
	// Process capacity: 30 background sleeps + `ps | wc -l`. Stock v1.0
	// runs out of banks (fixed 14-bank list); the locally patched kernel
	// (third_party/patches/maux, os/maux/build.sh patched) probes banks and
	// must run all of them: 30 sleeps + init, idle, sh, ps, wc = 35 rows.
	{Name: "maux-procs-stock", Frames: 1200, Disk: "third_party/cache/maux-1.0.po",
		Env: mauxProcEnv, Keys: mauxProcKeys(), Post: func(r *emu.Result) []string {
			if !strings.Contains(r.ScreenText(), "sh: no more processes") {
				return []string{"expected stock maux to run out of banks"}
			}
			return nil
		}},
	{Name: "maux-procs-patched", Frames: 1200, Disk: "build/disks/maux-patched.po",
		Env: mauxProcEnv, Keys: mauxProcKeys(), Post: func(r *emu.Result) []string {
			lines := r.Screen
			for i, l := range lines {
				if strings.HasSuffix(l, "$ ps | wc -l") && i+1 < len(lines) {
					if strings.TrimSpace(lines[i+1]) == "36" {
						return nil
					}
					return []string{fmt.Sprintf("ps | wc -l printed %q, want 36", lines[i+1])}
				}
			}
			return []string{"ps | wc -l line not found on screen"}
		}},
	mauxByeCase(),
	mauxBanksCase(8), mauxBanksCase(16), mauxBanksCase(32), mauxBanksCase(64), mauxBanksCase(128),
	// bsort (apps/maux/bsort.c): 1200 lines (~31 KB, 3 runs) through the
	// data pool, output read back from the disk image and checked against
	// a byte-order sort here. Also the profile base for maux-bsort.
	{Name: "maux-bsort", Frames: 9000, Disk: "build/disks/maux-pool.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=6000"},
		Keys: "lbsort -v /tmp/w1 > /tmp/w1s\r",
		Post: checkBsort},
	// Network through the serial gateway (sdk/maux net.h, internal/netgw):
	// nget prints a page, saves a 3000-byte binary over HTTPS, reports a 404.
	{Name: "maux-net", Frames: 9000, Disk: "build/disks/maux-pool.po", NetGW: true,
		Env:   []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=2400", "A2_SSC_IRQ=on"},
		Keys:  "nget -v N:@HTTP@/hello\r{w:600}lnget -v -o /tmp/big @HTTPS@/big\r{w:3600}nget @HTTP@/nope\r",
		Speed: 4,
		Post:  checkNet},
	{Name: "maux-net-concurrent", Frames: 6600, Disk: "build/disks/maux-pool.po", NetGW: true,
		Env:   []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=3000", "A2_SSC_IRQ=on"},
		Keys:  "nget -o /tmp/slow @HTTP@/slow >/tmp/slowlog &\r{w:120}expr 17 \"*\" 19 >/tmp/count\r{w:60}lnget -o /tmp/fast @HTTP@/fast\r",
		Speed: 4,
		Post:  checkNetConcurrent},
	{Name: "maux-tcp", Frames: 13500, Disk: "build/disks/maux-pool.po", TCPGW: "echo",
		Env:   []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=6000", "A2_SSC_IRQ=on"},
		Keys:  "lctcp ticks > /tmp/base\r{w:480}anc -v @ECHO@ /tmp/netin /tmp/one > /tmp/log1 2>&1 &\r{w:60}lanc -v @ECHO@ /tmp/netin /tmp/two > /tmp/log2 2>&1 &\r{w:60}lctcp ticks > /tmp/ticks &\r{w:0}lbsort -v /tmp/w1 > /tmp/w1s\r",
		Speed: 4,
		Post:  checkTCPEcho},
	{Name: "maux-tcp-lifecycle", Frames: 4800, Disk: "build/disks/maux-pool.po", TCPGW: "life",
		Env:   []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=3000", "A2_SSC_IRQ=on"},
		Keys:  "lctcp life @HOLD@ @RESET@ @REFUSE@\r",
		Speed: 4,
		Post:  checkTCPMessage("TCP LIFECYCLE PASS")},
	{Name: "maux-tcp-restart", Frames: 4200, Disk: "build/disks/maux-pool.po", TCPGW: "restart",
		Env:   []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=2600", "A2_SSC_IRQ=on"},
		Keys:  "lctcp restart @CRASH@ @AFTER@\r",
		Speed: 4,
		Post:  checkTCPMessage("TCP RESTART PASS")},
	{Name: "maux-tcp-scale", Frames: 11500, Disk: "build/disks/maux-pool.po", TCPGW: "scale",
		Env:   []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=5000", "A2_SSC_IRQ=on"},
		Keys:  "lctcp scale @SCALE@\r",
		Speed: 4,
		Post:  checkTCPMessage("TCP SCALE PASS")},
	mauxPoolCase(8), mauxPoolCase(16), mauxPoolCase(32), mauxPoolCase(64), mauxPoolCase(128),
	// A2osX 0.95 stable image (padded): boots to its shell as ROOT.
	{Name: "a2osx", Frames: 2400, Post: func(r *emu.Result) []string {
		var bad []string
		for _, w := range []string{"A2osX-SH 0.95", "/FULL32/root/$"} {
			if !strings.Contains(r.ScreenText(), w) {
				bad = append(bad, fmt.Sprintf("screen lacks %q", w))
			}
		}
		return bad
	}},
	// A2osX with networking: Uthernet (CS8900A) in slot 3 on a TAP network
	// private to the container. The guest pings the container; the
	// container pings the guest and opens a TCP connection to its httpd.
	{Name: "a2osx-net", Frames: 2400, Uthernet: true, Speed: 2,
		Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=2400", "A2_POST_FRAMES=1800"}, Keys: "ping 203.0.113.1\r",
		Post: func(r *emu.Result) []string {
			var bad []string
			if !strings.Contains(r.ScreenText(), "bytes from 203.0.113.1") {
				bad = append(bad, "guest ping got no reply")
			}
			// http.txt: the container's GET / and A2osX httpd's reply (needs
			// the TxLength-order patch to uthernet.drv, os/a2osx/README.md)
			for _, fw := range [][2]string{{"ping.txt", "bytes from 203.0.113.2"}, {"tcp.txt", "connected"},
				{"http.txt", "HTTP/1.1 200 OK"}, {"http.txt", "<title>A2osX HTTPD Demo</title>"}} {
				b, _ := os.ReadFile(filepath.Join(r.OutDir, fw[0]))
				if !strings.Contains(string(b), fw[1]) {
					bad = append(bad, fmt.Sprintf("%s lacks %q", fw[0], fw[1]))
				}
			}
			return bad
		}},
	// RAMWorks bank probe. MAME 0.285's rw3 models 128 banks (8 MiB) with
	// bank numbers $80-$FF aliasing $00-$7F; the physical RAMWorks IIII
	// (4 MiB) is expected to report 64. The case pins the emulator's model.
	{Name: "proftest", Frames: 300, Tool: "asm", Payload: "PROFTEST"},
	// RAMTEST (apps/ramworks/ramtest.s): every byte of $0200-$BFFF in every
	// distinct bank but 0, two complementary passes. ~8.6 s per bank, so
	// rw3 is masked to 8 banks here (7 tested); a 64-bank card takes ~9 min.
	{Name: "ramtest", Frames: 14400, Env: []string{"A2_RW_BANKS=8"}, Post: func(r *emu.Result) []string {
		m, err := hex.DecodeString(r.MailboxHex)
		if err != nil || len(m) < 19 || string(m[:4]) != "A2LB" || m[4] != 2 {
			return []string{"mailbox missing or incomplete (did the test finish?)"}
		}
		banks, errs := int(m[8])|int(m[9])<<8, int(m[10])|int(m[11])<<8|int(m[12])<<16
		var bad []string
		if banks != 7 {
			bad = append(bad, fmt.Sprintf("tested %d banks, want 7 (8 masked banks minus bank 0)", banks))
		}
		if errs != 0 {
			bad = append(bad, fmt.Sprintf("%d errors; first: bank $%02X addr $%02X%02X expected $%02X got $%02X pass %d",
				errs, m[13], m[15], m[14], m[16], m[17], m[18]))
		}
		return bad
	}},
	{Name: "bankprobe", Frames: 300, Post: func(r *emu.Result) []string {
		m, err := hex.DecodeString(r.MailboxHex)
		if err != nil || len(m) < 43 || string(m[:4]) != "A2LB" || m[4] != 2 {
			return []string{"mailbox missing or incomplete"}
		}
		count, hi := int(m[8])|int(m[9])<<8, m[42]
		if count != 128 || hi != 0x7F {
			return []string{fmt.Sprintf("MAME rw3 model changed: %d banks, highest $%02X (expected 128, $7F)", count, hi)}
		}
		if !strings.Contains(r.ScreenText(), "RAMWORKS BANKS PRESENT: $0080") {
			return []string{"screen report missing"}
		}
		return nil
	}},
	// A2MON resident monitor over an emulated SSC on a TCP socket, driven by
	// the same host client used for the physical machine.
	{Name: "a2mon-nmos", Frames: 3950, Profile: "live-nmos", Monitor: true, NMOS: true,
		Env:    []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-nmos-s3.bin", "A2_POST_FRAMES=60"},
		Keys:   "CALL 24576\n{w:900}PRINT 2+2\n{w:120}CALL 24576\n{w:2150}PRINT 6*7\n",
		Screen: []string{"PRINT 2+2\n4", "PRINT 6*7\n42"}, MonExpect: []string{"NMOS HELLO", "EXIT acknowledged"}},
	{Name: "a2mon-top", Frames: 3950, Profile: "live-nmos", Monitor: true, NMOS: true,
		Env:    []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-top-s3.bin", "A2_NMOS_ADDRESS=7000", "A2_POST_FRAMES=60"},
		Keys:   "CALL 28672\n{w:900}PRINT 2+2\n{w:120}CALL 28672\n{w:2150}PRINT 6*7\n",
		Screen: []string{"PRINT 2+2\n4", "PRINT 6*7\n42"}, MonExpect: []string{"A2TOP screen and restoration", "EXIT acknowledged"}},
	{Name: "a2mon-top-stream", Frames: 3950, Profile: "live-nmos", Monitor: true, NMOS: true,
		Env:    []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-top-stream-s3.bin", "A2_NMOS_ADDRESS=9000", "A2_POST_FRAMES=60"},
		Keys:   "CALL 36864\n{w:900}PRINT 2+2\n{w:120}CALL 36864\n{w:2150}PRINT 6*7\n",
		Screen: []string{"PRINT 2+2\n4", "PRINT 6*7\n42"}, MonExpect: []string{"A2TOP screen and restoration", "A2TOP invalid frame recovery", "EXIT acknowledged"}},
	{Name: "a2mon-top-baud", Frames: 4100, Profile: "live-nmos", Monitor: true, NMOS: true,
		Env:    []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-top-baud-s3.bin", "A2_NMOS_ADDRESS=9000", "A2_POST_FRAMES=60"},
		Keys:   "POKE 49338,11:POKE 49339,30:CALL 36864\n{w:900}PRINT 2+2\n{w:120}CALL 36864\n{w:2150}PRINT 6*7\n",
		Screen: []string{"PRINT 2+2\n4", "PRINT 6*7\n42"}, MonExpect: []string{"9600 UART entry readback", "EXIT acknowledged"}},
	{Name: "a2mon-ipv4", Frames: 5200, Profile: "live-nmos", Monitor: true, NMOS: true,
		Env:    []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-ipv4-s3.bin", "A2_NMOS_ADDRESS=9000", "A2_POST_FRAMES=60"},
		Keys:   "POKE 49338,11:POKE 49339,30:CALL 36864\n{w:1800}PRINT 2+2\n{w:120}CALL 36864\n{w:2150}PRINT 6*7\n",
		Screen: []string{"PRINT 2+2\n4", "PRINT 6*7\n42"}, MonExpect: []string{"native IPv4 exact echo, rejection and guards", "EXIT acknowledged"}},
	{Name: "a2mon-tcp", Frames: 6600, Profile: "live-nmos", Monitor: true, NMOS: true,
		Env:    []string{"A2_NMOS_MONITOR=build/bin/firmware/a2mon-tcp-s3.bin", "A2_NMOS_ADDRESS=8400", "A2_NMOS_MAX=3000", "A2_POST_FRAMES=60"},
		Keys:   "POKE 49338,11:POKE 49339,30:CALL 33792\n{w:3100}PRINT 2+2\n{w:120}CALL 33792\n{w:2150}PRINT 6*7\n",
		Screen: []string{"PRINT 2+2\n4", "PRINT 6*7\n42"}, MonExpect: []string{"native TCP loss, zero window, HTTP, active open and reset", "two concurrent native TCP peers", "bounded IPv4 datagram staging", "EXIT acknowledged"}},
	{Name: "a2mon", Frames: 3600, Profile: "live", RomPath: "roms/mame;build/romtest", Monitor: true},
	// Resident A2MON under BASIC.SYSTEM: IRQ-driven, live access while an
	// Applesoft program runs (counter moves; host flag ends the loop).
	// A2MONR is 7 pages since the fault hook (2026-11-30): GETBUFR answers
	// $93 for it with no other resident (6 pages answered $94).
	{Name: "a2monr", Frames: 3600, Profile: "live", RomPath: "roms/mame;build/romtest", Monitor: true,
		MonArgs: []string{"-resident"}, Env: []string{"A2_SSC_IRQ=on"},
		MonExpect: []string{"monitor $9300"}, MonReject: []string{"monitor $92"}},
	// Same, but STARTUP first takes one GETBUFR page itself (as another
	// resident utility would): GETBUFR then answers $92 and the loader must
	// relocate A2MONR. (Open files do not move GETBUFR: BASIC.SYSTEM slides
	// file buffers down instead.)
	{Name: "a2monr-reloc", Frames: 3600, Profile: "live", RomPath: "roms/mame;build/romtest", Monitor: true,
		MonArgs: []string{"-resident"}, Env: []string{"A2_SSC_IRQ=on"},
		MonExpect: []string{"monitor $9200"}, MonReject: []string{"monitor $93"}},
	{Name: "romcopy-stock", Frames: 470, Profile: "stock-nmos", NMOS: true,
		Env:     []string{"A2_NMOS_MONITOR=build/bin/firmware/romcopy-stock-s3.bin", "A2_NMOS_ADDRESS=5A00"},
		Keys:    "POKE 4096,169:POKE 4097,0:POKE 4098,76:POKE 4099,0:POKE 4100,90:CALL 4096\n",
		MemDump: "a800:f00", Post: func(r *emu.Result) []string {
			got, err := os.ReadFile(filepath.Join(r.OutDir, "mem_a800.bin"))
			want, refErr := os.ReadFile(p("roms", "mame", "apple2e", "342-0135-b.64"))
			if err != nil || refErr != nil || len(want) != 8192 || !bytes.Equal(got, want[0x100:0x1000]) {
				return []string{fmt.Sprintf("stock internal ROM copy: %v, reference %v, %d bytes", err, refErr, len(got))}
			}
			return nil
		}},
	{Name: "romdump", Frames: 7200, Profile: "romdump-test", RomPath: "roms/mame;build/romtest", Post: checkRomdump},
}

// mauxSDKCase runs the sdk/maux programs built by one toolchain (command
// prefix pre: "" = cc65, "l" = LLVM-MOS): argv with case, stdout, a stdin
// line (exercises the maux 1.0 tty READ overrun workaround), the exit
// status reaching sh, and CFILE's create/read/seek/append/remove checks.
func mauxSDKCase(name, pre, banner string) emuCase {
	return emuCase{Name: name, Frames: 3600, Disk: "build/disks/maux-sdk.po",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=900"},
		Keys: pre + "chello One two\r{w:300}" + pre + "chello -r\r{w:300}Hello Maux 123\r{w:300}echo status $?\r{w:120}" + pre + "cfile\r",
		Post: func(r *emu.Result) []string {
			var bad []string
			txt := r.ScreenText()
			for _, w := range []string{"HELLO FROM " + banner + " ON MAUX", "ARGV[1]=One", "ARGV[2]=two",
				"TYPE A LINE: Hello Maux 123", "GOT 15 BYTES: Hello Maux 123", "SUM 1..100 = 5050", "status 2", "CFILE OK"} {
				if !strings.Contains(txt, w) {
					bad = append(bad, fmt.Sprintf("screen lacks %q", w))
				}
			}
			return bad
		}}
}

var mauxProcEnv = []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=3600"}

func mauxProcKeys() string {
	return strings.Repeat("sleep 300 &\r", 30) + "ps | wc -l\r"
}

// mauxBanksCase: the locally patched maux (third_party/patches/maux) on a
// RamWorks with n banks (MAME rw3 masked by the harness's A2_RW_BANKS: a
// test model of a card decoding fewer bank bits, not of any real card;
// n=128 is rw3 unmasked). The kernel's probe should allow min(n-1, 47)
// processes: fill all but the two `ps | wc -l` needs with background
// sleeps, check the row count (processes + header), then start three more
// sleeps: two fit, the third must hit the bank limit, never sh's job table.
func mauxBanksCase(n int) emuCase {
	c := min(n-1, 47)
	k := c - 5 // init, idle, sh, ps, wc
	env := []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=3600"}
	if n < 128 {
		env = append(env, fmt.Sprintf("A2_RW_BANKS=%d", n))
	}
	// `wc` is run once first so the pipeline's wc spawn is a warm lazy-free
	// hit (no file load). A cold, preemptible wc load (patch 0013) otherwise
	// lets ps scan the process table before wc's PCB exists: ps then lists one
	// process fewer (A2-371), a test race rather than a bank leak.
	return emuCase{Name: fmt.Sprintf("maux-banks-%d", n), Frames: 1050 + 300*k, Disk: "build/disks/maux-patched.po",
		Env:  env,
		Keys: "wc -l </dev/null\r{w:150}" + strings.Repeat("sleep 300 &\r", k) + "ps | wc -l\r{w:900}" + strings.Repeat("sleep 300 &\r", 3) + "echo BANKS-DONE\r",
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			if !strings.Contains(txt, "BANKS-DONE") {
				return []string{"run did not finish"}
			}
			rows := ""
			for i, l := range r.Screen {
				if strings.HasSuffix(l, "$ ps | wc -l") && i+1 < len(r.Screen) {
					rows = strings.TrimSpace(r.Screen[i+1])
				}
			}
			if rows != strconv.Itoa(c+1) {
				bad = append(bad, fmt.Sprintf("ps | wc -l = %q, want %d (%d processes)", rows, c+1, c))
			}
			if n := strings.Count(txt, "sh: no more processes"); n != 1 {
				bad = append(bad, fmt.Sprintf("\"no more processes\" %d times, want 1 (the third extra sleep)", n))
			}
			if strings.Contains(txt, "too many jobs") {
				bad = append(bad, "sh's job table filled before the banks did")
			}
			return bad
		}}
}

// mauxPoolCase: the data pool (local maux patch 0004, SYS_POOL) on n
// banks (A2_RW_BANKS model; 128 = rw3 unmasked): CBANK and LCBANK expect
// max(0, n-48) pool banks -- the probe gives processes up to 47 banks
// (bank 0 is the annex) and lends the rest -- less one once bank $3B
// exists: patch 0018 reserves it for the Minix VFS, never the pool's
// (A2-587; A2-2801 aligned this expectation).
func mauxPoolCase(n int) emuCase {
	want := n - 48
	if n > 0x3b {
		want--
	}
	want = max(0, min(want, 80))
	env := []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=3000"}
	if n < 128 {
		env = append(env, fmt.Sprintf("A2_RW_BANKS=%d", n))
	}
	return emuCase{Name: fmt.Sprintf("maux-pool-%d", n), Frames: 9000, Disk: "build/disks/maux-pool.po", Env: env,
		Keys: fmt.Sprintf("cbank %d\r{w:2400}lcbank %d\r", want, want),
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			if k := strings.Count(txt, "CBANK OK"); k != 2 {
				bad = append(bad, fmt.Sprintf("CBANK OK %d times, want 2 (cc65, LLVM-MOS)", k))
			}
			if strings.Contains(txt, "FAIL") {
				bad = append(bad, "a check failed (see screen)")
			}
			return bad
		}}
}

func checkBsort(r *emu.Result) []string {
	return checkSortStorage(r, "the data pool")
}

func checkSortStorage(r *emu.Result, storage string) []string {
	in, err := os.ReadFile(p("benchmarks", "fixtures", "words1k.txt"))
	if err != nil {
		return []string{err.Error()}
	}
	lines := strings.Split(strings.TrimSuffix(string(in), "\n"), "\n")
	sort.Strings(lines) // byte order, as LC_ALL=C sort
	want := strings.Join(lines, "\n") + "\n"
	d, err := os.ReadFile(filepath.Join(r.OutDir, "disk.hdv"))
	if err != nil {
		return []string{err.Error()}
	}
	im := &prodos.Image{Data: d}
	ents, err := im.Walk()
	if err != nil {
		return []string{err.Error()}
	}
	for _, e := range ents {
		if e.Path == "TMP/W1S" {
			b, err := im.ReadFile(e)
			if err != nil {
				return []string{err.Error()}
			}
			got, enc := mauxText(b)
			if enc != "maux-text" || got != want {
				return []string{fmt.Sprintf("sorted output differs (%d bytes, %s; want %d bytes)", len(got), enc, len(want))}
			}
			if !strings.Contains(r.ScreenText(), "3 runs in "+storage) {
				return []string{"bsort did not report 3 runs in " + storage}
			}
			return nil
		}
	}
	return []string{"no /tmp/w1s written"}
}

func checkRomdump(r *emu.Result) []string {
	cmd := exec.Command(p("build", "tools", "a2romdump"), "assemble", "-out", filepath.Join(r.OutDir, "dumps"),
		filepath.Join(r.OutDir, "serial.txt"))
	cmd.Dir = root
	out, err := cmd.CombinedOutput()
	if err != nil {
		return []string{fmt.Sprintf("a2romdump assemble: %v: %s", err, out)}
	}
	var bad []string
	for _, want := range []string{"verified 342-0304-a.e10", "verified 342-0303-a.e8"} {
		if !strings.Contains(string(out), want) {
			bad = append(bad, "dump did not reproduce "+strings.TrimPrefix(want, "verified "))
		}
	}
	if strings.Contains(string(out), "warning:") {
		bad = append(bad, "assemble warnings: "+strings.TrimSpace(string(out)))
	}
	return bad
}

type emuCaseResult struct {
	check
	Screenshot   string               `json:"screenshot,omitempty"`
	Screen       []string             `json:"screen,omitempty"`
	Mailbox      *bench.Mailbox       `json:"mailbox,omitempty"`
	Switches     map[string]bool      `json:"switches,omitempty"`
	RegionCycles map[string]uint64    `json:"region_cycles,omitempty"`
	Gateway      *netgw.Stats         `json:"gateway,omitempty"`
	Scheduler    map[string]tickProbe `json:"scheduler,omitempty"`
	ScaleAudit   *scaleEvidence       `json:"scale_audit,omitempty"`
}

type emuReport struct {
	Time   time.Time       `json:"time"`
	Image  string          `json:"mame_image"`
	Cases  []emuCaseResult `json:"cases"`
	Pass   bool            `json:"pass"`
	Status string          `json:"status"`
}

func runEmu(reportPath string, jobs int, only string) int {
	cases := emuCases
	if only != "" {
		cases = nil
		// Supplemental probes are available by explicit name without
		// becoming a workload in the existing gate or case manifest.
		available := append(slices.Clone(emuCases), netdTransportSmoke())
		available = append(available, conditionCases()...)
		available = append(available, mauxMinixCase())
		available = append(available, mauxMinixRWCase())
		names := strings.Split(only, ",")
		for _, c := range available {
			if slices.Contains(names, c.Name) {
				cases = append(cases, c)
			}
		}
		// An unknown name must not silently select nothing and pass.
		for _, n := range names {
			if !slices.ContainsFunc(available, func(c emuCase) bool { return c.Name == n }) {
				fmt.Fprintf(os.Stderr, "a2test emu: unknown case %q\n", n)
				return 2
			}
		}
	}
	rep := emuReport{Time: time.Now().UTC(), Image: "apple2-lab:dev", Pass: true, Status: "pass"}
	if !emu.ROMsInstalled(root) {
		rep.Pass, rep.Status = false, "blocked"
		fmt.Println("BLOCKED emulator tests:", emu.ErrNoROMs)
		writeJSON(reportPath, rep)
		return 3
	}
	want, err := oracle()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	results := make([]emuCaseResult, len(cases))
	sem := make(chan struct{}, jobs)
	var wg sync.WaitGroup
	for i, c := range cases {
		wg.Add(1)
		go func(i int, c emuCase) {
			defer wg.Done()
			sem <- struct{}{}
			defer func() { <-sem }()
			results[i] = runCase(c, want)
		}(i, c)
	}
	wg.Wait()
	for _, r := range results {
		fmt.Printf("%-7s %-12s %s\n", strings.ToUpper(r.Status), r.Name, r.Detail)
		if r.Status != "blocked" {
			rep.Pass = rep.Pass && r.Pass
		}
	}
	if !rep.Pass {
		rep.Status = "fail"
	}
	rep.Cases = results
	writeJSON(reportPath, rep)
	if !rep.Pass {
		return 1
	}
	return 0
}

func runCase(c emuCase, want map[string]uint16) emuCaseResult {
	return runCaseAt(c, want, p("build", "emu", c.Name))
}

func runCaseAt(c emuCase, want map[string]uint16, outDir string) emuCaseResult {
	res := emuCaseResult{check: check{Name: c.Name}}
	ctx, cancel := context.WithTimeout(context.Background(), caseWallBudget(c))
	defer cancel()
	img := p("build", "disks", c.Name+".po")
	if c.Disk != "" {
		img = c.Disk
		if !filepath.IsAbs(img) {
			img = p(img)
		}
	}
	if c.NMOS {
		img = ""
		for _, entry := range c.Env {
			if image, ok := strings.CutPrefix(entry, "A2_NMOS_MONITOR="); ok {
				if _, err := os.Stat(p(image)); err != nil {
					res.Status, res.Detail = "blocked", "NMOS monitor missing (make emulator-test or make firmware SSC_SLOT=3)"
					return res
				}
			}
		}
	} else if _, err := os.Stat(img); err != nil {
		res.Status, res.Detail = "blocked", "image not present: "+img+" (make disks / make third-party)"
		return res
	}
	if c.RomPath != "" {
		// Test-only zero placeholder for the not-yet-dumped SSC ROM.
		os.MkdirAll(p("build", "romtest", "a2ssc"), 0o755)
		os.WriteFile(p("build", "romtest", "a2ssc", "341-0065-a.bin"), make([]byte, 2048), 0o644)
	}
	opts := emu.Options{Root: root, Image: img, OutDir: outDir,
		Frames: c.Frames, Profile: c.Profile, RomPath: c.RomPath, Env: c.Env, Keys: c.Keys,
		Uthernet: c.Uthernet, Speed: c.Speed, MemDump: c.MemDump}
	if c.NMOS {
		opts.Driver = "apple2e"
		dir, err := os.MkdirTemp(p("build"), "romtest-nmos-")
		if err != nil {
			res.Status, res.Detail = "fail", err.Error()
			return res
		}
		defer os.RemoveAll(dir)
		for _, f := range []struct {
			path string
			n    int
		}{{"a2ssc/341-0065-a.bin", 2048}, {"apple2e/342-0133-a.chr", 4096}} {
			path := filepath.Join(dir, f.path)
			if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
				res.Status, res.Detail = "fail", err.Error()
				return res
			}
			// No card firmware or glyphs are used. The keyboard boots
			// ROM BASIC and the harness checks text directly in RAM.
			if err := os.WriteFile(path, make([]byte, f.n), 0o644); err != nil {
				res.Status, res.Detail = "fail", err.Error()
				return res
			}
		}
		fixture, _ := filepath.Rel(root, dir)
		opts.RomPath = "roms/mame;" + fixture
	}
	if c.Monitor {
		return runMonitorCase(ctx, c, opts, res)
	}
	if c.NetGW {
		stop, err := startNetGW(&opts)
		if err != nil {
			res.Status, res.Detail = "fail", err.Error()
			return res
		}
		defer stop()
	}
	var tcp *tcpFixture
	if c.TCPGW != "" {
		var err error
		tcp, err = startTCPFixture(ctx, &opts, c.TCPGW)
		if err != nil {
			res.Status, res.Detail = "fail", err.Error()
			return res
		}
		defer tcp.stop()
	}
	applyCaseTimeBudget(c, &opts)
	r, err := emu.Run(ctx, opts)
	if tcp != nil && tcp.scale != nil {
		evidence := tcp.scale.snapshot()
		res.ScaleAudit = &evidence
	}
	if err != nil {
		res.Status, res.Detail = "fail", err.Error()
		if errors.Is(err, emu.ErrNoROMs) {
			res.Status = "blocked"
		}
		return res
	}
	res.Screenshot, res.Screen, res.Mailbox, res.Switches = r.Screenshot, r.Screen, r.Mailbox, r.Switches
	if len(res.Screen) == 0 {
		res.Screen = r.Text40
	}
	var bad []string
	if c.Post != nil {
		bad = append(bad, c.Post(r)...)
		if tcp != nil {
			var stats netgw.Stats
			if tcp.stats != nil {
				stats = tcp.stats()
				res.Gateway = &stats
			}
			bad = append(bad, tcp.check(stats)...)
			if c.TCPGW == "echo" {
				var err error
				res.Scheduler, err = readTickProbes(r)
				if err != nil {
					bad = append(bad, err.Error())
				}
			}
		}
		res.Pass = len(bad) == 0
		res.Status = map[bool]string{true: "pass", false: "fail"}[res.Pass]
		res.Detail = strings.Join(bad, "; ")
		return res
	}
	mb := r.Mailbox
	switch {
	case !mb.Valid:
		bad = append(bad, "mailbox missing (program did not run to completion)")
	case mb.State != 2:
		bad = append(bad, fmt.Sprintf("mailbox state %d, want 2 (done)", mb.State))
	}
	if mb.Valid && mb.Tool != c.Tool {
		bad = append(bad, fmt.Sprintf("tool %q, want %q", mb.Tool, c.Tool))
	}
	if c.Payload != "" && mb.Payload != c.Payload {
		bad = append(bad, fmt.Sprintf("payload %q, want %q", mb.Payload, c.Payload))
	}
	screen := r.ScreenText()
	for _, s := range c.Screen {
		if !strings.Contains(screen, s) {
			bad = append(bad, fmt.Sprintf("screen lacks %q", s))
		}
	}
	for k, v := range c.Switches {
		if r.Switches[k] != v {
			bad = append(bad, fmt.Sprintf("switch %s=%v, want %v", k, r.Switches[k], v))
		}
	}
	if c.Bench {
		if mb.Fails != 0 {
			bad = append(bad, fmt.Sprintf("on-target fails=%d", mb.Fails))
		}
		if len(mb.Rows) == 0 {
			bad = append(bad, "no bench rows in mailbox")
		}
		bad = append(bad, verifyRows(mb.Rows, want)...)
		rc := bench.RegionCycles(r.Marks(), r.CPUClock)
		res.RegionCycles = map[string]uint64{}
		for i, row := range mb.Rows {
			if v, ok := rc[i]; ok {
				res.RegionCycles[row.Key()] = v
			}
		}
	}
	res.Pass = len(bad) == 0
	res.Status = map[bool]string{true: "pass", false: "fail"}[res.Pass]
	res.Detail = strings.Join(bad, "; ")
	return res
}

// ---------------------------------------------------------------- report

func runReport(out string) int {
	var sim simReport
	var em emuReport
	haveSim := readJSON(p("build", "reports", "sim.json"), &sim) == nil
	haveEmu := readJSON(p("build", "reports", "emulator.json"), &em) == nil
	var sb strings.Builder
	sb.WriteString("# apple2-lab benchmark report\n\n")
	fmt.Fprintf(&sb, "Generated %s. Cycle sources: **sim** = cycle-exact simulator counter (sim65 / mos-sim);"+
		" **VIA** = Mockingboard 6522 T2 on the emulated IIe (16-bit; `ovf` beyond 65535);"+
		" **marks** = MAME write-tap timestamps x 1,021,800 Hz, region includes timer-probe overhead (compare with the `null` row).\n\n",
		time.Now().UTC().Format(time.RFC3339))

	sb.WriteString("## Executable sizes (bytes, as loaded by ProDOS)\n\n| program | asm (ca65) | cc65 | LLVM-MOS |\n|---|---:|---:|---:|\n")
	sz := func(path string, hdr int64) string {
		st, err := os.Stat(p(path))
		if err != nil {
			return "-"
		}
		return fmt.Sprint(st.Size() - hdr)
	}
	// cc65 .as files carry a 58-byte AppleSingle header that is not loaded.
	fmt.Fprintf(&sb, "| hello | %s | %s | %s |\n", sz("build/bin/asm/hello.sys", 0), sz("build/bin/cc65/hello.as", 58), sz("build/bin/llvm/hello.sys", 0))
	fmt.Fprintf(&sb, "| bench (C kernels only) | - | %s | %s |\n", sz("build/bin/cc65/bench-c.as", 58), sz("build/bin/llvm/bench.sys", 0))
	fmt.Fprintf(&sb, "| bench (C + asm kernels) | - | %s | - |\n", sz("build/bin/cc65/bench.as", 58))
	fmt.Fprintf(&sb, "| text80 / hgr / dhgr | %s / %s / %s | - | - |\n\n", sz("build/bin/asm/text80.sys", 0), sz("build/bin/asm/hgr.sys", 0), sz("build/bin/asm/dhgr.sys", 0))

	type cell struct {
		sim, via, marks string
		hw, sw          string
	}
	table := map[string]map[string]*cell{} // key -> toolchain -> cell
	get := func(k, t string) *cell {
		if table[k] == nil {
			table[k] = map[string]*cell{}
		}
		if table[k][t] == nil {
			table[k][t] = &cell{"-", "-", "-", "-", "-"}
		}
		return table[k][t]
	}
	cyc := func(r bench.Row) string {
		if r.Ovf {
			return "ovf"
		}
		if r.Cycles == nil {
			return "-"
		}
		return fmt.Sprint(*r.Cycles)
	}
	if haveSim {
		for name, run := range sim.Runs {
			t := strings.Split(name, "/")[0]
			for _, r := range run.Rows {
				c := get(r.Key(), t)
				c.sim, c.hw, c.sw = cyc(r), fmt.Sprint(r.HW), fmt.Sprint(r.SW)
			}
		}
	}
	if haveEmu {
		for _, ec := range em.Cases {
			if ec.Mailbox == nil || len(ec.Mailbox.Rows) == 0 {
				continue
			}
			t := ec.Mailbox.Tool
			for _, r := range ec.Mailbox.Rows {
				c := get(r.Key(), t)
				c.via = cyc(r)
				if v, ok := ec.RegionCycles[r.Key()]; ok {
					c.marks = fmt.Sprint(v)
				}
			}
		}
	}
	keys := make([]string, 0, len(table))
	for k := range table {
		keys = append(keys, k)
	}
	order := map[string]int{"null": 0, "arith": 1, "sieve": 2, "str": 3, "copy": 4}
	sort.Slice(keys, func(i, j int) bool {
		a, b := strings.Split(keys[i], "/"), strings.Split(keys[j], "/")
		if order[a[0]] != order[b[0]] {
			return order[a[0]] < order[b[0]]
		}
		return a[1] < b[1]
	})
	sb.WriteString("## Kernel cycles and stack (hw = 6502 page-1 bytes, sw = compiler soft-stack bytes; both include probe floor)\n\n")
	sb.WriteString("| kernel | impl | toolchain | sim cycles | VIA cycles | marks cycles | hw | sw |\n|---|---|---|---:|---:|---:|---:|---:|\n")
	for _, k := range keys {
		ks := strings.Split(k, "/")
		for _, t := range []string{"cc65", "llvm-mos"} {
			if c := table[k][t]; c != nil {
				fmt.Fprintf(&sb, "| %s | %s | %s | %s | %s | %s | %s | %s |\n", ks[0], ks[1], t, c.sim, c.via, c.marks, c.hw, c.sw)
			}
		}
	}
	if haveSim {
		sb.WriteString("\n## Correctness\n\nHost oracle (gcc) checksums: ")
		var parts []string
		for _, k := range []string{"arith", "sieve", "str", "copy"} {
			parts = append(parts, fmt.Sprintf("%s=%04X", k, sim.Oracle[k]))
		}
		sb.WriteString(strings.Join(parts, ", ") + ".\n\n")
		for _, c := range sim.Checks {
			fmt.Fprintf(&sb, "- sim %s: **%s** %s\n", c.Name, c.Status, c.Detail)
		}
	}
	if haveEmu {
		for _, c := range em.Cases {
			fmt.Fprintf(&sb, "- emulator %s: **%s** %s\n", c.Name, c.Status, c.Detail)
		}
	}
	os.MkdirAll(filepath.Dir(out), 0o755)
	if err := os.WriteFile(out, []byte(sb.String()), 0o644); err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	fmt.Print(sb.String())
	return 0
}

func readJSON(path string, v any) error {
	b, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	return json.Unmarshal(b, v)
}

// ---------------------------------------------------------------- publish

func runPublish(dir string, images []string) int {
	if len(images) == 0 {
		fmt.Fprintln(os.Stderr, "publish: no images")
		return 2
	}
	for _, img := range images {
		e, err := publish.Publish(dir, img)
		if err != nil {
			fmt.Fprintln(os.Stderr, "publish:", err)
			return 1
		}
		fmt.Printf("%s -> %s (sha256 %s)\n", img, e.Path, e.SHA256[:16])
	}
	return 0
}

// ---------------------------------------------------------------- tnfs

func runTnfsCheck(addr, dir string) int {
	es, err := publish.List(dir)
	if err != nil || len(es) == 0 {
		fmt.Fprintln(os.Stderr, "tnfs-check: nothing published", err)
		return 1
	}
	latest := map[string]publish.Entry{}
	for _, e := range es {
		latest[e.Name] = e // List is oldest-first per name
	}
	c, err := tnfs.Mount(addr, "/")
	if err != nil {
		fmt.Fprintln(os.Stderr, "tnfs-check: mount:", err)
		return 1
	}
	defer c.Close()
	fail := 0
	names := make([]string, 0, len(latest))
	for n := range latest {
		names = append(names, n)
	}
	sort.Strings(names)
	for _, n := range names {
		e := latest[n]
		data, err := c.ReadFile("/" + e.Path)
		sum := sha256.Sum256(data)
		ok := err == nil && hex.EncodeToString(sum[:]) == e.SHA256
		status := "PASS"
		if !ok {
			status, fail = "FAIL", fail+1
		}
		fmt.Printf("%-5s tnfs://%s/%s (%d bytes) %v\n", status, addr, e.Path, len(data), errOrEmpty(err))
	}
	if fail > 0 {
		return 1
	}
	return 0
}

func errOrEmpty(err error) string {
	if err == nil {
		return ""
	}
	return err.Error()
}

// netgwBig is the binary resource the maux-net case downloads.
var netgwBig = func() []byte {
	b := make([]byte, 3000)
	for i := range b {
		b[i] = byte(i*13 + i>>8)
	}
	return b
}()

var prepareNetROM = sync.OnceValue(func() error {
	// maux detects the card by these four Pascal signature bytes. The
	// synthetic ROM contains no firmware and is never called by the driver.
	romdir := p("build", "romtest-net", "a2ssc")
	if err := os.MkdirAll(romdir, 0o755); err != nil {
		return err
	}
	rom := make([]byte, 2048)
	rom[0x705], rom[0x707], rom[0x70b], rom[0x70c] = 0x38, 0x18, 0x01, 0x31
	return os.WriteFile(filepath.Join(romdir, "341-0065-a.bin"), rom, 0o644)
})

// startNetGW starts HTTP and TLS fixtures and an allowlisted serial gateway
// listening where MAME's live-profile SSC connects.
func startNetGW(o *emu.Options) (func(), error) {
	if err := prepareNetROM(); err != nil {
		return nil, err
	}
	slowStarted, slowDone, fastServed := make(chan struct{}), make(chan struct{}), make(chan struct{})
	var slowOnce, doneOnce, fastOnce sync.Once
	handler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/hello":
			io.WriteString(w, "hello from the gateway\n")
		case "/big":
			w.Write(netgwBig)
		case "/slow":
			slowOnce.Do(func() { close(slowStarted) })
			defer doneOnce.Do(func() { close(slowDone) })
			select {
			case <-fastServed:
				io.WriteString(w, "slow request completed\n")
			case <-r.Context().Done():
			case <-time.After(12 * time.Second):
				http.Error(w, "fast request never reached gateway", http.StatusGatewayTimeout)
			}
		case "/fast":
			select {
			case <-slowDone:
				http.Error(w, "slow request already ended", http.StatusConflict)
				return
			default:
			}
			select {
			case <-slowStarted:
				io.WriteString(w, "fast request reached gateway\n")
				fastOnce.Do(func() { close(fastServed) })
			default:
				http.Error(w, "slow request never started", http.StatusConflict)
			}
		default:
			http.NotFound(w, r)
		}
	})
	srv := httptest.NewServer(handler)
	tlsSrv := httptest.NewTLSServer(handler)
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		srv.Close()
		tlsSrv.Close()
		return nil, err
	}
	var rules []netgw.Rule
	for _, s := range []*httptest.Server{srv, tlsSrv} {
		a := s.Listener.Addr().(*net.TCPAddr)
		bits := 128
		if a.IP.To4() != nil {
			bits = 32
		}
		rules = append(rules, netgw.Rule{CIDR: fmt.Sprintf("%s/%d", a.IP, bits), Ports: []int{a.Port}})
	}
	roots := x509.NewCertPool()
	roots.AddCert(tlsSrv.Certificate())
	go func() {
		for {
			c, err := l.Accept()
			if err != nil {
				return
			}
			go func() {
				g := netgw.New(netgw.Config{Policy: netgw.Policy{Allow: rules}, RootCAs: roots})
				defer g.Close()
				g.Serve(c)
				if os.Getenv("A2_NET_TRACE") != "" {
					fmt.Fprintf(os.Stderr, "gateway: %+v\n", g.Stats())
				}
			}()
		}
	}()
	o.Network, o.Port, o.Profile, o.RomPath = "host", l.Addr().(*net.TCPAddr).Port, "live", "roms/mame;build/romtest-net"
	o.Keys = strings.NewReplacer("@HTTP@", srv.URL, "@HTTPS@", tlsSrv.URL).Replace(o.Keys)
	return func() { l.Close(); srv.Close(); tlsSrv.Close() }, nil
}

func checkNet(r *emu.Result) []string {
	var bad []string
	txt := r.ScreenText()
	if !strings.Contains(txt, "hello from the gateway") {
		bad = append(bad, "text body not on screen")
	}
	if !strings.Contains(txt, "FujiNet status 170") {
		bad = append(bad, "404 not reported as FujiNet status 170")
	}
	return append(bad, checkNetFiles(r, map[string][]byte{"TMP/BIG": netgwBig})...)
}

func checkNetConcurrent(r *emu.Result) []string {
	return checkNetFiles(r, map[string][]byte{
		"TMP/SLOW":  []byte("slow request completed\n"),
		"TMP/FAST":  []byte("fast request reached gateway\n"),
		"TMP/COUNT": []byte("323"),
	})
}

func checkNetFiles(r *emu.Result, want map[string][]byte) []string {
	d, err := os.ReadFile(filepath.Join(r.OutDir, "disk.hdv"))
	if err != nil {
		return []string{err.Error()}
	}
	im := &prodos.Image{Data: d}
	ents, err := im.Walk()
	if err != nil {
		return []string{err.Error()}
	}
	var bad []string
	for _, e := range ents {
		expected, ok := want[e.Path]
		if !ok {
			continue
		}
		delete(want, e.Path)
		b, err := im.ReadFile(e)
		if e.Path == "TMP/COUNT" {
			for i := range b {
				b[i] &= 0x7f
			}
			b = bytes.TrimSpace(b)
		}
		if err != nil || !bytes.Equal(b, expected) {
			bad = append(bad, fmt.Sprintf("%s differs (%d bytes, want %d)", e.Path, len(b), len(expected)))
		}
	}
	for path := range want {
		bad = append(bad, path+" was not written")
	}
	return bad
}

func freePort() (int, error) {
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return 0, err
	}
	defer l.Close()
	return l.Addr().(*net.TCPAddr).Port, nil
}

// runMonitorCase runs MAME as a throttled live session (8x real time, so the
// selftest's real-time waits mean something) while `a2mon selftest` drives
// it over the serial socket; when the selftest ends, the ctl/exit file stops
// MAME and the final screen is captured.
func runMonitorCase(ctx context.Context, c emuCase, opts emu.Options, res emuCaseResult) emuCaseResult {
	fail := func(d string) emuCaseResult { res.Status, res.Detail = "fail", d; return res }
	port, err := freePort()
	if err != nil {
		return fail(err.Error())
	}
	opts.Network, opts.Port, opts.Speed = "host", port, 8
	if c.NMOS {
		opts.Speed = 3
	} else {
		opts.Frames, opts.Seconds = 1<<30, 900
		opts.Env = append(opts.Env, "A2_LIVE=1")
		opts = opts.Live()
	}
	os.MkdirAll(opts.OutDir, 0o755)
	var out strings.Builder
	args := append([]string{"-listen", fmt.Sprintf("127.0.0.1:%d", port), "-wait", "120s",
		"-o", p("build", "reports", c.Name+"-selftest.json")}, c.MonArgs...)
	monCtx, stopMonitor := context.WithCancel(ctx)
	defer stopMonitor()
	tool := "a2mon"
	if c.MonTool != "" {
		tool = c.MonTool
	}
	command := c.MonCommand
	if command == "" {
		command = "selftest"
	}
	mon := exec.CommandContext(monCtx, p("build", "tools", tool), append(args, command)...)
	mon.Stdout, mon.Stderr = &out, &out
	if err := mon.Start(); err != nil {
		return fail(err.Error())
	}
	type emuRes struct {
		r   *emu.Result
		err error
	}
	done := make(chan emuRes, 1)
	go func() { r, err := emu.Run(ctx, opts); done <- emuRes{r, err} }()
	monDone := make(chan error, 1)
	go func() { monDone <- mon.Wait() }()
	var merr error
	var er emuRes
	select {
	case merr = <-monDone:
	case er = <-done:
		if er.err != nil {
			stopMonitor()
			<-monDone
			return fail(er.err.Error())
		}
		merr = <-monDone
	}
	// Stop the live session: the harness polls ctl/ every 15 frames. Keep
	// re-writing the request -- if a2mon failed fast, emu-run.sh may still
	// be recreating the output directory and would delete a single write.
	deadline := time.After(60 * time.Second)
	tick := time.NewTicker(2 * time.Second)
	defer tick.Stop()
	for stopped := er.r != nil; !stopped; {
		if !c.NMOS {
			os.MkdirAll(filepath.Join(opts.OutDir, "ctl"), 0o755)
			os.WriteFile(filepath.Join(opts.OutDir, "ctl", "exit"), nil, 0o644)
		}
		select {
		case er = <-done:
			stopped = true
		case <-tick.C:
		case <-deadline:
			return fail("live MAME session did not exit after the selftest")
		}
	}
	os.WriteFile(filepath.Join(opts.OutDir, "a2mon-selftest.txt"), []byte(out.String()), 0o644)
	if merr != nil {
		return fail("a2mon selftest: " + strings.ReplaceAll(strings.TrimSpace(out.String()), "\n", " | "))
	}
	if er.err != nil {
		return fail(er.err.Error())
	}
	for _, w := range c.MonExpect {
		if !strings.Contains(out.String(), w) {
			return fail(fmt.Sprintf("selftest output lacks %q", w))
		}
	}
	for _, w := range c.MonReject {
		if strings.Contains(out.String(), w) {
			return fail(fmt.Sprintf("selftest output contains %q", w))
		}
	}
	if c.NMOS {
		var lines []string
		for _, line := range er.r.Text40 {
			lines = append(lines, strings.TrimSpace(strings.TrimPrefix(strings.TrimSpace(line), "]")))
		}
		screen := strings.Join(lines, "\n")
		for _, want := range c.Screen {
			if !strings.Contains(screen, want) {
				return fail(fmt.Sprintf("stock Applesoft screen lacks %q after monitor return", want))
			}
		}
	}
	res.Status, res.Pass = "pass", true
	res.Detail = fmt.Sprintf("%d selftest steps", strings.Count(out.String(), "PASS"))
	res.Screenshot, res.Screen, res.Switches = er.r.Screenshot, er.r.Screen, er.r.Switches
	if c.NMOS {
		res.Screen = er.r.Text40
	}
	return res
}

// mauxByeCase (A2-581, default since A2-582): `bye /mnt/MAUX/TENANT.SYSTEM`,
// then the relaunched shell answers `ls` and `echo`, on the target
// (Mockingboard) tier. It needs maux patch 0017: without it TMR_REARM leaves
// K_IRQ_HOOK on TIMER_ISR_NOP after bye, T1 is never acked and the machine
// sits in an IRQ storm (A2-581). The checks mirror maux check_mame.py's bye
// phase: the return line, the tenant's BYE.MARK, and a shell that answers
// afterwards. (The mouse VBL tier that check_mame.py uses needs the a2mouse
// romset, which roms/mame does not carry.)
func mauxByeCase() emuCase {
	return emuCase{Name: "maux-bye", Frames: 2700, Disk: "build/disks/maux-patched.po", Profile: "target",
		Env:  []string{"A2_CAPS=off", "A2_KEY_DELAY=1200", "A2_POST_FRAMES=1200"},
		Keys: "pwd\r{w:200}bye /mnt/MAUX/TENANT.SYSTEM\r{w:900}ls /mnt/MAUX\r{w:300}echo BYE-ALIVE\r",
		Post: func(r *emu.Result) []string {
			var bad []string
			rows := map[string]bool{}
			for _, l := range r.Screen {
				rows[strings.ToLower(strings.TrimSpace(l))] = true
			}
			blob := strings.ToLower(r.ScreenText())
			if !rows["welcome back."] {
				bad = append(bad, "missing the return line 'Welcome back.'")
			}
			if !strings.Contains(blob, "bye.mark") {
				bad = append(bad, "missing the tenant's BYE.MARK in ls /mnt/MAUX")
			}
			if !rows["bye-alive"] {
				bad = append(bad, "shell did not answer after bye (no BYE-ALIVE row)")
			}
			return bad
		}}
}

// mauxMinixRWCase (A2-625): the read-write Minix mount (maux patches 0021 +
// 0022, VFS b59-patches through 0008) on the same card. Writes a new file
// with a redirect (CREATE, OPEN, SET_EOF 0, WRITE, CLOSE) and reads it back,
// copies the ProDOS /bin/sh onto the mount and cksums the copy, truncates and
// rewrites an existing file through a redirect, removes the new file, and
// checks ProDOS still reads and writes in the same session. Post then runs
// scripts/check-minix-rw-run.py on the run's unit 2: both fscks clean and
// every file's bytes as expected. Opt-in by name (-only maux-minix-rw). STK
// taps as in maux-minix, for the write path's stack high-water mark.
func mauxMinixRWCase() emuCase {
	return emuCase{Name: "maux-minix-rw", Frames: 15000, Disk: "build/disks/maux-minix-card.hdv", Profile: "target",
		Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=1500", "A2_POST_FRAMES=1500",
			"A2_TIMELINE_BOOT=1", "A2_TIMELINE_REGISTERS=1", "A2_TIMELINE=STK:0140:C0",
			// instruction trace over the first writes (CREATE/OPEN/SET_EOF/
			// WRITE/CLOSE, the read-back, cp's start) for the masked stretches
			"A2_PROFILE=/work/build/emu/maux-minix-rw/trace.log",
			"A2_PROFILE_START=frame:2700", "A2_PROFILE_STOP=frame:4300"},
		Keys: "cat /mnt/MINIX/HELLO\r{w:400}cksum /mnt/MINIX/BIN/MID.BIN\r{w:900}" +
			"echo x > /mnt/MINIX/NEW\r{w:600}cat /mnt/MINIX/NEW\r{w:300}" +
			"cp /bin/sh /mnt/MINIX/SH.CP\r{w:4000}cksum /mnt/MINIX/SH.CP\r{w:3000}" +
			"echo trunc > /mnt/MINIX/HELLO\r{w:600}cat /mnt/MINIX/HELLO\r{w:300}" +
			"rm /mnt/MINIX/NEW\r{w:400}cat /mnt/MINIX/NEW\r{w:300}" +
			"echo PRODOS-OK > /tmp/p; cat /tmp/p\r{w:400}echo RW-DONE\r",
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			for _, want := range []string{
				"hello from pdcp",
				"3071606712 10240 /mnt/MINIX/BIN/MID.BIN",
				"1483591091 37647 /mnt/MINIX/SH.CP",
				"trunc",
				"cat: cannot open /mnt/MINIX/NEW",
				"PRODOS-OK",
				"RW-DONE",
			} {
				if !strings.Contains(txt, want) {
					bad = append(bad, "screen lacks "+want)
				}
			}
			out, err := exec.Command("python3", "-B", "scripts/check-minix-rw-run.py", r.OutDir).CombinedOutput()
			if err != nil {
				bad = append(bad, "unit-2 host check failed:\n"+string(out))
			}
			return bad
		}}
}

// mauxMinixCase (A2-587): the read-only Minix v2 mount (maux patch 0018 +
// the VRES/VBOOT glue) on the A2-582 single-card layout, built by
// scripts/build-maux-vfs.sh: unit 1 = the play volume with VBOOT, VRES and
// B59VFS, unit 2 = an a2minix import-po image. Opt-in by name (-only
// maux-minix): its disk is not a Makefile product. Reads a one-block and a
// ten-block Minix file (cksum against the host), sizes one through
// find -size (GET_FILE_INFO + OPEN + GET_EOF), lists one (ls -l), and checks
// the error paths (missing file, write refused) and that ProDOS still reads
// and writes in the same session. The STK taps record every main page-1
// write (the whole stack page) for the stack high-water mark.
func mauxMinixCase() emuCase {
	return emuCase{Name: "maux-minix", Frames: 6600, Disk: "build/disks/maux-minix-card.hdv", Profile: "target",
		Env: []string{"A2_CAPS=off", "A2_KEY_DELAY=1500", "A2_POST_FRAMES=1500",
			"A2_TIMELINE_BOOT=1", "A2_TIMELINE_REGISTERS=1", "A2_TIMELINE=STK:0140:C0"},
		Keys: "cat /mnt/MINIX/HELLO\r{w:400}cksum /mnt/MINIX/BIN/MID.BIN\r{w:900}" +
			"find /mnt/MINIX/BIN/MID.BIN -size 10240c\r{w:600}ls -l /mnt/MINIX/HELLO\r{w:400}" +
			"cat /mnt/MINIX/NOPE\r{w:300}echo x > /mnt/MINIX/HELLO\r{w:300}" +
			"echo PRODOS-OK > /tmp/p; cat /tmp/p\r{w:400}echo MINIX-DONE\r",
		Post: func(r *emu.Result) []string {
			txt := r.ScreenText()
			var bad []string
			for _, want := range []string{
				"hello from pdcp",
				"3071606712 10240 /mnt/MINIX/BIN/MID.BIN",
				"cat: cannot open /mnt/MINIX/NOPE",
				"PRODOS-OK",
				"MINIX-DONE",
			} {
				if !strings.Contains(txt, want) {
					bad = append(bad, "screen lacks "+want)
				}
			}
			found := false
			for _, l := range r.Screen {
				if strings.TrimSpace(l) == "/mnt/MINIX/BIN/MID.BIN" {
					found = true
				}
			}
			if !found {
				bad = append(bad, "find -size 10240c did not print the path")
			}
			return bad
		}}
}
