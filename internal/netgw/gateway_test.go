package netgw

import (
	"bytes"
	"context"
	"crypto/x509"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/netip"
	"os"
	"strings"
	"sync"
	"testing"
	"time"
)

var local = Policy{Allow: []Rule{{CIDR: "127.0.0.1/32"}}}

// client drives a Gateway directly, the way the Apple library does.
type client struct {
	t     *testing.T
	g     *Gateway
	pid   byte
	seq   uint16
	epoch uint32
}

func (c *client) do(cmd, conn byte, p ...byte) Frame {
	c.t.Helper()
	c.seq++
	r, ok := c.g.Handle(&Frame{Svc: SvcNet, Pid: c.pid, Seq: c.seq, Cmd: cmd, Conn: conn, Epoch: c.epoch, Payload: p})
	if !ok {
		c.t.Fatalf("no reply to %c", cmd)
	}
	if r.Cmd != cmd|0x80 || r.Pid != c.pid || r.Seq != c.seq || r.Conn != conn {
		c.t.Fatalf("reply header %+v for %c", r, cmd)
	}
	return r
}

func (c *client) hello() {
	r := c.do(CmdHello, 0)
	if r.Payload[0] != StSuccess || r.Payload[1] != Version {
		c.t.Fatalf("hello: %v", r.Payload)
	}
	c.epoch = r.Epoch
}

func (c *client) open(u string) (byte, byte) {
	r := c.do(CmdOpen, 0, append([]byte{'r'}, u...)...)
	return r.Payload[0], r.Payload[1]
}

// readAll polls READ until EOF or an error status; it returns the data and
// the final status.
func (c *client) readAll(id byte) ([]byte, byte) {
	var out []byte
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		r := c.do(CmdRead, id, MaxRead)
		st, fl := r.Payload[0], r.Payload[1]
		out = append(out, r.Payload[2:]...)
		if st != StSuccess || fl&RdEOF != 0 {
			return out, st
		}
		if fl&RdMore == 0 && len(r.Payload) == 2 {
			time.Sleep(2 * time.Millisecond)
		}
	}
	c.t.Fatal("readAll timed out")
	return nil, 0
}

func newGW(t *testing.T, cfg Config) *Gateway {
	g := New(cfg)
	t.Cleanup(g.Close)
	return g
}

func TestFrameRoundTripAndEscapes(t *testing.T) {
	f := Frame{Svc: SvcNet, Pid: 7, Seq: 0x7E16, Cmd: 'R', Conn: 0x11, Epoch: 0x13f34522, Payload: []byte{0x7D, 0x7E, 0x11, 0x13, Credit, 0, 255}}
	wire := Encode(f)
	for _, b := range wire[1 : len(wire)-1] {
		if b == FlagByte || b == XON || b == XOFF || b == Credit {
			t.Fatalf("unescaped %02x in %x", b, wire)
		}
	}
	var flows []bool
	d := &Decoder{Flow: func(x bool) { flows = append(flows, x) }}
	var got *Frame
	for _, b := range append(append([]byte{XOFF, 'j', 'u', 'n', 'k'}, wire...), XON) {
		if g, err := d.Feed(b); err != nil {
			t.Fatal(err)
		} else if g != nil {
			got = g
		}
	}
	if got == nil || got.Pid != f.Pid || got.Seq != f.Seq || got.Conn != f.Conn || got.Epoch != f.Epoch || !bytes.Equal(got.Payload, f.Payload) {
		t.Fatalf("got %+v", got)
	}
	if len(flows) != 2 || flows[0] || !flows[1] {
		t.Fatalf("flow events %v", flows)
	}
	bad := Encode(f)
	bad[3] ^= 1
	d = &Decoder{}
	var err error
	for _, b := range bad {
		if _, e := d.Feed(b); e != nil {
			err = e
		}
	}
	if err != ErrBadFrame {
		t.Fatalf("corrupted frame: %v", err)
	}
}

func TestPolicy(t *testing.T) {
	p := Policy{Allow: []Rule{{Host: "*.example.org", Ports: []int{443}}, {CIDR: "172.16.0.0/16", Ports: []int{22}}}}
	if err := p.Validate(); err != nil {
		t.Fatal(err)
	}
	pub, lo, priv := netip.MustParseAddr("93.184.215.14"), netip.MustParseAddr("127.0.0.1"), netip.MustParseAddr("172.16.0.3")
	cases := []struct {
		host string
		a    netip.Addr
		port int
		want bool
	}{
		{"www.example.org", pub, 443, true},
		{"www.example.org", pub, 80, false},                     // port
		{"example.org", pub, 443, false},                        // *. needs a subdomain
		{"www.example.org", lo, 443, false},                     // name rebound onto loopback
		{"www.example.org", priv, 443, false},                   // ... or a private range
		{"evil.test", pub, 443, false},                          // not listed
		{"172.16.0.3", priv, 22, true},                            // explicit CIDR
		{"172.16.0.3", priv, 23, false},                           // CIDR port
		{"x", netip.MustParseAddr("::ffff:172.16.0.9"), 22, true}, // v4-mapped
		{"x", netip.MustParseAddr("169.254.169.254"), 22, false},
	}
	for _, c := range cases {
		if got := p.AllowAddr(c.host, c.a, c.port); got != c.want {
			t.Errorf("AllowAddr(%s, %s, %d) = %v", c.host, c.a, c.port, got)
		}
	}
	if (&Policy{}).MayAllow("example.org", 80) {
		t.Error("empty policy allowed something")
	}
	if err := (&Policy{Allow: []Rule{{}}}).Validate(); err == nil {
		t.Error("empty rule validated")
	}
}

