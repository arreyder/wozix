package main

import (
	"context"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"apple2-lab/internal/emu"
	"apple2-lab/internal/netgw"
	"apple2-lab/internal/prodos"
)

const tcpFixtureBytes = 768

type tcpFixture struct {
	scale *scaleRecorder
	stats func() netgw.Stats
	check func(netgw.Stats) []string
	stop  func()
}

// tcpListen serves loopback clients with independent connections. All
// handlers have deadlines so a failed guest cannot wedge the fixture.
func tcpListen(handler func(*net.TCPConn)) (*net.TCPListener, error) {
	l, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		return nil, err
	}
	go func() {
		for {
			c, err := l.AcceptTCP()
			if err != nil {
				return
			}
			go func() {
				defer c.Close()
				c.SetDeadline(time.Now().Add(2 * time.Minute))
				handler(c)
			}()
		}
	}()
	return l, nil
}

func tcpURL(l net.Listener) string { return "tcp://" + l.Addr().String() }

func tcpRule(l net.Listener) netgw.Rule {
	return netgw.Rule{CIDR: "127.0.0.1/32", Ports: []int{l.Addr().(*net.TCPAddr).Port}}
}

func useSerialFixture(o *emu.Options, l net.Listener) {
	o.Network, o.Port, o.Profile, o.RomPath = "host", l.Addr().(*net.TCPAddr).Port, "live", "roms/mame;build/romtest-net"
}

func startTCPFixture(ctx context.Context, o *emu.Options, mode string) (*tcpFixture, error) {
	if err := prepareNetROM(); err != nil {
		return nil, err
	}
	switch mode {
	case "echo":
		return startTCPEcho(ctx, o)
	case "life":
		return startTCPLifecycle(ctx, o)
	case "restart":
		return startTCPRestart(ctx, o)
	case "scale", "scale-audit":
		return startTCPScale(ctx, o, mode == "scale-audit")
	case "a2cc":
		return startA2CCFixture(ctx, o)
	default:
		return nil, fmt.Errorf("unknown TCP fixture mode %q", mode)
	}
}

func configureNetProfile(o *emu.Options) error {
	if spec := os.Getenv("A2_TIMELINE"); spec != "" {
		o.Env = append(o.Env, "A2_TIMELINE="+spec)
		for _, k := range []string{"A2_TIMELINE_BOOT", "A2_TIMELINE_REGISTERS", "A2_TIMELINE_ALL_BANKS", "A2_TIMELINE_SNAPSHOT", "A2_TIMELINE_SNAPSHOT_EVENTS"} {
			if v := os.Getenv(k); v != "" {
				o.Env = append(o.Env, k+"="+v)
			}
		}
	}
	if window := os.Getenv("A2_NET_PROFILE"); window != "" {
		first, last, ok := strings.Cut(window, ":")
		a, errA := strconv.Atoi(first)
		b, errB := strconv.Atoi(last)
		start, stop := "frame:"+first, "frame:"+last
		if window == "transfer" {
			start, stop = "mark:201", "mark:202"
			// MAME's debugger may run much slower than real time while
			// logging every instruction and serial access in the transfer.
			o.Seconds = 420
		} else if !ok || errA != nil || errB != nil || a < 1 || b <= a || b > o.Frames {
			return fmt.Errorf("A2_NET_PROFILE needs START:END in emulated frames")
		}
		dir, err := filepath.Rel(root, o.OutDir)
		if err != nil {
			return err
		}
		o.Env = append(o.Env, "A2_PROFILE=/work/"+filepath.ToSlash(filepath.Join(dir, "network.trace")),
			"A2_PROFILE_START="+start, "A2_PROFILE_STOP="+stop)
		if io := os.Getenv("A2_PROFILE_IO"); io != "" {
			o.Env = append(o.Env, "A2_PROFILE_IO="+io)
		}
	}
	return nil
}

