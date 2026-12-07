package main

// A2-398: standalone physical/loopback host-peer mode for `a2test a2cc-peer`.
// Serves the exact fresh-cache sandboxed a2cc (ccsvc) + a single-rule loopback
// netgw gateway over -serial (9600 8N1, shared A2_SERIAL_LOCK flock) or -listen,
// recording gateway stats and every cached compile's BuildID/exit/SHA-256 in a
// structured JSON report for M4 Step 14's byte-exactness check.

import (
	"context"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/ccsvc"
	"apple2-lab/internal/netgw"
)

type a2ccWireFrame struct {
	Direction string `json:"direction"`
	PID       byte   `json:"pid"`
	Sequence  uint16 `json:"sequence"`
	Command   string `json:"command"`
	Conn      byte   `json:"conn"`
}

type a2ccWire struct {
	io.ReadWriteCloser
	mu     sync.Mutex
	in     netgw.Decoder
	out    netgw.Decoder
	Frames []a2ccWireFrame
	Bad    int
}

func (w *a2ccWire) record(d *netgw.Decoder, dir string, data []byte) {
	for _, b := range data {
		f, err := d.Feed(b)
		if f == nil && err == nil {
			continue
		}
		w.mu.Lock()
		if err != nil {
			w.Bad++
		} else {
			w.Frames = append(w.Frames, a2ccWireFrame{Direction: dir, PID: f.Pid, Sequence: f.Seq,
				Command: string(f.Cmd & 0x7f), Conn: f.Conn})
		}
		w.mu.Unlock()
	}
}

func (w *a2ccWire) Read(p []byte) (int, error) {
	n, err := w.ReadWriteCloser.Read(p)
	w.record(&w.in, "request", p[:n])
	return n, err
}

func (w *a2ccWire) Write(p []byte) (int, error) {
	n, err := w.ReadWriteCloser.Write(p)
	w.record(&w.out, "reply", p[:n])
	return n, err
}