func TestHTTPFetchStatusAndErrors(t *testing.T) {
	body := bytes.Repeat([]byte{0, 1, 2, 0x7E, 0x7D, 0x11, 0x13, 255}, 5000)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/big":
			w.Write(body)
		case "/boom":
			w.WriteHeader(500)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()
	g := newGW(t, Config{Policy: local})
	c := &client{t: t, g: g, pid: 5}
	c.hello()
	st, id := c.open(srv.URL + "/big")
	if st != StSuccess || id == 0 {
		t.Fatalf("open: %d %d", st, id)
	}
	got, st := c.readAll(id)
	// A2-680: the guest sees the HTTP head the Go client consumed, so httpget
	// (and -I) can parse the status line and the real headers.
	head, tail, ok := bytes.Cut(got, []byte("\r\n\r\n"))
	if st != StSuccess && st != StEOF || !ok || !bytes.Equal(tail, body) ||
		!bytes.HasPrefix(head, []byte("HTTP/1.0 200 OK\r\n")) {
		t.Fatalf("big: status %d, %d bytes (want a 200 head + %d body bytes)", st, len(got), len(body))
	}
	if r := c.do(CmdStatus, id); r.Payload[3] != StateEOF || r.Payload[5] != 200 {
		t.Fatalf("status after EOF: %v", r.Payload)
	}
	c.do(CmdClose, id)
	for path, want := range map[string]byte{"/nope": StFileNotFound, "/boom": StServerGeneral} {
		_, id := c.open(srv.URL + path)
		if _, st := c.readAll(id); st != want {
			t.Errorf("%s: status %d want %d", path, st, want)
		}
		c.do(CmdClose, id)
	}
	if st, _ := c.open("https://203.0.113.9/"); st != StAccessDenied {
		t.Errorf("unlisted destination: %d", st)
	}
	if st, _ := c.open("ftp://127.0.0.1/"); st != StInvalidDevspec {
		t.Errorf("ftp scheme: %d", st)
	}
	if r := c.do(CmdRead, 99, 10); r.Payload[0] != StNotConnected {
		t.Errorf("read of unknown conn: %v", r.Payload)
	}
}

func TestTLSIsVerified(t *testing.T) {
	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { io.WriteString(w, "secure") }))
	defer srv.Close()
	// no trust anchor for the test CA: verification must fail
	g := newGW(t, Config{Policy: local})
	c := &client{t: t, g: g, pid: 1}
	c.hello()
	_, id := c.open(srv.URL)
	if _, st := c.readAll(id); st != StClientGeneral {
		t.Fatalf("untrusted certificate: status %d", st)
	}
	pool := x509.NewCertPool()
	pool.AddCert(srv.Certificate())
	g2 := newGW(t, Config{Policy: local, RootCAs: pool})
	c2 := &client{t: t, g: g2, pid: 1}
	c2.hello()
	_, id = c2.open(srv.URL)
	if got, _ := c2.readAll(id); !bytes.HasPrefix(got, []byte("HTTP/1.0 200 OK\r\n")) ||
		!bytes.HasSuffix(got, []byte("\r\n\r\nsecure")) {
		t.Fatalf("trusted: %q", got)
	}
}

func TestTCPEchoHalfCloseAndBackpressure(t *testing.T) {
	l, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer l.Close()
	go func() {
		c, err := l.Accept()
		if err != nil {
			return
		}
		io.Copy(c, c) // echo until the client half-closes
		c.Close()
	}()
	g := newGW(t, Config{Policy: local, BufSize: 300, OutSize: 200})
	c := &client{t: t, g: g, pid: 9}
	c.hello()
	st, id := c.open("tcp://" + l.Addr().String())
	if st != StSuccess {
		t.Fatal(st)
	}
	for c.do(CmdPoll, 0, id).Payload[1]&PollOut == 0 {
		time.Sleep(time.Millisecond)
	}
	msg := bytes.Repeat([]byte("0123456789"), 100)
	sent := 0
	for sent < len(msg) {
		n := int(c.do(CmdWrite, id, msg[sent:min(sent+120, len(msg))]...).Payload[1])
		sent += n
		if n == 0 {
			time.Sleep(time.Millisecond) // queue full: backpressure
		}
		c.g.mu.Lock()
		cn := c.g.conns[id]
		c.g.mu.Unlock()
		cn.mu.Lock()
		if len(cn.in) > 300 || len(cn.out) > 200 {
			t.Fatalf("buffers past their bounds: in %d out %d", len(cn.in), len(cn.out))
		}
		cn.mu.Unlock()
		c.do(CmdRead, id, MaxRead) // drain the echo, as the Apple would
	}
	c.do(CmdShutdown, id)
	_, st = c.readAll(id)
	if st != StSuccess && st != StEOF {
		t.Fatalf("after shutdown: %d", st)
	}
	if p := c.do(CmdPoll, 0, id).Payload[1]; p&PollHup == 0 {
		t.Fatalf("poll after remote close: %02x", p)
	}
	if w := c.do(CmdWrite, id, 'x').Payload; w[0] == StSuccess && w[1] != 0 {
		t.Fatal("write accepted after shutdown")
	}
}