func startTCPEcho(ctx context.Context, o *emu.Options) (*tcpFixture, error) {
	if err := configureNetProfile(o); err != nil {
		return nil, err
	}
	both := make(chan struct{})
	var mu sync.Mutex
	var accepted int
	echo, err := tcpListen(func(c *net.TCPConn) {
		mu.Lock()
		accepted++
		if accepted == 2 {
			close(both)
		}
		mu.Unlock()
		// A sequential implementation can't reach the second connection
		// while the first one is waiting for its echo.
		select {
		case <-both:
		case <-ctx.Done():
			return
		}
		var b [47]byte
		for {
			n, err := c.Read(b[:])
			if n != 0 {
				time.Sleep(4 * time.Millisecond)
				if _, err := c.Write(b[:n]); err != nil {
					return
				}
			}
			if err != nil {
				return
			}
		}
	})
	if err != nil {
		return nil, err
	}
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		echo.Close()
		return nil, err
	}
	var traceMu sync.Mutex
	var traceBuf strings.Builder
	traceOn := os.Getenv("A2_TIMELINE") != "" && o.OutDir != ""
	t0 := time.Now()
	tracef := func(f string, a ...any) {
		if !traceOn {
			return
		}
		traceMu.Lock()
		fmt.Fprintf(&traceBuf, "+%.6fs ", time.Since(t0).Seconds())
		fmt.Fprintf(&traceBuf, f, a...)
		traceBuf.WriteByte('\n')
		traceMu.Unlock()
	}
	flushTrace := func() {
		if !traceOn {
			return
		}
		traceMu.Lock()
		text := traceBuf.String()
		traceMu.Unlock()
		_ = os.WriteFile(filepath.Join(o.OutDir, "netgw.log"), []byte(text), 0o644)
	}
	g := netgw.New(netgw.Config{Policy: netgw.Policy{Allow: []netgw.Rule{tcpRule(echo)}}, BufSize: 256, OutSize: 64, Log: tracef})
	go func() {
		c, err := l.Accept()
		if err == nil {
			stop := context.AfterFunc(ctx, func() { c.Close() })
			var rw io.ReadWriteCloser = c
			if traceOn {
				rw = &wireTraceConn{ReadWriteCloser: c, logf: tracef}
			}
			g.Serve(rw)
			flushTrace()
			stop()
		}
	}()
	useSerialFixture(o, l)
	o.Keys = strings.ReplaceAll(o.Keys, "@ECHO@", tcpURL(echo))
	return &tcpFixture{stats: g.Stats, check: func(s netgw.Stats) []string { flushTrace(); return checkTCPEchoStats(s) }, stop: func() { l.Close(); g.Close(); echo.Close(); flushTrace() }}, nil
}

type wireTraceConn struct {
	io.ReadWriteCloser
	logf func(string, ...any)
}

func (w *wireTraceConn) Read(p []byte) (int, error) {
	n, err := w.ReadWriteCloser.Read(p)
	if n > 0 {
		w.logf("wire<-apple (%dB): % x", n, p[:n])
	}
	if err != nil {
		w.logf("wire<-apple err: %v", err)
	}
	return n, err
}

func (w *wireTraceConn) Write(p []byte) (int, error) {
	n, err := w.ReadWriteCloser.Write(p)
	if n > 0 {
		w.logf("wire->apple (%dB): % x", n, p[:n])
	}
	if err != nil {
		w.logf("wire->apple err: %v", err)
	}
	return n, err
}

func checkTCPEcho(r *emu.Result) []string {
	data, err := os.ReadFile(p("benchmarks", "fixtures", "rand4k.bin"))
	if err != nil {
		return []string{err.Error()}
	}
	bad := checkNetFiles(r, map[string][]byte{"TMP/ONE": data[:tcpFixtureBytes], "TMP/TWO": data[:tcpFixtureBytes]})
	bad = append(bad, checkTCPClientLogs(readTCPClientLogs(r))...)
	return append(bad, checkBsort(r)...)
}

// The two TCP clients run concurrently and write their verbose summaries to
// stderr. On the shared console those writes interleave mid-line ("0 dro" +
// the other client's text), so a contiguous-string match on the screen
// falsely failed runs where both transfers were clean (A2-374). The case
// therefore redirects each client's stdout and stderr to its own file and
// the check reads those files: one summary per client, never interleaved.
var tcpClientLogPaths = []string{"TMP/LOG1", "TMP/LOG2"}

var (
	tcpStatsLine = regexp.MustCompile(`(?m)^anc: tx (\d+) rx (\d+), (\d+) ticks, (\d+) frames$`)
	tcpSSCLine   = regexp.MustCompile(`(?m)^SSC: (\d+) IRQs, (\d+) overruns, (\d+) drops$`)
	tcpFailLine  = regexp.MustCompile(`(?m)^anc: .*\(status \d+\)$`)
)

func readTCPClientLogs(r *emu.Result) map[string]string {
	logs := map[string]string{}
	data, err := os.ReadFile(filepath.Join(r.OutDir, "disk.hdv"))
	if err != nil {
		return logs
	}
	disk := &prodos.Image{Data: data}
	files, err := disk.Walk()
	if err != nil {
		return logs
	}
	for _, path := range tcpClientLogPaths {
		if text, ok := readDiskText(disk, files, path); ok {
			logs[path] = text
		}
	}
	return logs
}

