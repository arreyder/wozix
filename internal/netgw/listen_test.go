package netgw

import (
	"bytes"
	"io"
	"net"
	"strconv"
	"testing"
	"time"
)

// TestListenFailClosed: with AllowListen unset, CapListen is not advertised
// and CmdListen is refused without opening any socket.
func TestListenFailClosed(t *testing.T) {
	g := newGW(t, Config{Policy: local})
	c := &client{t: t, g: g, pid: 3}
	h := c.do(CmdHello, 0)
	caps := uint16(h.Payload[5]) | uint16(h.Payload[6])<<8
	if caps&CapListen != 0 {
		t.Fatalf("CapListen advertised while AllowListen=false: %04x", caps)
	}
	c.epoch = h.Epoch
	if r := c.do(CmdListen, 0, 0, 0); r.Payload[0] != StAccessDenied {
		t.Fatalf("CmdListen not fail-closed: %v", r.Payload)
	}
}

func TestListenMalformed(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowListen: true})
	c := &client{t: t, g: g, pid: 3}
	c.hello()
	if r := c.do(CmdListen, 0, 1); r.Payload[0] != StInvalidDevspec {
		t.Fatalf("1-byte listen payload accepted: %v", r.Payload)
	}
	if r := c.do(CmdListen, 0, 1, 2, 3); r.Payload[0] != StInvalidDevspec {
		t.Fatalf("3-byte listen payload accepted: %v", r.Payload)
	}
}

func TestListenMax(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowListen: true, ListenMax: 1})
	c := &client{t: t, g: g, pid: 2}
	c.hello()
	if r := c.do(CmdListen, 0, 0, 0); r.Payload[0] != StSuccess {
		t.Fatalf("first listen: %v", r.Payload)
	}
	if r := c.do(CmdListen, 0, 0, 0); r.Payload[0] != StNoBuffers {
		t.Fatalf("second listen over ListenMax: %v", r.Payload)
	}
}

// TestListenAcceptLoopback is the full end-to-end: advertise, listen on an
// ephemeral loopback port, PollIn after a host dial, Accept into a normal
// conn slot, bidirectional data, then close both with no leaks.
func TestListenAcceptLoopback(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowListen: true})
	c := &client{t: t, g: g, pid: 5}
	h := c.do(CmdHello, 0)
	caps := uint16(h.Payload[5]) | uint16(h.Payload[6])<<8
	if caps&CapListen == 0 {
		t.Fatalf("CapListen not advertised while AllowListen=true: %04x", caps)
	}
	c.epoch = h.Epoch

	r := c.do(CmdListen, 0, 0, 0)
	if r.Payload[0] != StSuccess {
		t.Fatalf("listen: %v", r.Payload)
	}
	lid := r.Payload[1]
	port := int(r.Payload[2]) | int(r.Payload[3])<<8
	if port == 0 {
		t.Fatal("ephemeral port reported as 0")
	}
	if p := c.do(CmdPoll, 0, lid); p.Payload[0] != StSuccess || p.Payload[1] != 0 {
		t.Fatalf("poll before dial: %v", p.Payload)
	}
	if a := c.do(CmdAccept, lid); a.Payload[0] != StSuccess || a.Payload[1] != 0 {
		t.Fatalf("accept with nothing queued: %v", a.Payload)
	}

	hc, err := net.Dial("tcp", net.JoinHostPort("127.0.0.1", strconv.Itoa(port)))
	if err != nil {
		t.Fatal(err)
	}
	defer hc.Close()

	deadline := time.Now().Add(3 * time.Second)
	for {
		if c.do(CmdPoll, 0, lid).Payload[1]&PollIn != 0 {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("poll never reported PollIn after dial")
		}
		time.Sleep(5 * time.Millisecond)
	}

	a := c.do(CmdAccept, lid)
	if a.Payload[0] != StSuccess || a.Payload[1] == 0 {
		t.Fatalf("accept: %v", a.Payload)
	}
	cid := a.Payload[1]
	if p := c.do(CmdPoll, 0, lid).Payload[1]; p != 0 && p != PollIn {
		t.Fatalf("poll after accept = %02x", p)
	}

	// host -> apple
	if _, err := hc.Write([]byte("hello")); err != nil {
		t.Fatal(err)
	}
	var got []byte
	for len(got) < 5 {
		rr := c.do(CmdRead, cid, MaxRead)
		if rr.Payload[0] != StSuccess {
			t.Fatalf("read status %v", rr.Payload)
		}
		got = append(got, rr.Payload[2:]...)
	}
	if !bytes.Equal(got[:5], []byte("hello")) {
		t.Fatalf("apple read %q, want hello", got)
	}

	// apple -> host
	if w := c.do(CmdWrite, cid, []byte("world")...); w.Payload[0] != StSuccess || w.Payload[1] != 5 {
		t.Fatalf("write: %v", w.Payload)
	}
	buf := make([]byte, 5)
	hc.SetReadDeadline(time.Now().Add(3 * time.Second))
	if _, err := io.ReadFull(hc, buf); err != nil {
		t.Fatalf("host read: %v", err)
	}
	if string(buf) != "world" {
		t.Fatalf("host read %q, want world", buf)
	}

	if cl := c.do(CmdClose, cid); cl.Payload[0] != StSuccess {
		t.Fatalf("close conn: %v", cl.Payload)
	}
	if cl := c.do(CmdClose, lid); cl.Payload[0] != StSuccess {
		t.Fatalf("close listener: %v", cl.Payload)
	}
	if p := c.do(CmdPoll, 0, lid).Payload[1]; p != PollNval {
		t.Fatalf("poll of a closed listener = %02x, want PollNval", p)
	}
	if n := g.Stats().Active; n != 0 {
		t.Fatalf("active conns after close = %d, want 0", n)
	}
}

