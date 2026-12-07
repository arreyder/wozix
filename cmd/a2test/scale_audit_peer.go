package main

// A2-392/A2-396: standalone physical/loopback host-peer mode for
// `a2test scale-audit`. The default (no -serial/-listen) path is untouched:
// main.go still runs the MAME `maux-tcp-scale` case. With -serial <dev>
// (9600 8N1, shared lock) or -listen <host:port> (loopback bridge) the MAME
// preflight is skipped and this file serves the netgw gateway + the 9-peer
// echo server against the real link and judges 9/8/1/0/9/9.

import (
	"context"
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

	"apple2-lab/internal/netgw"
)

// scalePeerSession holds the echo server + gateway for one host-peer audit.
type scalePeerSession struct {
	audit   *scaleRecorder
	gateway *netgw.Gateway
	echo    *net.TCPListener
	release chan struct{}
	once    sync.Once
	done    chan error
}

func newScalePeerSession(ctx context.Context, timeout time.Duration) (*scalePeerSession, error) {
	s := &scalePeerSession{audit: &scaleRecorder{}, release: make(chan struct{}), done: make(chan error, 1)}
	echo, err := tcpListen(func(c *net.TCPConn) {
		s.audit.mu.Lock()
		s.audit.PeerAccepted++
		s.audit.mu.Unlock()
		select { // DEFECT-1: handler lifetime bounded by ctx, not a fixed 2m.
		case <-s.release:
			s.audit.echo(c)
		case <-ctx.Done():
			c.Close()
		}
	})
	if err != nil {
		return nil, err
	}
	s.echo = echo
	s.gateway = netgw.New(netgw.Config{Policy: netgw.Policy{Allow: []netgw.Rule{tcpRule(echo)}}})
	return s, nil
}

// EchoPort is the loopback port the physical guest must reach (PEER_ADDR).
func (s *scalePeerSession) EchoPort() int { return tcpRule(s.echo).Ports[0] }

// Serve drives the gateway over the link (serial device or loopback conn).
func (s *scalePeerSession) Serve(link io.ReadWriteCloser) {
	go func() { s.done <- s.gateway.Serve(&scaleSerial{ReadWriteCloser: link, audit: s.audit}) }()
}

// Release lets the accepted echo peers run; safe to call more than once.
func (s *scalePeerSession) Release() { s.once.Do(func() { close(s.release) }) }

func (s *scalePeerSession) Close() {
	if s.echo != nil {
		s.echo.Close()
	}
	if s.gateway != nil {
		s.gateway.Close()
	}
}

// scaleCountersOK judges the 9/8/1/0/9/9 acceptance.
func scaleCountersOK(s netgw.Stats) []string {
	var bad []string
	if s.Opens != 9 || s.MaxActive != 8 || s.NoBuffers != 1 || s.Active != 0 ||
		s.BytesToApple != 9 || s.BytesFromApple != 9 {
		bad = append(bad, fmt.Sprintf("TCP scale counters differ (want 9/8/1/0/9/9): %+v", s))
	}
	if s.BadFrames != 0 {
		bad = append(bad, fmt.Sprintf("gateway BadFrames = %d", s.BadFrames))
	}
	return bad
}

// wireParity: complete request/reply parity in the recorded wire (DEFECT-2).
func wireParity(ev scaleEvidence) bool {
	if len(ev.Wire) < 2 || ev.Wire[len(ev.Wire)-1].Direction != "reply" {
		return false
	}
	req, rep := 0, 0
	for _, f := range ev.Wire {
		if f.Direction == "request" {
			req++
		} else {
			rep++
		}
	}
	return req == rep
}

// complete reports the DEFECT-2 completion predicate.
func (s *scalePeerSession) complete() bool {
	st := s.gateway.Stats()
	ev := s.audit.snapshot()
	return st.Opens == 9 && st.BytesToApple == 9 && st.BytesFromApple == 9 && st.Active == 0 &&
		len(ev.Peers) == 9 && wireParity(ev)
}