func TestEchoBytesExact(t *testing.T) {
	l, _ := net.Listen("tcp", "127.0.0.1:0")
	defer l.Close()
	go func() {
		c, err := l.Accept()
		if err == nil {
			io.Copy(c, c)
			c.Close()
		}
	}()
	g := newGW(t, Config{Policy: local})
	c := &client{t: t, g: g, pid: 2}
	c.hello()
	_, id := c.open("tcp://" + l.Addr().String())
	msg := []byte{}
	for i := 0; i < 600; i++ {
		msg = append(msg, byte(i*7))
	}
	for c.do(CmdPoll, 0, id).Payload[1]&PollOut == 0 {
		time.Sleep(time.Millisecond)
	}
	for s := 0; s < len(msg); {
		s += int(c.do(CmdWrite, id, msg[s:min(s+100, len(msg))]...).Payload[1])
	}
	c.do(CmdShutdown, id)
	got, _ := c.readAll(id)
	if !bytes.Equal(got, msg) {
		t.Fatalf("echo: %d bytes, want %d", len(got), len(msg))
	}
}

func TestReplayEpochLimitsIdle(t *testing.T) {
	slow := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		select {
		case <-r.Context().Done():
		case <-time.After(5 * time.Second):
		}
	}))
	defer slow.Close()
	g := newGW(t, Config{Policy: local, MaxPerPid: 2, MaxConns: 3, IdleTimeout: 700 * time.Millisecond})
	c := &client{t: t, g: g, pid: 3}
	c.hello()
	_, a := c.open(slow.URL)
	_, b := c.open(slow.URL)
	if st, _ := c.open(slow.URL); st != StNoBuffers {
		t.Fatalf("third conn for one pid: %d", st)
	}
	// a repeated sequence number replays the cached reply, not a new OPEN
	before := g.Stats().Opens
	r1, _ := g.Handle(&Frame{Svc: SvcNet, Pid: 3, Seq: c.seq, Cmd: CmdOpen, Epoch: c.epoch, Payload: []byte("r" + slow.URL)})
	if g.Stats().Opens != before || g.Stats().Replays != 1 || r1.Payload[0] != StNoBuffers {
		t.Fatalf("replay re-executed: %+v", g.Stats())
	}
	changed, _ := g.Handle(&Frame{Svc: SvcNet, Pid: 3, Seq: c.seq, Cmd: CmdOpen, Epoch: c.epoch, Payload: []byte("r" + slow.URL + "/changed")})
	if changed.Payload[0] != StInvalidCommand || g.Stats().Opens != before {
		t.Fatalf("sequence reuse with different data was accepted: %v", changed.Payload)
	}
	// another pid shares the total limit
	d := &client{t: t, g: g, pid: 4}
	d.hello()
	d.open(slow.URL)
	if st, _ := d.open(slow.URL); st != StNoBuffers {
		t.Fatalf("total limit: %d", st)
	}
	// HELLO from pid 3 again: its process is gone, its conns are closed
	c.hello()
	if r := c.do(CmdStatus, a); r.Payload[0] != StNotConnected {
		t.Fatalf("orphan conn survived hello: %v", r.Payload)
	}
	_ = b
	// restart: old epoch refused with conn-reset
	g.Restart()
	if r := c.do(CmdStatus, 1); r.Payload[0] != StConnReset {
		t.Fatalf("stale epoch: %v", r.Payload)
	}
	if g.Stats().Active != 0 {
		t.Fatal("restart left connections")
	}
	// idle reaping
	c.hello()
	c.open(slow.URL)
	time.Sleep(1500 * time.Millisecond)
	if s := g.Stats(); s.Active != 0 || s.IdleClosed == 0 {
		t.Fatalf("idle conn not reaped: %+v", s)
	}
	// down: no replies, then a new epoch
	old := c.epoch
	g.Down(200 * time.Millisecond)
	if _, ok := g.Handle(&Frame{Svc: SvcNet, Pid: 3, Seq: 99, Cmd: CmdStatus, Epoch: old}); ok {
		t.Fatal("down gateway replied")
	}
	time.Sleep(400 * time.Millisecond)
	c.hello()
	if c.epoch == old {
		t.Fatal("epoch unchanged after restart")
	}
}

