package main

// A2-396 HOST tests for the scale-audit host-peer runner. Zero MAME, zero
// /dev/ttyUSB0: a serialized netgw guest drives the real gateway + echo server
// over net.Pipe() and over -listen loopback TCP.

import (
	"context"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"testing"
	"time"

	"apple2-lab/internal/netgw"
)

// wire is a single-goroutine netgw client (half-duplex: never concurrent writes).
type wire struct {
	t     *testing.T
	rw    net.Conn
	dec   netgw.Decoder
	seq   map[byte]uint16
	epoch map[byte]uint32
}

func (w *wire) do(pid, cmd, conn byte, payload ...byte) *netgw.Frame {
	w.t.Helper()
	w.seq[pid]++
	seq := w.seq[pid]
	f := netgw.Frame{Svc: netgw.SvcNet, Pid: pid, Seq: seq, Cmd: cmd, Conn: conn, Epoch: w.epoch[pid], Payload: payload}
	if _, err := w.rw.Write(netgw.Encode(f)); err != nil {
		w.t.Fatal(err)
	}
	var buf [1]byte
	for i := 0; i < 2000; i++ {
		if _, err := w.rw.Write([]byte{netgw.Credit}); err != nil {
			w.t.Fatal(err)
		}
		w.rw.SetReadDeadline(time.Now().Add(5 * time.Second))
		if _, err := w.rw.Read(buf[:]); err != nil {
			w.t.Fatal(err)
		}
		if r, _ := w.dec.Feed(buf[0]); r != nil {
			if r.Cmd != cmd|0x80 || r.Pid != pid || r.Seq != seq || r.Conn != conn {
				w.t.Fatalf("reply hdr %+v for %c", r, cmd)
			}
			return r
		}
	}
	w.t.Fatalf("no reply to %c", cmd)
	return nil
}

func (w *wire) hello(pid byte) {
	r := w.do(pid, netgw.CmdHello, 0)
	if r.Payload[0] != netgw.StSuccess || r.Payload[1] != netgw.Version {
		w.t.Fatalf("hello pid %d: %v", pid, r.Payload)
	}
	w.epoch[pid] = r.Epoch
}

// open waits for StateOpen after a successful OPEN.
func (w *wire) open(pid byte, payload []byte) byte {
	r := w.do(pid, netgw.CmdOpen, 0, payload...)
	if r.Payload[0] != netgw.StSuccess {
		w.t.Fatalf("open pid %d status %d", pid, r.Payload[0])
	}
	id := r.Payload[1]
	for i := 0; i < 2000; i++ {
		st := w.do(pid, netgw.CmdStatus, id)
		if st.Payload[0] == netgw.StSuccess && len(st.Payload) > 3 && st.Payload[3] == netgw.StateOpen {
			return id
		}
		time.Sleep(time.Millisecond)
	}
	w.t.Fatalf("conn %d never reached StateOpen", id)
	return id
}

// drainClose reads until one byte + EOF, then closes the connection.
func (w *wire) drainClose(pid, id byte, want byte) {
	var got []byte
	for i := 0; i < 2000; i++ {
		rd := w.do(pid, netgw.CmdRead, id, netgw.MaxRead)
		if len(rd.Payload) > 2 {
			got = append(got, rd.Payload[2:]...)
		}
		if rd.Payload[0] == netgw.StEOF || (len(rd.Payload) > 1 && rd.Payload[1]&netgw.RdEOF != 0) {
			break
		}
		time.Sleep(2 * time.Millisecond)
	}
	if len(got) != 1 || got[0] != want {
		w.t.Fatalf("conn %d read %q want %q", id, got, want)
	}
	if cl := w.do(pid, netgw.CmdClose, id); cl.Payload[0] != netgw.StSuccess {
		w.t.Fatalf("close %d status %d", id, cl.Payload[0])
	}
}