// checkTCPClientLogs fails closed: each client log must exist, hold exactly
// one well-formed transfer summary and one SSC counter line with zero
// overruns and zero ring drops, and no error line. A truncated, duplicated
// or garbled line is a failure, never a pass.
func checkTCPClientLogs(logs map[string]string) []string {
	var bad []string
	for _, path := range tcpClientLogPaths {
		text, ok := logs[path]
		if !ok {
			bad = append(bad, path+" was not written")
			continue
		}
		if m := tcpFailLine.FindString(text); m != "" {
			bad = append(bad, fmt.Sprintf("%s: client failed: %q", path, m))
		}
		if n := len(tcpStatsLine.FindAllString(text, -1)); n != 1 {
			bad = append(bad, fmt.Sprintf("%s: want exactly one transfer summary, found %d", path, n))
		}
		ssc := tcpSSCLine.FindAllStringSubmatch(text, -1)
		if len(ssc) != 1 {
			bad = append(bad, fmt.Sprintf("%s: want exactly one SSC counter line, found %d", path, len(ssc)))
			continue
		}
		if ssc[0][2] != "0" || ssc[0][3] != "0" {
			bad = append(bad, fmt.Sprintf("%s: SSC reports %s overruns, %s drops (want 0, 0)", path, ssc[0][2], ssc[0][3]))
		}
	}
	return bad
}

type tickProbe struct {
	Samples int `json:"samples"`
	Ticks   int `json:"total_ticks"`
	MaxGap  int `json:"max_gap_ticks"`
}

func readTickProbes(r *emu.Result) (map[string]tickProbe, error) {
	data, err := os.ReadFile(filepath.Join(r.OutDir, "disk.hdv"))
	if err != nil {
		return nil, err
	}
	disk := &prodos.Image{Data: data}
	files, err := disk.Walk()
	if err != nil {
		return nil, err
	}
	names := map[string]string{"TMP/BASE": "idle", "TMP/TICKS": "tcp_and_sort"}
	probes := make(map[string]tickProbe)
	for _, file := range files {
		if name, ok := names[file.Path]; ok {
			b, err := disk.ReadFile(file)
			if err != nil {
				return nil, err
			}
			msg, _ := mauxText(b)
			var probe tickProbe
			if _, err := fmt.Sscanf(msg, "ticks %d %d %d", &probe.Samples, &probe.Ticks, &probe.MaxGap); err != nil || probe.Samples != 300 {
				return nil, fmt.Errorf("invalid scheduler probe %s: %q", name, msg)
			}
			probes[name] = probe
		}
	}
	if len(probes) != 2 {
		return nil, fmt.Errorf("missing idle or mixed-load scheduler probe")
	}
	return probes, nil
}

func checkTCPEchoStats(s netgw.Stats) []string {
	if s.MaxActive != 2 || s.Active != 0 || s.BytesFromApple != 2*tcpFixtureBytes || s.BytesToApple != 2*tcpFixtureBytes || s.MaxTxBuffered != 64 {
		return []string{fmt.Sprintf("TCP concurrency, queue or transfer counters differ: %+v", s)}
	}
	return nil
}

func checkTCPMessage(message string) func(*emu.Result) []string {
	return func(r *emu.Result) []string {
		if !strings.Contains(r.ScreenText(), message) {
			return []string{"missing " + message}
		}
		return nil
	}
}