// TestServeOverAStream runs the wire path: frames through a pipe, with a
// single-byte reply credits and a raw XOFF/XON from the Apple in between.
func TestServeOverAStream(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { io.WriteString(w, strings.Repeat("x", 300)) }))
	defer srv.Close()
	g := newGW(t, Config{Policy: local})
	a, b := net.Pipe()
	go g.Serve(b)
	defer a.Close()
	send := func(wire []byte) {
		t.Helper()
		if _, err := a.Write(wire); err != nil {
			t.Fatal(err)
		}
	}
	rd := func(dec *Decoder, granted bool) *Frame {
		t.Helper()
		var buf [1]byte
		a.SetReadDeadline(time.Now().Add(3 * time.Second))
		for {
			if !granted {
				send([]byte{Credit})
			}
			granted = false
			if _, err := a.Read(buf[:]); err != nil {
				t.Fatal(err)
			}
			if f, _ := dec.Feed(buf[0]); f != nil {
				return f
			}
		}
	}
	dec := &Decoder{}
	send(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdHello}))
	var probe [1]byte
	assertPaused := func() {
		t.Helper()
		a.SetReadDeadline(time.Now().Add(30 * time.Millisecond))
		if _, err := a.Read(probe[:]); !errors.Is(err, os.ErrDeadlineExceeded) {
			t.Fatalf("received byte %02x without permission: %v", probe[0], err)
		}
	}
	assertPaused()
	h := rd(dec, false)
	send(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 2, Cmd: CmdOpen, Epoch: h.Epoch, Payload: []byte("r" + srv.URL)}))
	send([]byte{XOFF, Credit})
	assertPaused()
	send([]byte{XON})
	if f := rd(dec, true); f.Payload[0] != StSuccess {
		t.Fatalf("open over the wire: %v", f.Payload)
	}
	// A generation change discards unsent response bytes. The next
	// request carrying the previous epoch gets a reset response.
	send(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 3, Cmd: CmdStats, Epoch: h.Epoch}))
	send([]byte{Credit})
	if _, err := a.Read(probe[:]); err != nil || probe[0] != FlagByte {
		t.Fatalf("partial reply: %x (%v)", probe, err)
	}
	g.Restart()
	send([]byte{Credit})
	assertPaused()
	send(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 4, Cmd: CmdStats, Epoch: h.Epoch}))
	if f := rd(dec, false); f.Payload[0] != StConnReset || f.Epoch == h.Epoch || f.Seq != 4 {
		t.Fatalf("reset after cutting an old reply: %+v", f)
	}
}

func TestRedirectKeepsPolicyAndTLS(t *testing.T) {
	called := make(chan struct{}, 2)
	target := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		called <- struct{}{}
		io.WriteString(w, "unexpected redirected request")
	}))
	defer target.Close()
	redirect := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.Redirect(w, r, target.URL, http.StatusFound)
	})
	plain := httptest.NewServer(redirect)
	defer plain.Close()
	secure := httptest.NewTLSServer(redirect)
	defer secure.Close()
	roots := x509.NewCertPool()
	roots.AddCert(secure.Certificate())
	var cases = []struct {
		url   string
		ports []int
	}{
		{plain.URL, []int{plain.Listener.Addr().(*net.TCPAddr).Port}},
		{secure.URL, []int{secure.Listener.Addr().(*net.TCPAddr).Port, target.Listener.Addr().(*net.TCPAddr).Port}},
	}
	for _, tt := range cases {
		g := newGW(t, Config{Policy: Policy{Allow: []Rule{{CIDR: "127.0.0.1/32", Ports: tt.ports}}}, RootCAs: roots})
		c := &client{t: t, g: g, pid: 1}
		c.hello()
		st, id := c.open(tt.url)
		if st != StSuccess {
			t.Fatalf("opening permitted original URL: %d", st)
		}
		if _, status := c.readAll(id); status != StAccessDenied {
			t.Fatalf("redirect from %s: status %d", tt.url, status)
		}
	}
	select {
	case <-called:
		t.Fatal("a forbidden redirect reached its target")
	default:
	}
}

func TestHostRuleChecksResolvedAddress(t *testing.T) {
	policy := Policy{Allow: []Rule{{Host: "localhost", Ports: []int{80}}}}
	conn, err := policy.Dialer(time.Second, nil)(t.Context(), "tcp", "localhost:80")
	if conn != nil {
		conn.Close()
	}
	if !errors.Is(err, ErrDenied) {
		t.Fatalf("hostname rule must reject resolved loopback: %v", err)
	}
}

func TestTCPStalledWriteAndDialTimeout(t *testing.T) {
	g := newGW(t, Config{Policy: local, OutSize: 16, WriteTimeout: 100 * time.Millisecond})
	upstream, peer := net.Pipe()
	defer peer.Close()
	g.dial = func(context.Context, string, string) (net.Conn, error) { return upstream, nil }
	c := &client{t: t, g: g, pid: 1}
	c.hello()
	_, id := c.open("tcp://127.0.0.1:12345")
	if got := c.do(CmdWrite, id, bytes.Repeat([]byte{0xAB}, 32)...).Payload; !bytes.Equal(got, []byte{StSuccess, 16}) {
		t.Fatalf("write did not short-queue: %v", got)
	}
	if got := c.do(CmdWrite, id, 42).Payload; !bytes.Equal(got, []byte{StSuccess, 0}) {
		t.Fatalf("in-flight bytes should fill the queue: %v", got)
	}
	if _, status := c.readAll(id); status != StSocketTimeout {
		t.Fatalf("stalled TCP write returned status %d", status)
	}
	if s := g.Stats(); s.MaxTxBuffered != 16 || s.BytesFromApple != 16 {
		t.Fatalf("stalled writer stats: %+v", s)
	}
	peer.SetReadDeadline(time.Now().Add(time.Second))
	if _, err := peer.Read(make([]byte, 1)); err != io.EOF {
		t.Fatalf("terminal write error did not close TCP: %v", err)
	}
	c.do(CmdClose, id)
	g.dial = func(context.Context, string, string) (net.Conn, error) { return nil, context.DeadlineExceeded }
	_, id = c.open("tcp://127.0.0.1:12345")
	if _, status := c.readAll(id); status != StSocketTimeout {
		t.Fatalf("dial deadline returned status %d", status)
	}
}

