package netgw

import (
	"context"
	"net"
	"strconv"
	"testing"
)

// TestPingFailClosed: with AllowPing unset, CapPing is not advertised and
// CmdPing is refused without dialing.
func TestPingFailClosed(t *testing.T) {
	g := newGW(t, Config{Policy: local})
	c := &client{t: t, g: g, pid: 3}
	h := c.do(CmdHello, 0)
	caps := uint16(h.Payload[5]) | uint16(h.Payload[6])<<8
	if caps&CapPing != 0 {
		t.Fatalf("CapPing advertised while AllowPing=false: %04x", caps)
	}
	c.epoch = h.Epoch
	if r := c.do(CmdPing, 0, []byte("127.0.0.1:80")...); r.Payload[0] != StAccessDenied {
		t.Fatalf("CmdPing not fail-closed: %v", r.Payload)
	}
}

func TestPingMalformed(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowPing: true})
	c := &client{t: t, g: g, pid: 3}
	c.hello()
	for _, s := range []string{
		"", "127.0.0.1", "127.0.0.1:0", "127.0.0.1:65536", "127.0.0.1:x",
		"a b:80", ":80", "127.0.0.1:", "127.0.0.1 :80",
	} {
		if r := c.do(CmdPing, 0, []byte(s)...); r.Payload[0] != StInvalidDevspec {
			t.Fatalf("target %q accepted: %v", s, r.Payload)
		}
	}
}

func TestPingPolicyDenied(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowPing: true})
	c := &client{t: t, g: g, pid: 8}
	c.hello()
	if r := c.do(CmdPing, 0, []byte("203.0.113.1:80")...); r.Payload[0] != StAccessDenied {
		t.Fatalf("off-policy ping status = %v, want StAccessDenied", r.Payload)
	}
}

func TestPingLoopback(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	go func() {
		for {
			c, e := ln.Accept()
			if e != nil {
				return
			}
			c.Close()
		}
	}()
	port := ln.Addr().(*net.TCPAddr).Port

	g := newGW(t, Config{Policy: local, AllowPing: true})
	c := &client{t: t, g: g, pid: 4}
	h := c.do(CmdHello, 0)
	caps := uint16(h.Payload[5]) | uint16(h.Payload[6])<<8
	if caps&CapPing == 0 {
		t.Fatalf("CapPing not advertised while AllowPing=true: %04x", caps)
	}
	c.epoch = h.Epoch

	r := c.do(CmdPing, 0, []byte(net.JoinHostPort("127.0.0.1", strconv.Itoa(port)))...)
	if r.Payload[0] != StSuccess || len(r.Payload) != 3 {
		t.Fatalf("ping loopback: %v", r.Payload)
	}
	rtt := int(r.Payload[1]) | int(r.Payload[2])<<8
	if rtt < 0 || rtt > 65535 {
		t.Fatalf("rtt %d out of uint16 range", rtt)
	}
}

func TestPingRefused(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	port := ln.Addr().(*net.TCPAddr).Port
	ln.Close() // a definitely-closed loopback port

	g := newGW(t, Config{Policy: local, AllowPing: true})
	c := &client{t: t, g: g, pid: 5}
	c.hello()
	r := c.do(CmdPing, 0, []byte(net.JoinHostPort("127.0.0.1", strconv.Itoa(port)))...)
	if r.Payload[0] != StConnRefused {
		t.Fatalf("refused ping status = %d, want %d", r.Payload[0], StConnRefused)
	}
}

func TestPingProbeHook(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowPing: true,
		PingProbe: func(ctx context.Context, target string) (uint16, error) {
			if target != "127.0.0.1:80" {
				return 0, context.DeadlineExceeded
			}
			return 42, nil
		}})
	c := &client{t: t, g: g, pid: 6}
	c.hello()
	r := c.do(CmdPing, 0, []byte("127.0.0.1:80")...)
	if r.Payload[0] != StSuccess || (int(r.Payload[1])|int(r.Payload[2])<<8) != 42 {
		t.Fatalf("probe hook success: %v", r.Payload)
	}
}

func TestPingTimeout(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowPing: true,
		PingProbe: func(ctx context.Context, target string) (uint16, error) {
			return 0, context.DeadlineExceeded
		}})
	c := &client{t: t, g: g, pid: 7}
	c.hello()
	r := c.do(CmdPing, 0, []byte("127.0.0.1:80")...)
	if r.Payload[0] != StSocketTimeout {
		t.Fatalf("timeout status = %d, want %d", r.Payload[0], StSocketTimeout)
	}
}