// The native client sees three distinct local endpoints: a slow peer,
// a peer that sends a binary prefix then resets, and a closed TCP port.
func startTCPLifecycle(ctx context.Context, o *emu.Options) (*tcpFixture, error) {
	var holdClosed atomic.Int32
	var resetTrigger, resetSent atomic.Int32
	hold, err := tcpListen(func(c *net.TCPConn) {
		if _, err := io.Copy(io.Discard, c); err == nil {
			holdClosed.Add(1)
		}
	})
	if err != nil {
		return nil, err
	}
	reset, err := tcpListen(func(c *net.TCPConn) {
		var trigger [1]byte
		if _, err := io.ReadFull(c, trigger[:]); err == nil {
			resetTrigger.Store(int32(trigger[0]))
			if n, err := c.Write([]byte{0, 0x7E, 0xFF, 0x16, 0x13}); err == nil {
				resetSent.Store(int32(n))
			}
			time.Sleep(250 * time.Millisecond)
			c.SetLinger(0)
		}
	})
	if err != nil {
		hold.Close()
		return nil, err
	}
	closed, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		reset.Close()
		hold.Close()
		return nil, err
	}
	denyPort := tcpRule(closed)
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	closed.Close()
	if err != nil {
		reset.Close()
		hold.Close()
		return nil, err
	}
	g := netgw.New(netgw.Config{
		Policy:      netgw.Policy{Allow: []netgw.Rule{tcpRule(hold), tcpRule(reset), denyPort}},
		IdleTimeout: 2500 * time.Millisecond,
	})
	go func() {
		c, err := l.Accept()
		if err == nil {
			stop := context.AfterFunc(ctx, func() { c.Close() })
			g.Serve(c)
			stop()
		}
	}()
	useSerialFixture(o, l)
	o.Keys = strings.NewReplacer("@HOLD@", strconv.Itoa(tcpRule(hold).Ports[0]),
		"@RESET@", strconv.Itoa(tcpRule(reset).Ports[0]), "@REFUSE@", strconv.Itoa(denyPort.Ports[0])).Replace(o.Keys)
	return &tcpFixture{
		stats: g.Stats, stop: func() { l.Close(); g.Close(); reset.Close(); hold.Close() },
		check: func(s netgw.Stats) []string {
			var bad []string
			if s.Active != 0 || s.IdleClosed != 1 || s.BytesToApple != 5 || s.BytesFromApple != 1 || holdClosed.Load() != 5 {
				bad = append(bad, fmt.Sprintf("lifecycle counters differ (hold sockets closed %d): %+v", holdClosed.Load(), s))
			}
			if trigger, sent := resetTrigger.Load(), resetSent.Load(); trigger != '!' || sent != 5 {
				bad = append(bad, fmt.Sprintf("reset peer saw trigger %#02x and sent %d bytes, want '!' and 5 bytes", trigger, sent))
			}
			return bad
		},
	}, nil
}

// Keep the emulated bitbanger socket attached while replacing the actual
// a2netgw process, just as a serial adapter survives a process failure.
func startTCPRestart(ctx context.Context, o *emu.Options) (*tcpFixture, error) {
	if _, err := os.Stat(p("build", "tools", "a2netgw")); err != nil {
		return nil, fmt.Errorf("build a2netgw before the restart test: %w", err)
	}
	var triggerByte atomic.Int32
	crash, err := tcpListen(func(c *net.TCPConn) {
		var trigger [1]byte
		if _, err := io.ReadFull(c, trigger[:]); err == nil {
			// Encode presence independently of the byte's value.
			triggerByte.Store(int32(trigger[0]) + 1)
			io.Copy(io.Discard, c)
		}
	})
	if err != nil {
		return nil, err
	}
	var replacementPeer scaleRecorder
	echo, err := tcpListen(replacementPeer.echo)
	if err != nil {
		crash.Close()
		return nil, err
	}
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		crash.Close()
		echo.Close()
		return nil, err
	}
	ctx, cancel := context.WithCancel(ctx)
	var killed, restarted atomic.Bool
	go func() {
		wire, err := l.Accept()
		if err != nil {
			return
		}
		defer wire.Close()
		stop := context.AfterFunc(ctx, func() { wire.Close() })
		defer stop()
		var mu sync.Mutex
		first, err := startGatewayProcess(ctx, wire, crash, echo)
		if err != nil {
			return
		}
		current := first
		cut := make(chan struct{})
		var killOnce sync.Once
		go func() {
			select {
			case <-cut:
			case <-ctx.Done():
				return
			}
			mu.Lock()
			current = nil
			mu.Unlock()
			if first.proc.Process.Kill() == nil {
				<-first.done
				killed.Store(true)
			}
			select {
			case <-time.After(2400 * time.Millisecond):
			case <-ctx.Done():
				return
			}
			replacement, err := startGatewayProcess(ctx, wire, crash, echo)
			if err == nil {
				mu.Lock()
				current = replacement
				mu.Unlock()
				restarted.Store(true)
			}
		}()
		var buf [256]byte
		var decoder netgw.Decoder
		for {
			n, err := wire.Read(buf[:])
			mu.Lock()
			worker := current
			mu.Unlock()
			if n > 0 && worker != nil {
				worker.input.Write(buf[:n])
				// The peer has the trigger and the Apple has issued its
				// first read. Cut the worker before the credit-paced reply.
				if worker == first {
					for _, b := range buf[:n] {
						if f, _ := decoder.Feed(b); f != nil && f.Cmd == netgw.CmdRead && triggerByte.Load() != 0 {
							killOnce.Do(func() { close(cut) })
						}
					}
				}
			}
			if err != nil {
				return
			}
		}
	}()
	useSerialFixture(o, l)
	o.Keys = strings.NewReplacer("@CRASH@", strconv.Itoa(tcpRule(crash).Ports[0]),
		"@AFTER@", strconv.Itoa(tcpRule(echo).Ports[0])).Replace(o.Keys)
	return &tcpFixture{
		stop: func() { cancel(); l.Close(); crash.Close(); echo.Close() },
		check: func(netgw.Stats) []string {
			var bad []string
			if !killed.Load() || !restarted.Load() {
				bad = append(bad, "the gateway worker was not killed and replaced")
			}
			if trigger := triggerByte.Load() - 1; trigger != '!' {
				bad = append(bad, fmt.Sprintf("pre-restart peer saw trigger %d, want %d ('!')", trigger, '!'))
			}
			return append(bad, checkReplacementEcho(replacementPeer.snapshot().Peers)...)
		},
	}, nil
}

