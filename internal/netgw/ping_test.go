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
		"", "127.0.0.1:0", "127.0.0.1:65536", "127.0.0.1:x",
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

// TestPingICMPLoopback: a bare host (no port) is a real unprivileged IPv4
// ICMP Echo. Linux grants the ping socket to any group inside
// net.ipv4.ping_group_range, so this runs with zero root. The reply carries
// the resolved IPv4 after the 3-byte RTT prefix, so an older 3-byte parser
// still reads a valid success+RTT.
func TestPingICMPLoopback(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowPing: true})
	c := &client{t: t, g: g, pid: 9}
	c.hello()
	r := c.do(CmdPing, 0, []byte("127.0.0.1")...)
	if r.Payload[0] != StSuccess {
		t.Fatalf("ICMP loopback ping status = %d, want %d (is the host's "+
			"net.ipv4.ping_group_range open?): %v", r.Payload[0], StSuccess, r.Payload)
	}
	if len(r.Payload) != 7 {
		t.Fatalf("ICMP ping reply length = %d, want 7: %v", len(r.Payload), r.Payload)
	}
	if r.Payload[3] != 127 || r.Payload[4] != 0 || r.Payload[5] != 0 || r.Payload[6] != 1 {
		t.Fatalf("ICMP ping resolved IP = %v, want 127.0.0.1", r.Payload[3:])
	}
}

// TestPingICMPProbeHook pins the ICMP reply shape without touching the network.
func TestPingICMPProbeHook(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowPing: true,
		ICMPProbe: func(ctx context.Context, ip string) (uint16, error) {
			if ip != "127.0.0.1" {
				return 0, context.DeadlineExceeded
			}
			return 7, nil
		}})
	c := &client{t: t, g: g, pid: 10}
	c.hello()
	r := c.do(CmdPing, 0, []byte("127.0.0.1")...)
	if r.Payload[0] != StSuccess || len(r.Payload) != 7 {
		t.Fatalf("icmp hook reply: %v", r.Payload)
	}
	if int(r.Payload[1])|int(r.Payload[2])<<8 != 7 {
		t.Fatalf("icmp hook rtt = %v, want 7", r.Payload[1:3])
	}
}

// TestPingICMPAnyAllow: a bare CIDR such as 0.0.0.0/0 admits ICMP, and the
// reply carries the resolved address.
func TestPingICMPAnyAllow(t *testing.T) {
	any := Policy{Allow: []Rule{{CIDR: "0.0.0.0/0"}}}
	g := newGW(t, Config{Policy: any, AllowPing: true,
		ICMPProbe: func(ctx context.Context, ip string) (uint16, error) { return 3, nil }})
	c := &client{t: t, g: g, pid: 11}
	c.hello()
	r := c.do(CmdPing, 0, []byte("8.8.8.8")...)
	if r.Payload[0] != StSuccess || len(r.Payload) != 7 {
		t.Fatalf("any-allow ICMP ping: %v", r.Payload)
	}
	if r.Payload[3] != 8 || r.Payload[4] != 8 || r.Payload[5] != 8 || r.Payload[6] != 8 {
		t.Fatalf("resolved IP = %v, want 8.8.8.8", r.Payload[3:])
	}
}

// TestPingICMPDenied: a bare host off-policy is refused before any probe.
func TestPingICMPDenied(t *testing.T) {
	g := newGW(t, Config{Policy: local, AllowPing: true,
		ICMPProbe: func(ctx context.Context, ip string) (uint16, error) { return 0, nil }})
	c := &client{t: t, g: g, pid: 12}
	c.hello()
	if r := c.do(CmdPing, 0, []byte("203.0.113.1")...); r.Payload[0] != StAccessDenied {
		t.Fatalf("off-policy bare ping = %v, want StAccessDenied", r.Payload)
	}
}