func TestReadEOFStillAllowsTCPWrite(t *testing.T) {
	listener, err := net.ListenTCP("tcp4", &net.TCPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	got := make(chan []byte, 1)
	go func() {
		conn, err := listener.AcceptTCP()
		if err == nil {
			defer conn.Close()
			conn.SetDeadline(time.Now().Add(2 * time.Second))
			conn.CloseWrite()
			b, _ := io.ReadAll(conn)
			got <- b
		}
	}()
	g := newGW(t, Config{Policy: local})
	c := &client{t: t, g: g, pid: 2}
	c.hello()
	_, id := c.open("tcp://" + listener.Addr().String())
	if _, status := c.readAll(id); status != StEOF {
		t.Fatalf("reading remote FIN: %d", status)
	}
	if events := c.do(CmdPoll, 0, id).Payload[1]; events&(PollHup|PollOut) != PollHup|PollOut {
		t.Fatalf("remote FIN events: %02x", events)
	}
	if r := c.do(CmdWrite, id, 'x'); r.Payload[1] != 1 {
		t.Fatalf("post-FIN write: %v", r.Payload)
	}
	c.do(CmdShutdown, id)
	select {
	case b := <-got:
		if string(b) != "x" {
			t.Fatalf("write before local FIN: %q", b)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("peer did not see local FIN")
	}
}

func TestServeCreditAndUnsentAccounting(t *testing.T) {
	g := newGW(t, Config{Policy: local})
	apple, gw := net.Pipe()
	done := make(chan struct{})
	go func() {
		defer close(done)
		g.Serve(gw)
	}()
	defer func() {
		apple.Close()
		<-done
	}()

	req1 := Encode(Frame{Svc: SvcNet, Pid: 3, Seq: 1, Cmd: CmdHello})
	if _, err := apple.Write(req1); err != nil {
		t.Fatal(err)
	}
	// Drain full HELLO reply one credit at a time.
	var dec Decoder
	var hello *Frame
	var helloWireLen uint64
	for hello == nil {
		if _, err := apple.Write([]byte{Credit}); err != nil {
			t.Fatal(err)
		}
		var b [1]byte
		if _, err := io.ReadFull(apple, b[:]); err != nil {
			t.Fatal(err)
		}
		helloWireLen++
		var err error
		hello, err = dec.Feed(b[0])
		if err != nil {
			t.Fatal(err)
		}
	}
	deadline := time.Now().Add(time.Second)
	for g.Stats().PendingUnsent != 0 && time.Now().Before(deadline) {
		time.Sleep(time.Millisecond)
	}
	if s := g.Stats(); s.Credits != helloWireLen || s.ReplyBytes != helloWireLen || s.PendingUnsent != 0 {
		t.Fatalf("after full HELLO: %+v (want credits=replyBytes=%d, pendingUnsent=0)", s, helloWireLen)
	}

	// Send STATS request, grant 3 credits (partial reply), then supersede with replay.
	req2 := Encode(Frame{Svc: SvcNet, Pid: 3, Seq: 2, Cmd: CmdStats, Epoch: hello.Epoch})
	if _, err := apple.Write(req2); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 3; i++ {
		if _, err := apple.Write([]byte{Credit}); err != nil {
			t.Fatal(err)
		}
		var b [1]byte
		if _, err := io.ReadFull(apple, b[:]); err != nil {
			t.Fatal(err)
		}
	}
	// Supersede with replay of seq 2 and grant 2 credits, then close wire.
	if _, err := apple.Write(req2); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ {
		if _, err := apple.Write([]byte{Credit}); err != nil {
			t.Fatal(err)
		}
		var b [1]byte
		if _, err := io.ReadFull(apple, b[:]); err != nil {
			t.Fatal(err)
		}
	}
	apple.Close()
	<-done

	s := g.Stats()
	if s.Credits != helloWireLen+5 || s.ReplyBytes != helloWireLen+5 {
		t.Fatalf("credits/replyBytes mismatch: %+v", s)
	}
	if s.PendingUnsent == 0 {
		t.Fatalf("expected non-zero PendingUnsent from superseded and closed partial replies: %+v", s)
	}
}

// ---- P14 counter-gate tests -------------------------------------------------

func servePipe(t *testing.T, cfg Config) net.Conn {
	t.Helper()
	g := newGW(t, cfg)
	apple, gw := net.Pipe()
	done := make(chan struct{})
	go func() { defer close(done); g.Serve(gw) }()
	t.Cleanup(func() { apple.Close(); <-done })
	return apple
}

func drainBytes(t *testing.T, apple net.Conn, n int) []byte {
	t.Helper()
	out := make([]byte, 0, n)
	var buf [1]byte
	for i := 0; i < n; i++ {
		apple.SetReadDeadline(time.Now().Add(2 * time.Second))
		if _, err := io.ReadFull(apple, buf[:]); err != nil {
			t.Fatalf("reply byte %d/%d: %v", i+1, n, err)
		}
		out = append(out, buf[0])
	}
	return out
}

func assertNoByte(t *testing.T, apple net.Conn, d time.Duration) {
	t.Helper()
	apple.SetReadDeadline(time.Now().Add(d))
	var b [1]byte
	if _, err := apple.Read(b[:]); !errors.Is(err, os.ErrDeadlineExceeded) {
		t.Fatalf("unexpected byte %02x (err %v)", b[0], err)
	}
}

// TestServeCounterGateReleasesBurst: credits banked while paused must each
// release one reply byte (the old boolean collapsed the burst to one). Uses an
// explicit MaxCredit: 2 since the default is now the strict P14 window=1.
func TestServeCounterGateReleasesBurst(t *testing.T) {
	apple := servePipe(t, Config{Policy: local, MaxCredit: 2})
	if _, err := apple.Write(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdHello})); err != nil {
		t.Fatal(err)
	}
	if _, err := apple.Write([]byte{XOFF, Credit, Credit}); err != nil {
		t.Fatal(err)
	}
	time.Sleep(60 * time.Millisecond)
	assertNoByte(t, apple, 40*time.Millisecond) // paused: nothing leaves
	if _, err := apple.Write([]byte{XON}); err != nil {
		t.Fatal(err)
	}
	drainBytes(t, apple, 2)
	assertNoByte(t, apple, 40*time.Millisecond) // exactly 2 credits -> no 3rd byte
}