type gatewayProcess struct {
	proc  *exec.Cmd
	input io.WriteCloser
	done  chan struct{}
}

func startGatewayProcess(ctx context.Context, wire io.Writer, peers ...net.Listener) (*gatewayProcess, error) {
	args := []string{"-stdio"}
	for _, peer := range peers {
		args = append(args, "-allow", fmt.Sprintf("127.0.0.1/32:%d", tcpRule(peer).Ports[0]))
	}
	cmd := exec.CommandContext(ctx, p("build", "tools", "a2netgw"), args...)
	in, err := cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	out, err := cmd.StdoutPipe()
	if err != nil {
		in.Close()
		return nil, err
	}
	cmd.Stderr = os.Stderr
	if err := cmd.Start(); err != nil {
		in.Close()
		out.Close()
		return nil, err
	}
	done := make(chan struct{})
	go func() {
		defer close(done)
		io.Copy(wire, out)
		cmd.Wait()
	}()
	return &gatewayProcess{proc: cmd, input: in, done: done}, nil
}

func startTCPScale(ctx context.Context, o *emu.Options, record bool) (*tcpFixture, error) {
	var audit *scaleRecorder
	if record {
		audit = &scaleRecorder{}
		if spec := os.Getenv("A2_TIMELINE"); spec != "" {
			o.Env = append(o.Env, "A2_TIMELINE="+spec, "A2_TIMELINE_BOOT=1", "A2_TIMELINE_ALL_BANKS=1", "A2_TIMELINE_REGISTERS=1")
		}
	}
	release := make(chan struct{})
	echo, err := tcpListen(func(c *net.TCPConn) {
		if audit != nil {
			audit.mu.Lock()
			audit.PeerAccepted++
			audit.mu.Unlock()
		}
		select {
		case <-release:
			if audit != nil {
				audit.echo(c)
			} else {
				io.Copy(c, c)
			}
		case <-ctx.Done():
		}
	})
	if err != nil {
		return nil, err
	}
	l, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		echo.Close()
		return nil, err
	}
	g := netgw.New(netgw.Config{Policy: netgw.Policy{Allow: []netgw.Rule{tcpRule(echo)}}})
	go func() {
		c, err := l.Accept()
		if err == nil {
			stop := context.AfterFunc(ctx, func() { c.Close() })
			if audit != nil {
				g.Serve(&scaleSerial{ReadWriteCloser: c, audit: audit})
			} else {
				g.Serve(c)
			}
			stop()
		}
	}()
	go func() {
		tick := time.NewTicker(20 * time.Millisecond)
		defer tick.Stop()
		for {
			select {
			case <-tick.C:
				if g.Stats().NoBuffers > 0 {
					close(release)
					return
				}
			case <-ctx.Done():
				return
			}
		}
	}()
	useSerialFixture(o, l)
	o.Keys = strings.ReplaceAll(o.Keys, "@SCALE@", strconv.Itoa(tcpRule(echo).Ports[0]))
	return &tcpFixture{
		scale: audit, stats: g.Stats, stop: func() { l.Close(); g.Close(); echo.Close() },
		check: func(s netgw.Stats) []string {
			if s.MaxActive != 8 || s.NoBuffers != 1 || s.Active != 0 || s.Opens != 9 || s.BytesToApple != 9 || s.BytesFromApple != 9 {
				return []string{fmt.Sprintf("TCP scale counters differ: %+v", s)}
			}
			return nil
		},
	}, nil
}

// An echo successfully written to the replacement peer socket establishes the
// peer-side exchange and FIN. It cannot attest to the guest's final read.
func checkReplacementEcho(peers []scalePeer) []string {
	if len(peers) == 1 {
		r := peers[0]
		if r.Prefix == "52" && r.ReceivedBytes == 1 && r.EchoedBytes == 1 && r.EOF && r.Error == "" {
			return nil
		}
	}
	return []string{fmt.Sprintf("post-restart peer must receive and echo exactly 'R' and see EOF: %+v", peers)}
}
