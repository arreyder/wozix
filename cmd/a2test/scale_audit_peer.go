package main

// A2-392: standalone physical/loopback host-peer mode for `a2test scale-audit`.
// The default (no -serial/-listen) path is untouched: main.go still runs the
// MAME `maux-tcp-scale` case. With -serial <dev> (9600 8N1) or -listen
// <host:port> (loopback bridge) the MAME preflight is skipped and this file
// serves the netgw gateway + the 9-peer echo server against the real link.

import (
	"context"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync"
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

func newScalePeerSession() (*scalePeerSession, error) {
	s := &scalePeerSession{audit: &scaleRecorder{}, release: make(chan struct{}), done: make(chan error, 1)}
	echo, err := tcpListen(func(c *net.TCPConn) {
		s.audit.mu.Lock()
		s.audit.PeerAccepted++
		s.audit.mu.Unlock()
		select {
		case <-s.release:
			s.audit.echo(c)
		case <-time.After(2 * time.Minute):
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

// scaleCountersOK judges the 9/8/1/0/9/9 acceptance (Opens/MaxActive/NoBuffers/
// Active/BytesToApple/BytesFromApple) plus InvalidFrames == 0.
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

// scalePeerLink opens the serial device (9600 8N1) or a loopback TCP bridge.
func scalePeerLink(serialDev, listen string) (io.ReadWriteCloser, error) {
	if serialDev != "" {
		return serial.Open(serialDev, &serial.Mode{BaudRate: 9600, DataBits: 8})
	}
	return net.Dial("tcp", listen)
}

// runScaleAuditPeer is the -serial/-listen entry point.
func runScaleAuditPeer(serialDev, listen, report string, timeout time.Duration) int {
	link, err := scalePeerLink(serialDev, listen)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer link.Close()
	s, err := newScalePeerSession()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		return 1
	}
	defer s.Close()
	s.Serve(link)
	fmt.Printf("PEER_ADDR=127.0.0.1:%d\n", s.EchoPort())

	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	tick := time.NewTicker(50 * time.Millisecond)
	defer tick.Stop()
loop:
	for {
		st := s.gateway.Stats()
		if st.Opens >= 9 && st.BytesFromApple >= 9 {
			s.Release()
		}
		if st.Opens == 9 && st.BytesToApple == 9 && st.BytesFromApple == 9 && st.Active == 0 {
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
	time.Sleep(300 * time.Millisecond)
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