// TestServeCounterGateBoundsStaleCreditsAtOne: a flood of idle credits is
// dropped on the next request (P14 A2-479 cross-frame reset), so a stale
// accumulation cannot emit any premature byte; a fresh credit then releases one.
func TestServeCounterGateBoundsStaleCreditsAtOne(t *testing.T) {
	apple := servePipe(t, Config{Policy: local})
	for i := 0; i < 100; i++ {
		if _, err := apple.Write([]byte{Credit}); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := apple.Write(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdHello})); err != nil {
		t.Fatal(err)
	}
	assertNoByte(t, apple, 50*time.Millisecond) // stale credits dropped: no burst
	if _, err := apple.Write([]byte{Credit}); err != nil {
		t.Fatal(err)
	}
	drainBytes(t, apple, 1)
	assertNoByte(t, apple, 40*time.Millisecond) // exactly 1 credit -> no 2nd byte
}

// TestServeCounterGateDropsCreditsOnSupersede: a new request drops the credits
// banked for the superseded reply.
func TestServeCounterGateDropsCreditsOnSupersede(t *testing.T) {
	apple := servePipe(t, Config{Policy: local, MaxCredit: 2})
	req := Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdHello})
	if _, err := apple.Write(req); err != nil {
		t.Fatal(err)
	}
	if _, err := apple.Write([]byte{XOFF, Credit, Credit}); err != nil {
		t.Fatal(err)
	}
	time.Sleep(60 * time.Millisecond)
	if _, err := apple.Write(req); err != nil { // supersede
		t.Fatal(err)
	}
	time.Sleep(60 * time.Millisecond)
	if _, err := apple.Write([]byte{XON}); err != nil {
		t.Fatal(err)
	}
	time.Sleep(60 * time.Millisecond)
	assertNoByte(t, apple, 40*time.Millisecond) // stale credits dropped
	if _, err := apple.Write([]byte{Credit}); err != nil {
		t.Fatal(err)
	}
	drainBytes(t, apple, 1)
	assertNoByte(t, apple, 40*time.Millisecond)
}

// TestServeSequentialOddLengthReplyNoBleed: an odd-length reply (HELLO) leaves
// the guest with a trailing credit; the following request must emit no reply
// byte before the guest grants its post-frame credit. The gateway drops banked
// credits on every new request (A2-479).
func TestServeSequentialOddLengthReplyNoBleed(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		io.WriteString(w, "x")
	}))
	defer srv.Close()
	apple := servePipe(t, Config{Policy: local})
	if _, err := apple.Write(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdHello})); err != nil {
		t.Fatal(err)
	}
	var dec Decoder
	var h *Frame
	for h == nil {
		if _, err := apple.Write([]byte{Credit}); err != nil {
			t.Fatal(err)
		}
		var b [1]byte
		apple.SetReadDeadline(time.Now().Add(3 * time.Second))
		if _, err := io.ReadFull(apple, b[:]); err != nil {
			t.Fatal(err)
		}
		h, _ = dec.Feed(b[0])
	}
	if _, err := apple.Write([]byte{Credit}); err != nil { // trailing credit
		t.Fatal(err)
	}
	open := Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 2, Cmd: CmdOpen, Epoch: h.Epoch, Payload: []byte("r" + srv.URL)})
	if _, err := apple.Write(open); err != nil {
		t.Fatal(err)
	}
	assertNoByte(t, apple, 60*time.Millisecond) // no premature byte for OPEN
	if _, err := apple.Write([]byte{Credit}); err != nil {
		t.Fatal(err)
	}
	drainBytes(t, apple, 1)
}