// driveNinePeers runs the exact 6-step 9-peer guest sequence from A2-394 §2.
func driveNinePeers(t *testing.T, rw net.Conn, echoPort int) {
	t.Helper()
	w := &wire{t: t, rw: rw, seq: map[byte]uint16{}, epoch: map[byte]uint32{}}
	open := append([]byte{'r'}, []byte(fmt.Sprintf("tcp://127.0.0.1:%d", echoPort))...)
	for _, pid := range []byte{1, 2, 3} {
		w.hello(pid)
	}
	type h struct{ pid, id byte }
	var handles []h
	for _, pid := range []byte{1, 2} {
		for i := 0; i < 4; i++ {
			id := w.open(pid, open)
			handles = append(handles, h{pid, id})
			if wr := w.do(pid, netgw.CmdWrite, id, 'X'); wr.Payload[0] != netgw.StSuccess || wr.Payload[1] != 1 {
				t.Fatalf("write X: %v", wr.Payload)
			}
			if d := w.do(pid, netgw.CmdShutdown, id); d.Payload[0] != netgw.StSuccess {
				t.Fatalf("shutdown: %v", d.Payload)
			}
		}
	}
	// 9th open is refused (MaxConns 8); the runner releases the echo barrier.
	if r9 := w.do(3, netgw.CmdOpen, 0, open...); r9.Payload[0] != netgw.StNoBuffers {
		t.Fatalf("9th open status %d, want StNoBuffers(255)", r9.Payload[0])
	}
	for _, v := range handles {
		w.drainClose(v.pid, v.id, 'X')
	}
	// Capacity-recovery connection: the 9th accepted open, payload "Y".
	id9 := w.open(3, open)
	if wr := w.do(3, netgw.CmdWrite, id9, 'Y'); wr.Payload[0] != netgw.StSuccess || wr.Payload[1] != 1 {
		t.Fatalf("write Y: %v", wr.Payload)
	}
	if d := w.do(3, netgw.CmdShutdown, id9); d.Payload[0] != netgw.StSuccess {
		t.Fatalf("shutdown Y: %v", d.Payload)
	}
	w.drainClose(3, id9, 'Y')
}

func assertReport(t *testing.T, path string) {
	t.Helper()
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var res emuCaseResult
	if err := json.Unmarshal(b, &res); err != nil {
		t.Fatal(err)
	}
	if !res.Pass || res.Status != "pass" {
		t.Fatalf("report not pass: %s (%s)", res.Status, res.Detail)
	}
	if res.Gateway == nil || res.ScaleAudit == nil {
		t.Fatal("report missing gateway/scale_audit")
	}
	g := res.Gateway
	if g.Opens != 9 || g.MaxActive != 8 || g.NoBuffers != 1 || g.Active != 0 ||
		g.BytesToApple != 9 || g.BytesFromApple != 9 || g.BadFrames != 0 {
		t.Fatalf("gateway counters %+v", g)
	}
	ev := res.ScaleAudit
	if ev.PeerAccepted != 9 || ev.InvalidFrames != 0 || len(ev.Peers) != 9 {
		t.Fatalf("scale audit %+v", ev)
	}
	x, y := 0, 0
	for _, p := range ev.Peers {
		if !p.EOF || p.ReceivedBytes != 1 || p.EchoedBytes != 1 {
			t.Fatalf("peer %+v", p)
		}
		if p.Prefix == "58" {
			x++
		} else if p.Prefix == "59" {
			y++
		}
	}
	if x != 8 || y != 1 {
		t.Fatalf("peers %d X / %d Y, want 8/1", x, y)
	}
}