// TestListenReHelloReapsOrphan: a guest that crashes/restarts re-HELLOs; its
// orphan listener must be closed so the same well-known port rebinds cleanly
// (no EADDRINUSE) and ListenMax is not wedged (A2-526 finding #1).
func TestListenReHelloReapsOrphan(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowListen: true, ListenMax: 2})
	c := &client{t: t, g: g, pid: 6}
	c.hello()

	r := c.do(CmdListen, 0, 0, 0)
	if r.Payload[0] != StSuccess {
		t.Fatalf("listen: %v", r.Payload)
	}
	port := int(r.Payload[2]) | int(r.Payload[3])<<8
	if port == 0 {
		t.Fatal("ephemeral port 0")
	}

	// Restart: re-HELLO reaps the orphan listener.
	c.hello()

	// The exact same port must rebind cleanly.
	r2 := c.do(CmdListen, 0, byte(port), byte(port>>8))
	if r2.Payload[0] != StSuccess {
		t.Fatalf("rebind :%d after re-HELLO failed (EADDRINUSE?): %v", port, r2.Payload)
	}
	if got := int(r2.Payload[2]) | int(r2.Payload[3])<<8; got != port {
		t.Fatalf("rebind port %d, want %d", got, port)
	}

	// The rebound listener really works: a host dial shows up as PollIn.
	hc, err := net.Dial("tcp", net.JoinHostPort("127.0.0.1", strconv.Itoa(port)))
	if err != nil {
		t.Fatal(err)
	}
	defer hc.Close()
	lid2 := r2.Payload[1]
	deadline := time.Now().Add(3 * time.Second)
	for {
		if c.do(CmdPoll, 0, lid2).Payload[1]&PollIn != 0 {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("rebound listener never saw the host dial")
		}
		time.Sleep(5 * time.Millisecond)
	}
	c.do(CmdClose, lid2)
}

// TestListenGatewayClose: Close tears every listener down.
func TestListenGatewayClose(t *testing.T) {
	g := New(Config{Policy: local, AllowListen: true})
	c := &client{t: t, g: g, pid: 2}
	c.hello()
	if r := c.do(CmdListen, 0, 0, 0); r.Payload[0] != StSuccess {
		t.Fatalf("listen: %v", r.Payload)
	}
	g.Close()
	g.mu.Lock()
	n := len(g.listeners)
	g.mu.Unlock()
	if n != 0 {
		t.Fatalf("%d listeners left after Close", n)
	}
}