// An opted-in receiver grants eight bytes while paused. Resume releases no
// more than eight, including when extra credits are offered.
func TestServeWindowEightBounded(t *testing.T) {
	apple := servePipe(t, Config{Policy: local, MaxCredit: 8})
	if _, err := apple.Write(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdHello})); err != nil {
		t.Fatal(err)
	}
	if _, err := apple.Write(append([]byte{XOFF}, bytes.Repeat([]byte{Credit}, 12)...)); err != nil {
		t.Fatal(err)
	}
	time.Sleep(60 * time.Millisecond)
	assertNoByte(t, apple, 40*time.Millisecond)
	if _, err := apple.Write([]byte{XON}); err != nil {
		t.Fatal(err)
	}
	drainBytes(t, apple, 8)
	assertNoByte(t, apple, 40*time.Millisecond)
}

// Each window reconstructs a complete escaped frame without dropping bytes.
// Credits never exceed the configured window and the decoder checks its CRC.
func TestServeWindowFrames(t *testing.T) {
	for _, window := range []int{1, 2, 8} {
		t.Run(fmt.Sprintf("window-%d", window), func(t *testing.T) {
			apple := servePipe(t, Config{Policy: local, MaxCredit: window})
			if _, err := apple.Write(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdHello})); err != nil {
				t.Fatal(err)
			}
			var decoder Decoder
			var frame *Frame
			remaining := 0
			for frame == nil {
				if remaining == 0 {
					if _, err := apple.Write(bytes.Repeat([]byte{Credit}, window)); err != nil {
						t.Fatal(err)
					}
					remaining = window
				}
				var one [1]byte
				if _, err := io.ReadFull(apple, one[:]); err != nil {
					t.Fatal(err)
				}
				remaining--
				var err error
				frame, err = decoder.Feed(one[0])
				if err != nil {
					t.Fatal(err)
				}
			}
			if frame.Cmd != CmdHello|0x80 || frame.Pid != 1 || len(frame.Payload) == 0 {
				t.Fatalf("bad reply %+v", frame)
			}
		})
	}
}

type partialWriteConn struct{ net.Conn }

func (c partialWriteConn) Write(p []byte) (int, error) {
	if len(p) > 2 {
		p = p[:2]
	}
	return c.Conn.Write(p)
}

func TestServeWindowPartialWrites(t *testing.T) {
	g := newGW(t, Config{Policy: local, MaxCredit: 8})
	apple, gw := net.Pipe()
	done := make(chan struct{})
	go func() { defer close(done); _ = g.Serve(partialWriteConn{gw}) }()
	defer func() { apple.Close(); <-done }()
	if _, err := apple.Write(Encode(Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdHello})); err != nil {
		t.Fatal(err)
	}
	var d Decoder
	var frame *Frame
	left := 0
	for frame == nil {
		if left == 0 {
			if _, err := apple.Write(bytes.Repeat([]byte{Credit}, 8)); err != nil {
				t.Fatal(err)
			}
			left = 8
		}
		var b [1]byte
		if _, err := io.ReadFull(apple, b[:]); err != nil {
			t.Fatal(err)
		}
		left--
		var err error
		frame, err = d.Feed(b[0])
		if err != nil {
			t.Fatal(err)
		}
	}
	if frame.Cmd != CmdHello|0x80 || frame.Pid != 1 {
		t.Fatalf("bad frame %+v", frame)
	}
}

// A streamed response spans many escaped READ frames and window refills.
func TestServeWindowEightLargeReply(t *testing.T) {
	body := make([]byte, 8320)
	for i := range body {
		body[i] = byte(i)
	}
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { _, _ = w.Write(body) }))
	defer srv.Close()
	g := newGW(t, Config{Policy: local, MaxCredit: 8})
	c := &client{t: t, g: g, pid: 7}
	c.hello()
	st, id := c.open(srv.URL)
	if st != StSuccess {
		t.Fatalf("open %d", st)
	}
	apple, gw := net.Pipe()
	done := make(chan struct{})
	go func() { defer close(done); _ = g.Serve(gw) }()
	defer func() { apple.Close(); <-done }()
	var out []byte
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		c.seq++
		request := Encode(Frame{Svc: SvcNet, Pid: c.pid, Seq: c.seq, Cmd: CmdRead, Conn: id, Epoch: c.epoch, Payload: []byte{MaxRead}})
		if _, err := apple.Write(request); err != nil {
			t.Fatal(err)
		}
		var d Decoder
		var response *Frame
		remaining := 0
		for response == nil {
			if remaining == 0 {
				if _, err := apple.Write(bytes.Repeat([]byte{Credit}, 8)); err != nil {
					t.Fatal(err)
				}
				remaining = 8
			}
			var one [1]byte
			_ = apple.SetReadDeadline(time.Now().Add(2 * time.Second))
			if _, err := io.ReadFull(apple, one[:]); err != nil {
				t.Fatal(err)
			}
			remaining--
			var err error
			response, err = d.Feed(one[0])
			if err != nil {
				t.Fatal(err)
			}
		}
		if response.Seq != c.seq || response.Cmd != CmdRead|0x80 || len(response.Payload) < 2 {
			t.Fatalf("reply %+v", response)
		}
		out = append(out, response.Payload[2:]...)
		if response.Payload[1]&RdEOF != 0 {
			if !bytes.HasSuffix(out, body) || !bytes.HasPrefix(out, []byte("HTTP/")) {
				t.Fatalf("stream mismatch: got %d bytes", len(out))
			}
			return
		}
		if len(response.Payload) == 2 {
			time.Sleep(time.Millisecond)
		}
	}
	t.Fatalf("stream timed out after %d bytes", len(out))
}