func TestScaleAuditPeerE2E(t *testing.T) {
	dir := t.TempDir()
	report := filepath.Join(dir, "scale-audit.json")
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	s, err := newScalePeerSession(ctx, 20*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	client, server := net.Pipe()
	defer client.Close()
	done := make(chan int, 1)
	go func() { done <- runScaleAuditPeerLink(ctx, s, server, report) }()
	driveNinePeers(t, client, s.EchoPort())
	client.Close()
	if rc := <-done; rc != 0 {
		t.Fatalf("runScaleAuditPeerLink rc = %d", rc)
	}
	assertReport(t, report)
}

func TestScaleAuditPeerListenLoopback(t *testing.T) {
	dir := t.TempDir()
	report := filepath.Join(dir, "scale-audit-loopback.json")
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	s, err := newScalePeerSession(ctx, 20*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	probe, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	addr := probe.Addr().String()
	probe.Close()
	done := make(chan int, 1)
	go func() { done <- runScaleAuditPeerListen(ctx, s, addr, report) }()
	var c net.Conn
	for i := 0; i < 500; i++ {
		c, err = net.Dial("tcp", addr)
		if err == nil {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	if err != nil {
		t.Fatalf("dial -listen: %v", err)
	}
	defer c.Close()
	driveNinePeers(t, c, s.EchoPort())
	if rc := <-done; rc != 0 {
		t.Fatalf("runScaleAuditPeerListen rc = %d", rc)
	}
	assertReport(t, report)
	if dst := os.Getenv("A2_SCALE_AUDIT_JSON"); dst != "" {
		b, _ := os.ReadFile(report)
		os.WriteFile(dst, b, 0o644)
	}
}

func TestScaleAuditPeerFlagsReject(t *testing.T) {
	if rc := runScaleAuditPeer("/dev/null", "127.0.0.1:0", "", time.Second); rc != 2 {
		t.Fatalf("mutually exclusive -serial/-listen rc=%d, want 2", rc)
	}
	if rc := runScaleAuditPeer("", "0.0.0.0:0", "", time.Second); rc != 2 {
		t.Fatalf("non-loopback -listen rc=%d, want 2", rc)
	}
}

func TestScaleAuditPeerPolicyRefusal(t *testing.T) {
	s, err := newScalePeerSession(context.Background(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	h, ok := s.gateway.Handle(&netgw.Frame{Svc: netgw.SvcNet, Pid: 1, Seq: 1, Cmd: netgw.CmdHello})
	if !ok || h.Payload[0] != netgw.StSuccess {
		t.Fatalf("hello %+v", h.Payload)
	}
	req := &netgw.Frame{Svc: netgw.SvcNet, Pid: 1, Seq: 2, Cmd: netgw.CmdOpen, Epoch: h.Epoch,
		Payload: append([]byte{'r'}, []byte("tcp://127.0.0.1:1")...)}
	r, _ := s.gateway.Handle(req)
	if r.Payload[0] != netgw.StAccessDenied {
		t.Fatalf("non-peer destination status %d, want StAccessDenied(167)", r.Payload[0])
	}
	if s.gateway.Stats().Denied != 1 {
		t.Fatalf("Denied = %d, want 1", s.gateway.Stats().Denied)
	}
}

func TestScaleAuditPeerJudgeInvalidFrames(t *testing.T) {
	s, err := newScalePeerSession(context.Background(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	s.audit.InvalidFrames = 1
	if s.judge().Pass {
		t.Fatal("judge must fail when InvalidFrames > 0")
	}
}

func ninePeers(x int) scaleEvidence {
	ev := scaleEvidence{PeerAccepted: 9}
	for i := 0; i < 9; i++ {
		p := scalePeer{ReceivedBytes: 1, EchoedBytes: 1, Prefix: "58", EOF: true}
		if i >= x {
			p.Prefix = "59"
		}
		ev.Peers = append(ev.Peers, p)
	}
	return ev
}

func TestScaleAuditPeerVerifyPeers(t *testing.T) {
	if err := ninePeers(8).verifyPeers(); err != nil {
		t.Fatalf("8 X + 1 Y should pass: %v", err)
	}
	if err := ninePeers(7).verifyPeers(); err == nil {
		t.Fatal("7 X + 2 Y should fail")
	}
	ev := ninePeers(8)
	ev.Peers = ev.Peers[:8]
	ev.PeerAccepted = 8
	if err := ev.verifyPeers(); err == nil {
		t.Fatal("8 peers should fail")
	}
}

func TestScaleAuditPeerCounterJudge(t *testing.T) {
	ok := netgw.Stats{Opens: 9, MaxActive: 8, NoBuffers: 1, Active: 0, BytesToApple: 9, BytesFromApple: 9}
	if bad := scaleCountersOK(ok); len(bad) != 0 {
		t.Fatalf("exact 9/8/1/0/9/9 should pass: %v", bad)
	}
	for name, s := range map[string]netgw.Stats{
		"no NoBuffers": {Opens: 9, MaxActive: 8, NoBuffers: 0, Active: 0, BytesToApple: 9, BytesFromApple: 9},
		"short":        {Opens: 8, MaxActive: 8, NoBuffers: 1, Active: 0, BytesToApple: 9, BytesFromApple: 9},
		"badframes":    {Opens: 9, MaxActive: 8, NoBuffers: 1, Active: 0, BytesToApple: 9, BytesFromApple: 9, BadFrames: 1},
	} {
		if len(scaleCountersOK(s)) == 0 {
			t.Fatalf("%s should fail", name)
		}
	}
}