// judge returns the acceptance result for the current session state.
func (s *scalePeerSession) judge() emuCaseResult {
	ev := s.audit.snapshot()
	stats := s.gateway.Stats()
	result := emuCaseResult{check: check{Status: "pass", Pass: true}}
	result.ScaleAudit = &ev
	result.Gateway = &stats
	switch {
	case ev.InvalidFrames != 0:
		result.Status, result.Pass = "fail", false
		result.Detail = fmt.Sprintf("invalid wire frames: %d", ev.InvalidFrames)
	default:
		if err := ev.verifyPeers(); err != nil {
			result.Status, result.Pass, result.Detail = "fail", false, err.Error()
		} else if bad := scaleCountersOK(stats); len(bad) > 0 {
			result.Status, result.Pass, result.Detail = "fail", false, strings.Join(bad, "; ")
		}
	}
	return result
}

// runScaleAuditPeerLink drives one already-open link to completion.
func runScaleAuditPeerLink(ctx context.Context, s *scalePeerSession, link io.ReadWriteCloser, report string) int {
	s.Serve(link)
	port := s.EchoPort()
	fmt.Printf("PEER_ADDR=127.0.0.1:%d\n", port)
	fmt.Printf("PEER_PORT=%d\n", port)
	fmt.Printf("GUEST_CMD=lctcp scale %d\n", port)

	tick := time.NewTicker(20 * time.Millisecond)
	defer tick.Stop()
loop:
	for {
		if s.gateway.Stats().NoBuffers > 0 { // DEFECT-1: release on the refused 9th open
			s.Release()
		}
		if s.complete() { // DEFECT-2: counters + 9 peers + wire parity
			break loop
		}
		select {
		case <-tick.C:
		case <-ctx.Done():
			break loop
		case <-s.done:
			break loop
		}
	}
	s.Release()
	select { // let the final credit-paced CmdClose reply flush
	case <-time.After(500 * time.Millisecond):
	case <-ctx.Done():
	}
	result := s.judge()
	if report == "" {
		report = filepath.Join("build", "reports", "scale-audit-peer.json")
	}
	writeJSON(report, result)
	fmt.Printf("%s %s %s\n", result.Status, report, result.Detail)
	if result.Pass {
		return 0
	}
	return 1
}

// scalePeerLock acquires the repo's shared serial flock (DEFECT-3).
func scalePeerLock() (func(), error) {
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

// runScaleAuditPeerListen binds -listen, prints the addresses, accepts one
// guest link, and drives it to completion (testable with a caller's session).
func runScaleAuditPeerListen(ctx context.Context, s *scalePeerSession, listen, report string) int {
	l, err := net.Listen("tcp", listen)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer l.Close()
	port := s.EchoPort()
	fmt.Printf("LISTEN_ADDR=%s\n", l.Addr())
	fmt.Printf("PEER_ADDR=127.0.0.1:%d\n", port)
	fmt.Printf("PEER_PORT=%d\n", port)
	fmt.Printf("GUEST_CMD=lctcp scale %d\n", port)
	context.AfterFunc(ctx, func() { l.Close() })
	c, err := l.Accept()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer c.Close()
	return runScaleAuditPeerLink(ctx, s, c, report)
}

// runScaleAuditPeer is the -serial/-listen entry point.
func runScaleAuditPeer(serialDev, listen, report string, timeout time.Duration) int {
	if serialDev != "" && listen != "" {
		fmt.Fprintln(os.Stderr, "scale-audit: -serial and -listen are mutually exclusive")
		return 2
	}
	base, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	ctx, cancel := context.WithTimeout(base, timeout)
	defer cancel()

	s, err := newScalePeerSession(ctx, timeout)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer s.Close()

	if listen != "" {
		host, _, err := net.SplitHostPort(listen)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			return 2
		}
		if ip := net.ParseIP(host); host != "localhost" && (ip == nil || !ip.IsLoopback()) {
			fmt.Fprintln(os.Stderr, "scale-audit: -listen host must be loopback")
			return 2
		}
		return runScaleAuditPeerListen(ctx, s, listen, report)
	}

	release, err := scalePeerLock()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer release()
	port, err := serial.Open(serialDev, &serial.Mode{
		BaudRate: 9600, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit,
	})
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer port.Close()
	return runScaleAuditPeerLink(ctx, s, port, report)
}