// a2ccPeerLock mirrors the repository's shared serial-lock contract.
func a2ccPeerLock() (func(), error) {
	if os.Getenv("A2_SERIAL_LOCK_HELD") == "1" {
		return func() {}, nil
	}
	path := os.Getenv("A2_SERIAL_LOCK")
	if path == "none" {
		return func() {}, nil
	}
	if path == "" {
		shared := "~/wozix/build/run"
		if st, err := os.Stat(shared); err == nil && st.IsDir() {
			path = filepath.Join(shared, "physical-ttyUSB0.lock")
		} else {
			path = p("build", "run", "physical-ttyUSB0.lock")
		}
	}
	os.MkdirAll(filepath.Dir(path), 0o755)
	f, err := os.OpenFile(path, os.O_RDONLY|os.O_CREATE, 0o644)
	if err != nil {
		return nil, err
	}
	if err := syscall.Flock(int(f.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		f.Close()
		return nil, fmt.Errorf("serial device is owned by another session (%s): %w", path, err)
	}
	return func() { f.Close() }, nil
}

type a2ccPeerRecord struct {
	BuildID     string `json:"build_id"`
	ExitCode    int    `json:"exit_code"`
	SHA256      string `json:"output_sha256,omitempty"`
	OutputBytes int    `json:"output_bytes"`
	RawSize     int    `json:"raw_size"`
	CreatedAt   string `json:"created_at"`
}

type a2ccPeerReport struct {
	Status        string           `json:"status"`
	Pass          bool             `json:"pass"`
	Detail        string           `json:"detail,omitempty"`
	Gateway       *netgw.Stats     `json:"gateway,omitempty"`
	WireFrames    int              `json:"wire_frames"`
	InvalidFrames int              `json:"invalid_frames"`
	Requests      int              `json:"requests"`
	Replies       int              `json:"replies"`
	Service       ccsvc.Stats      `json:"service"`
	Compiles      []a2ccPeerRecord `json:"compiles"`
}

// cacheRecords walks the fresh cache for completed build metas (the ordered
// compile audit for M4 Step 14).
func cacheRecords(cacheDir string) []a2ccPeerRecord {
	var out []a2ccPeerRecord
	entries, _ := os.ReadDir(cacheDir)
	for _, e := range entries {
		if !e.IsDir() {
			continue
		}
		b, err := os.ReadFile(filepath.Join(cacheDir, e.Name(), "meta.json"))
		if err != nil {
			continue
		}
		var meta ccsvc.BuildMeta
		if json.Unmarshal(b, &meta) != nil {
			continue
		}
		rec := a2ccPeerRecord{BuildID: meta.BuildID, ExitCode: meta.ExitCode, SHA256: meta.SHA256,
			RawSize: meta.RawSize, CreatedAt: meta.CreatedAt}
		if bin, err := os.ReadFile(filepath.Join(cacheDir, e.Name(), "bin")); err == nil {
			rec.OutputBytes = len(bin)
		}
		out = append(out, rec)
	}
	return out
}

func runA2CCPeer(serialDev, listen, report string, timeout time.Duration, ccPort int, cacheDir, ccRoot string) int {
	if (serialDev == "") == (listen == "") {
		fmt.Fprintln(os.Stderr, "a2cc-peer: exactly one of -serial or -listen is required")
		return 2
	}
	if listen != "" {
		host, _, err := net.SplitHostPort(listen)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 2
		}
		if ip := net.ParseIP(host); host != "localhost" && (ip == nil || !ip.IsLoopback()) {
			fmt.Fprintln(os.Stderr, "a2cc-peer: -listen host must be loopback")
			return 2
		}
	}
	base, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	ctx, cancel := context.WithTimeout(base, timeout)
	defer cancel()

	// Fresh isolated cache: deterministic cold cache unless -cache is explicit.
	if cacheDir == "" {
		d, err := os.MkdirTemp("", "a2cc-peer-cache-")
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 1
		}
		cacheDir = d
		defer os.RemoveAll(cacheDir)
	}
	svc, err := ccsvc.New(ccsvc.Config{Root: ccRoot, CacheDir: cacheDir, Timeout: 30 * time.Second, MaxJobs: 2})
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer svc.Close()
	ccLis, err := net.Listen("tcp4", fmt.Sprintf("127.0.0.1:%d", ccPort))
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer ccLis.Close()
	go svc.Serve(ctx, ccLis)

	// Link: serial device (with shared flock) or a loopback TCP bridge.
	var link io.ReadWriteCloser
	if listen != "" {
		l, err := net.Listen("tcp", listen)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 1
		}
		defer l.Close()
		fmt.Printf("LISTEN_ADDR=%s\n", l.Addr())
		fmt.Printf("A2CC_ADDR=%s\n", ccLis.Addr())
		fmt.Printf("A2CC_PORT=%d\n", ccLis.Addr().(*net.TCPAddr).Port)
		fmt.Printf("GUEST_CMD=cc --port %d\n", ccLis.Addr().(*net.TCPAddr).Port)
		context.AfterFunc(ctx, func() { l.Close() })
		c, err := l.Accept()
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 1
		}
		defer c.Close()
		link = c
	} else {
		release, err := a2ccPeerLock()
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 1
		}
		defer release()
		port, err := serial.Open(serialDev, &serial.Mode{BaudRate: 9600, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit})
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 1
		}
		defer port.Close()
		fmt.Printf("A2CC_ADDR=%s\n", ccLis.Addr())
		fmt.Printf("A2CC_PORT=%d\n", ccLis.Addr().(*net.TCPAddr).Port)
		link = port
	}

	g := netgw.New(netgw.Config{Policy: netgw.Policy{Allow: []netgw.Rule{
		{CIDR: "127.0.0.1/32", Ports: []int{ccLis.Addr().(*net.TCPAddr).Port}}}}, BufSize: 256, OutSize: 128})
	w := &a2ccWire{ReadWriteCloser: link}
	served := make(chan error, 1)
	go func() { served <- g.Serve(w) }()

	tick := time.NewTicker(100 * time.Millisecond)
	defer tick.Stop()
loop:
	for {
		select {
		case <-tick.C:
		case <-ctx.Done():
			break loop
		case <-served:
			break loop
		}
	}
	_ = g
	time.Sleep(200 * time.Millisecond)

	w.mu.Lock()
	frames, bad := w.Frames, w.Bad
	req, rep := 0, 0
	for _, f := range frames {
		if f.Direction == "request" {
			req++
		} else {
			rep++
		}
	}
	w.mu.Unlock()
	stats := g.Stats()
	rep2 := a2ccPeerReport{Status: "pass", Pass: true, Gateway: &stats, WireFrames: len(frames),
		InvalidFrames: bad, Requests: req, Replies: rep, Service: svc.Stats(), Compiles: cacheRecords(cacheDir)}
	if bad != 0 || stats.BadFrames != 0 {
		rep2.Status, rep2.Pass = "fail", false
		rep2.Detail = fmt.Sprintf("invalid frames: wire=%d gateway=%d", bad, stats.BadFrames)
	}
	if report == "" {
		report = filepath.Join("build", "reports", "a2cc-peer.json")
	}
	writeJSON(report, rep2)
	fmt.Printf("%s %s %s\n", rep2.Status, report, rep2.Detail)
	if rep2.Pass {
		return 0
	}
	return 1
}

// a2ccSHA is a small helper used by tests/reporting.
func a2ccSHA(b []byte) string { return hex.EncodeToString(b) }

// keep strings import used when building with -tags (report hints).
var _ = strings.TrimSpace