// A2-3852: CmdWrite acks when bytes queue in c.out, and serveConn's writer
// drains them asynchronously. A CmdClose that lands before the drain (the
// guest's DRAINING poll timing out under host load, then net_close) used to
// close rc at once and discard the queued tail (the 8128/8192 httpd loss).
// closeLocked must hand rc to the writer, which drains c.out first.
func TestCloseDrainsQueuedOutput(t *testing.T) {
	g := newGW(t, Config{Policy: local})
	gwEnd, peer := net.Pipe()
	defer peer.Close()
	c := &conn{id: 7, pid: 2, tcp: true}
	c.cond = sync.NewCond(&c.mu)
	g.conns[7] = c
	tail := bytes.Repeat([]byte("x"), 64) // the lost final frame of an 8 KiB file
	c.mu.Lock()
	c.out = append(c.out, tail...)
	c.mu.Unlock()
	go g.serveConn(c, gwEnd)
	// Let the writer take the queue and block on the pipe (nobody reads yet),
	// then close exactly as CmdClose does, with bytes still queued/in flight.
	time.Sleep(50 * time.Millisecond)
	g.mu.Lock()
	g.closeLocked(c)
	g.mu.Unlock()
	peer.SetReadDeadline(time.Now().Add(3 * time.Second))
	got, err := io.ReadAll(peer)
	if err != nil {
		t.Fatalf("reading drained tail: %v (got %d bytes)", err, len(got))
	}
	if !bytes.Equal(got, tail) {
		t.Fatalf("close discarded queued output: got %d bytes, want %d", len(got), len(tail))
	}
}

// NETGW-01: draining queued output on close must be bounded. Against a
// peer that never reads, rc must close within closeDrainTimeout (not the
// 30s WriteTimeout or TCP retransmission time), the writer goroutine must
// exit (wrActive false), and the peer must see EOF with no bytes delivered
// past the stall. Both entry orders are covered: writer already blocked in
// Write when close lands, and close already recorded when serveConn starts.
func TestCloseDrainStalledPeer(t *testing.T) {
	for _, entry := range []string{"blocked-writer", "closed-on-entry"} {
		t.Run(entry, func(t *testing.T) {
			g := newGW(t, Config{Policy: local})
			gwEnd, peer := net.Pipe()
			defer peer.Close()
			c := &conn{id: 7, pid: 2, tcp: true}
			c.cond = sync.NewCond(&c.mu)
			g.conns[7] = c
			c.mu.Lock()
			c.out = append(c.out, bytes.Repeat([]byte("x"), 64)...)
			c.mu.Unlock()
			start := time.Now()
			if entry == "blocked-writer" {
				go g.serveConn(c, gwEnd)
				time.Sleep(50 * time.Millisecond) // writer blocks on the unread pipe
			}
			g.mu.Lock()
			g.closeLocked(c)
			g.mu.Unlock()
			if entry == "closed-on-entry" {
				go g.serveConn(c, gwEnd)
			}
			// Never read: the writer must time out on its own. (Reading here
			// would unblock the pipe Write and deliver the bytes, which is
			// the draining-peer case TestCloseDrainsQueuedOutput covers.)
			// Wait for the writer to become active first (the closed-on-entry
			// case starts serveConn after closeLocked), then for its exit.
			for until := time.Now().Add(2 * time.Second); ; {
				c.mu.Lock()
				active := c.wrActive
				c.mu.Unlock()
				if active {
					break
				}
				if time.Now().After(until) {
					t.Fatal("writer never became active")
				}
				time.Sleep(10 * time.Millisecond)
			}
			deadline := start.Add(2*closeDrainTimeout + 2*time.Second)
			for {
				c.mu.Lock()
				active := c.wrActive
				c.mu.Unlock()
				if !active {
					break
				}
				if time.Now().After(deadline) {
					t.Fatal("writer goroutine still active after close-drain deadline")
				}
				time.Sleep(10 * time.Millisecond)
			}
			if elapsed := time.Since(start); elapsed < closeDrainTimeout-500*time.Millisecond || elapsed > 2*closeDrainTimeout+2*time.Second {
				t.Fatalf("close drain took %v, want about the %v deadline", elapsed, closeDrainTimeout)
			}
			// rc is closed by now: the peer sees EOF and no delivered bytes.
			peer.SetReadDeadline(time.Now().Add(2 * time.Second))
			buf := make([]byte, 1)
			if n, err := peer.Read(buf); n != 0 || err != io.EOF {
				t.Fatalf("peer read after drain timeout: n=%d err=%v, want 0/EOF", n, err)
			}
		})
	}
}
