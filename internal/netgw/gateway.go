// Package netgw is the host side of apple2-lab's network gateway: Apple II
// programs send small framed requests over a serial line and the host does
// the network work (TCP, HTTP, TLS: everything the 65C02 should not do).
//
// The gateway is the security boundary. It connects only to destinations
// its Policy allows, verifies TLS certificates, and bounds every resource
// (connections in total and per process, buffered bytes per connection,
// idle time).
//
// It never blocks a request on the network: OPEN starts the connection and
// returns an id at once, READ returns whatever is buffered (possibly
// nothing), WRITE queues what fits. The Apple side therefore never waits on
// a slow server while holding the serial line; it sleeps and asks again.
//
// Command set and status codes follow the FujiNet network device
// (fujinet-firmware 6912b45, lib/device/NDevice, status_error_codes.h) so a
// later SmartPort FujiNet transport maps onto the same client API:
// connection ids play the role of FujiNet's N1:-N8: units.
package netgw

import (
	"bufio"
	"bytes"
	"context"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/netip"
	"net/url"
	"os"
	"slices"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

// Status codes (FujiNet status_error_codes.h values).
const (
	StSuccess        = 1
	StInvalidCommand = 132
	StEOF            = 136
	StTimeout        = 138
	StGeneral        = 144
	StNotImplemented = 146
	StInvalidDevspec = 165
	StAccessDenied   = 167
	StFileNotFound   = 170
	StConnRefused    = 200
	StUnreachable    = 201
	StSocketTimeout  = 202
	StConnReset      = 204
	StNotConnected   = 207
	StClientGeneral  = 214
	StServerGeneral  = 215
	StNoBuffers      = 255
)

// Commands.
const (
	CmdHello    = 'H'
	CmdOpen     = 'O'
	CmdStatus   = 'S'
	CmdRead     = 'R'
	CmdWrite    = 'W'
	CmdClose    = 'C'
	CmdShutdown = 'D'
	CmdPoll     = 'P'
	CmdStats    = 'T'
	// CmdSendU sends one fire-and-forget UDP datagram (N13 remote syslog).
	// Payload: "host:port" NUL datagram-bytes, total bounded by MaxPayload.
	CmdSendU = 'U'
	// CmdListen / CmdAccept are the inbound TCP listener foundation for
	// M6 inetd/telnetd; both fail closed unless Config.AllowListen is set.
	CmdListen = 'L'
	CmdAccept = 'A'
	// CmdPing is a fail-closed reachability/RTT probe (M6 ping); it dials
	// only when Config.AllowPing is set.
	CmdPing = 'G'
	// CmdResolve resolves one hostname (A2-650, for the maux host(1)
	// client). Payload: the name. Reply: StSuccess + "address\x00..." (up to
	// MaxPayload), or a fail status when the lookup fails.
	// Unprivileged: a plain name lookup (no dial), so no Allow gate and no
	// capability bit; fail-closed on any lookup failure.
	CmdResolve = 'N'
)

// Capability bits reported by HELLO (and by the Apple-side library).
const (
	CapTCP    = 1 << 0
	CapHTTP   = 1 << 1
	CapHTTPS  = 1 << 2 // TLS terminated and verified by the gateway
	CapPoll   = 1 << 3
	CapHalf   = 1 << 4 // shutdown(SHUT_WR)
	CapListen = 1 << 6 // CmdListen/CmdAccept (only when AllowListen)
	CapPing   = 1 << 7 // CmdPing (only when AllowPing)
)

// MaxRead is the most data one READ reply carries (2 bytes of status+flags
// precede it; the frame stays below maux's 192-byte receive high water).
const MaxRead = 128

// READ reply flags.
const (
	RdMore = 1 << 0 // more bytes are buffered now: ask again without waiting
	RdEOF  = 1 << 1 // the stream has ended and nothing more is buffered
)

// POLL flags per connection.
const (
	PollIn   = 1 << 0
	PollOut  = 1 << 1
	PollHup  = 1 << 2
	PollErr  = 1 << 3
	PollFin  = 1 << 4 // upstream write side has sent FIN
	PollNval = 1 << 7
)

// closeDrainTimeout bounds how long a closing connection's writer may
// spend draining queued output to a peer that has stopped reading
// (NETGW-01): without it the deferred rc.Close() could hang until TCP
// retransmission timeout and leak the serveConn/pump goroutines and FD.
const closeDrainTimeout = 3 * time.Second

// Connection states reported by STATUS.
const (
	StateConnecting = 0
	StateOpen       = 1
	StateEOF        = 2
	StateClosed     = 3
)

// Config bounds the gateway. Zero values take the defaults.
type Config struct {
	Policy       Policy
	MaxConns     int           // total open connections (8)
	MaxPerPid    int           // per Apple process (4)
	BufSize      int           // bytes buffered from the remote per connection (16384)
	OutSize      int           // bytes queued toward the remote per connection (4096)
	IdleTimeout  time.Duration // close a connection nobody asked about for this long (120s)
	DialTimeout  time.Duration // (10s)
	WriteTimeout time.Duration // bound a stalled remote TCP write (30s)
	// MaxCredit bounds how many reply-byte credits a paused or idle client may
	// bank before they are dropped. 1 matches the SDK's strict window=1 pacing
	// (A2-479: the 6551 shift register is wire-clocked, so any contiguous burst
	// > 1 can overrun across a kernel SEI stretch); configurable for tests.
	MaxCredit int
	RootCAs   *x509.CertPool
	Log       func(string, ...any)

	// Inbound listeners (CmdListen/CmdAccept). Fail closed: no listener
	// can be opened unless AllowListen is set.
	AllowListen bool   // default false
	ListenBind  string // bind address; default "127.0.0.1" (loopback only)
	ListenMax   int    // max concurrent listeners; default 4 when <= 0
	// ListenTCP can supply a prebound TCP socket. Nil uses net.Listen.
	ListenTCP func(address string) (net.Listener, error)

	// Reachability probe (CmdPing). Fail closed: no ping unless AllowPing.
	AllowPing   bool          // default false
	PingTimeout time.Duration // per-probe budget; default 2s when <= 0
	// PingProbe is an optional hook (tests / a different probe); nil uses the
	// default unprivileged TCP-connect RTT probe.
	PingProbe func(ctx context.Context, target string) (uint16, error)
	// ICMPProbe is an optional hook (tests) for the bare-host ICMP probe; nil
	// uses the default unprivileged IPv4 ICMP Echo (SOCK_DGRAM/IPPROTO_ICMP).
	ICMPProbe func(ctx context.Context, ip string) (uint16, error)
}

func (c *Config) defaults() {
	if c.MaxConns == 0 {
		c.MaxConns = 8
	}
	if c.MaxPerPid == 0 {
		c.MaxPerPid = 4
	}
	if c.BufSize == 0 {
		c.BufSize = 16384
	}
	if c.OutSize == 0 {
		c.OutSize = 4096
	}
	if c.IdleTimeout == 0 {
		c.IdleTimeout = 120 * time.Second
	}
	if c.DialTimeout == 0 {
		c.DialTimeout = 10 * time.Second
	}
	if c.WriteTimeout == 0 {
		c.WriteTimeout = 30 * time.Second
	}
	if c.MaxCredit == 0 {
		c.MaxCredit = 1
	}
	if c.ListenBind == "" {
		c.ListenBind = "127.0.0.1"
	}
	if c.ListenMax <= 0 {
		c.ListenMax = 4
	}
	if c.PingTimeout <= 0 {
		c.PingTimeout = 2 * time.Second
	}
}

// Stats are cumulative counters plus the current connection count.
type Stats struct {
	Requests, Replays, BadFrames, Opens, Denied, IdleClosed, Resets uint64
	BytesToApple, BytesFromApple                                    uint64
	Credits, ReplyBytes, PendingUnsent                              uint64
	Active                                                          int
	MaxActive                                                       int
	MaxRxBuffered, MaxTxBuffered                                    uint64
	NoBuffers                                                       uint64
}

type session struct {
	last  *Frame
	reply Frame
}

type conn struct {
	id, pid    byte
	tcp        bool
	mu         sync.Mutex
	cond       *sync.Cond
	in         []byte
	out        []byte
	eof        bool
	shutWr     bool
	fin        bool
	errCode    byte
	state      byte
	httpStatus int
	remote     net.Conn
	cancel     context.CancelFunc
	last       time.Time
	closed     bool
	closing    bool // closeLocked asked the writer to drain c.out, then close rc
	wrActive   bool // serveConn's writer goroutine currently owns rc
}

// Gateway serves the serial network protocol.
type Gateway struct {
	requestMu  sync.Mutex // serialize transactions with restart and shutdown
	cfg        Config
	client     *http.Client
	dial       func(ctx context.Context, network, addr string) (net.Conn, error)
	mu         sync.Mutex
	epoch      uint32
	sessions   map[byte]*session
	conns      map[byte]*conn
	listeners  map[byte]*listener
	next       byte
	stats      Stats
	downTill   time.Time
	stop       chan struct{}
	closed     bool
	toApple    atomic.Uint64
	fromApp    atomic.Uint64
	credits    atomic.Uint64
	replyBytes atomic.Uint64
	unsent     atomic.Uint64
	inFlight   atomic.Uint64
	maxRx      atomic.Uint64
	maxTx      atomic.Uint64
}

// New starts a gateway (and its idle reaper; Close stops it).
func New(cfg Config) *Gateway {
	cfg.defaults()
	cfg.Policy.Allow = slices.Clone(cfg.Policy.Allow)
	for i := range cfg.Policy.Allow {
		cfg.Policy.Allow[i].Ports = slices.Clone(cfg.Policy.Allow[i].Ports)
	}
	g := &Gateway{cfg: cfg, sessions: map[byte]*session{}, conns: map[byte]*conn{},
		listeners: map[byte]*listener{}, stop: make(chan struct{})}
	g.dial = cfg.Policy.Dialer(cfg.DialTimeout, nil)
	tr := &http.Transport{
		DialContext:            g.dial,
		Proxy:                  nil, // never route through an environment proxy
		TLSClientConfig:        &tls.Config{RootCAs: cfg.RootCAs, MinVersion: tls.VersionTLS12},
		TLSHandshakeTimeout:    cfg.DialTimeout,
		ResponseHeaderTimeout:  cfg.DialTimeout,
		MaxResponseHeaderBytes: 64 * 1024,
		MaxIdleConns:           cfg.MaxConns,
		IdleConnTimeout:        cfg.IdleTimeout,
	}
	g.client = &http.Client{Transport: tr, CheckRedirect: func(r *http.Request, via []*http.Request) error {
		if len(via) >= 5 {
			return errors.New("too many redirects")
		}
		if r.URL.Scheme != "http" && r.URL.Scheme != "https" {
			return fmt.Errorf("redirect to %s: %w", r.URL.Scheme, ErrDenied)
		}
		if via[len(via)-1].URL.Scheme == "https" && r.URL.Scheme == "http" {
			return fmt.Errorf("redirect would downgrade TLS: %w", ErrDenied)
		}
		if !g.cfg.Policy.MayAllow(r.URL.Hostname(), httpPort(r.URL)) {
			return ErrDenied
		}
		return nil
	}}
	g.newEpoch()
	go g.reaper()
	return g
}

func (g *Gateway) logf(f string, a ...any) {
	if g.cfg.Log != nil {
		g.cfg.Log(f, a...)
	}
}

func (g *Gateway) newEpoch() {
	var b [4]byte
	var epoch uint32
	for epoch == 0 || epoch == g.epoch {
		rand.Read(b[:])
		epoch = binary.LittleEndian.Uint32(b[:])
	}
	g.epoch = epoch
}

// Close stops the reaper and every connection.
func (g *Gateway) Close() {
	g.requestMu.Lock()
	defer g.requestMu.Unlock()
	if g.closed {
		return
	}
	g.closed = true
	close(g.stop)
	g.restart()
	g.client.CloseIdleConnections()
}

// Restart forgets every session and connection and picks a new epoch, as a
// restarted gateway process would. Clients see StConnReset and say HELLO.
func (g *Gateway) Restart() {
	g.requestMu.Lock()
	defer g.requestMu.Unlock()
	if !g.closed {
		g.restart()
	}
}

func (g *Gateway) restart() {
	g.mu.Lock()
	defer g.mu.Unlock()
	g.closeListenersLocked()
	for _, c := range g.conns {
		g.closeLocked(c)
	}
	g.sessions = map[byte]*session{}
	g.stats.Resets++
	g.newEpoch()
}

// Down makes the gateway ignore every request for d, then restart: a
// gateway that died and came back. A test hook.
func (g *Gateway) Down(d time.Duration) {
	g.requestMu.Lock()
	defer g.requestMu.Unlock()
	if !g.closed {
		g.restart()
		g.downTill = time.Now().Add(d)
	}
}

// Stats returns a snapshot.
func (g *Gateway) Stats() Stats {
	g.mu.Lock()
	defer g.mu.Unlock()
	s := g.stats
	s.Active = len(g.conns)
	s.BytesToApple, s.BytesFromApple = g.toApple.Load(), g.fromApp.Load()
	s.Credits, s.ReplyBytes = g.credits.Load(), g.replyBytes.Load()
	s.PendingUnsent = g.unsent.Load() + g.inFlight.Load()
	s.MaxRxBuffered, s.MaxTxBuffered = g.maxRx.Load(), g.maxTx.Load()
	return s
}

func (g *Gateway) reaper() {
	t := time.NewTicker(500 * time.Millisecond)
	defer t.Stop()
	for {
		select {
		case <-g.stop:
			return
		case <-t.C:
		}
		g.mu.Lock()
		for _, c := range g.conns {
			c.mu.Lock()
			idle := time.Since(c.last) > g.cfg.IdleTimeout
			c.mu.Unlock()
			if idle {
				g.logf("conn %d (pid %d) idle: closed", c.id, c.pid)
				g.closeLocked(c)
				g.stats.IdleClosed++
			}
		}
		g.mu.Unlock()
	}
}

func (g *Gateway) closeLocked(c *conn) {
	delete(g.conns, c.id)
	c.mu.Lock()
	c.closed = true
	c.state = StateClosed
	// A2-3852: CmdWrite acks as soon as bytes queue in c.out, so a close
	// that lands before serveConn's writer drains the queue (e.g. the
	// guest's DRAINING poll timing out under host load, then net_close)
	// must not discard the queued tail. Hand rc to the writer: it writes
	// c.out, half-closes, then closes rc (see serveConn). If no writer
	// owns rc (none started, or it already exited after FIN), close here.
	c.shutWr = true
	c.closing = true
	rc := c.remote
	// NETGW-01: with a live writer, bound the drain: arm a short write
	// deadline now (also unblocks a Write already in flight); the writer
	// uses closeDrainTimeout for writes while closing and closes rc when
	// done or failed, which also ends pump's Read. With no live writer
	// owning rc, nothing will close it later, so close here.
	active := rc != nil && c.wrActive
	c.cond.Broadcast()
	c.mu.Unlock()
	if c.cancel != nil {
		c.cancel()
	}
	if rc != nil {
		if active {
			rc.SetWriteDeadline(time.Now().Add(closeDrainTimeout))
		} else {
			rc.Close()
		}
	}
}

func reply(req *Frame, payload ...byte) Frame {
	return Frame{Svc: req.Svc, Pid: req.Pid, Seq: req.Seq, Cmd: req.Cmd | 0x80, Conn: req.Conn, Payload: payload}
}

// Handle executes one request and returns its reply. ok is false when the
// gateway is down and sends nothing.
func (g *Gateway) Handle(req *Frame) (Frame, bool) {
	g.requestMu.Lock()
	defer g.requestMu.Unlock()
	if g.closed || time.Now().Before(g.downTill) {
		return Frame{}, false
	}
	g.mu.Lock()
	g.stats.Requests++
	epoch := g.epoch
	g.mu.Unlock()
	r := g.handle(req)
	r.Epoch = epoch
	return r, true
}

func (g *Gateway) handle(req *Frame) Frame {
	if req.Svc != SvcNet {
		return reply(req, StNotImplemented)
	}
	g.mu.Lock()
	if req.Cmd == CmdHello {
		// A HELLO from a pid means any earlier process with that pid is
		// gone (maux reuses a pid only after its owner was reaped), so its
		// connections AND listeners are orphans: close them. Reaping the
		// listeners lets a restarted inetd rebind its well-known port
		// immediately (no EADDRINUSE) and stops a leaked listener from
		// wedging ListenMax.
		for _, c := range g.conns {
			if c.pid == req.Pid {
				g.closeLocked(c)
			}
		}
		for _, l := range g.listeners {
			if l.pid == req.Pid {
				g.closeListenerLocked(l)
			}
		}
		g.sessions[req.Pid] = &session{}
		g.mu.Unlock()
		caps := CapTCP | CapHTTP | CapHTTPS | CapPoll | CapHalf
		if g.cfg.AllowListen {
			caps |= CapListen
		}
		if g.cfg.AllowPing {
			caps |= CapPing
		}
		return reply(req, StSuccess, Version, MaxRead, byte(g.cfg.MaxConns), byte(g.cfg.MaxPerPid), byte(caps), byte(caps>>8))
	}
	s := g.sessions[req.Pid]
	if s == nil || req.Epoch != g.epoch {
		g.mu.Unlock()
		return reply(req, StConnReset)
	}
	if prev := s.last; prev != nil && req.Seq == prev.Seq {
		if req.Cmd != prev.Cmd || req.Conn != prev.Conn || !bytes.Equal(req.Payload, prev.Payload) {
			g.mu.Unlock()
			return reply(req, StInvalidCommand)
		}
		g.stats.Replays++
		r := s.reply
		g.mu.Unlock()
		return r
	}
	g.mu.Unlock()
	r := g.exec(req)
	g.mu.Lock()
	last := *req
	last.Payload = bytes.Clone(req.Payload)
	s.last, s.reply = &last, r
	g.mu.Unlock()
	return r
}

func (g *Gateway) owned(req *Frame) *conn {
	g.mu.Lock()
	defer g.mu.Unlock()
	c := g.conns[req.Conn]
	if c == nil || c.pid != req.Pid {
		return nil
	}
	c.mu.Lock()
	c.last = time.Now()
	c.mu.Unlock()
	return c
}

func (g *Gateway) exec(req *Frame) Frame {
	p := req.Payload
	switch req.Cmd {
	case CmdOpen:
		if len(p) < 2 {
			return reply(req, StInvalidDevspec)
		}
		st, id := g.open(req.Pid, string(p[1:]))
		return reply(req, st, id)
	case CmdStats:
		s := g.Stats()
		return reply(req, StSuccess, byte(s.Active), byte(s.Opens), byte(s.Opens>>8), byte(s.Replays), byte(s.Replays>>8), byte(s.Denied), byte(s.IdleClosed))
	case CmdListen:
		st, id, port := g.listen(req.Pid, p)
		if st != StSuccess {
			return reply(req, st)
		}
		return reply(req, StSuccess, id, byte(port), byte(port>>8))
	case CmdAccept:
		st, id := g.accept(req.Pid, req.Conn)
		return reply(req, st, id)
	case CmdClose:
		if g.closeListener(req.Pid, req.Conn) {
			return reply(req, StSuccess)
		}
		c := g.owned(req)
		if c == nil {
			return reply(req, StNotConnected)
		}
		g.mu.Lock()
		g.closeLocked(c)
		g.mu.Unlock()
		return reply(req, StSuccess)
	case CmdPing:
		return reply(req, g.ping(p)...)
	case CmdResolve:
		return reply(req, g.resolve(p)...)
	case CmdPoll:
		if len(p) >= MaxPayload {
			return reply(req, StInvalidCommand)
		}
		out := []byte{StSuccess}
		for _, id := range p {
			out = append(out, g.pollOne(req.Pid, id))
		}
		return reply(req, out...)
	case CmdSendU:
		return reply(req, g.sendUDP(p))
	}
	c := g.owned(req)
	if c == nil {
		return reply(req, StNotConnected)
	}
	switch req.Cmd {
	case CmdStatus:
		c.mu.Lock()
		defer c.mu.Unlock()
		n := len(c.in)
		if n > 0xFFFF {
			n = 0xFFFF
		}
		st := byte(StSuccess)
		if c.errCode != 0 {
			st = c.errCode
		}
		return reply(req, st, byte(n), byte(n>>8), c.state, c.errCode, byte(c.httpStatus), byte(c.httpStatus>>8))
	case CmdRead:
		max := MaxRead
		if len(p) > 0 && int(p[0]) < max {
			max = int(p[0])
		}
		c.mu.Lock()
		defer c.mu.Unlock()
		n := min(max, len(c.in))
		data := c.in[:n]
		c.in = c.in[n:]
		c.cond.Broadcast() // room for the reader
		var fl byte
		if len(c.in) > 0 {
			fl |= RdMore
		}
		st := byte(StSuccess)
		switch {
		case len(c.in) > 0:
		case c.errCode != 0 && n == 0:
			st = c.errCode
		case c.eof:
			fl |= RdEOF
			if n == 0 {
				st = StEOF
			}
		}
		g.toApple.Add(uint64(n))
		return reply(req, append([]byte{st, fl}, data...)...)
	case CmdWrite:
		if !c.tcp {
			return reply(req, StNotImplemented, 0)
		}
		c.mu.Lock()
		defer c.mu.Unlock()
		if c.errCode != 0 {
			return reply(req, c.errCode, 0)
		}
		if c.shutWr {
			return reply(req, StNotConnected, 0)
		}
		n := min(len(p), g.cfg.OutSize-len(c.out))
		c.out = append(c.out, p[:n]...)
		recordPeak(&g.maxTx, len(c.out))
		c.cond.Broadcast()
		g.fromApp.Add(uint64(n))
		return reply(req, StSuccess, byte(n))
	case CmdShutdown:
		if !c.tcp {
			return reply(req, StNotImplemented)
		}
		c.mu.Lock()
		defer c.mu.Unlock()
		if c.errCode != 0 {
			return reply(req, c.errCode)
		}
		c.shutWr = true
		c.cond.Broadcast()
		return reply(req, StSuccess)
	}
	return reply(req, StInvalidCommand)
}

func (g *Gateway) pollOne(pid, id byte) byte {
	g.mu.Lock()
	if l := g.listeners[id]; l != nil {
		if l.pid != pid {
			g.mu.Unlock()
			return PollNval
		}
		g.mu.Unlock()
		if len(l.ch) > 0 {
			return PollIn // an inbound connection is queued for CmdAccept
		}
		return 0
	}
	c := g.conns[id]
	g.mu.Unlock()
	if c == nil || c.pid != pid {
		return PollNval
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	c.last = time.Now()
	var f byte
	if len(c.in) > 0 || c.eof || c.errCode != 0 {
		f |= PollIn
	}
	if c.tcp && (c.state == StateOpen || c.state == StateEOF) && !c.shutWr && len(c.out) < g.cfg.OutSize {
		f |= PollOut
	}
	if c.eof && len(c.in) == 0 {
		f |= PollHup
	}
	if c.errCode != 0 {
		f |= PollErr
	}
	if c.fin {
		f |= PollFin
	}
	return f
}

func httpPort(u *url.URL) int {
	if port := u.Port(); port != "" {
		n, _ := strconv.Atoi(port)
		return n
	}
	if u.Scheme == "https" {
		return 443
	}
	return 80
}

// open validates and registers a connection, then connects in the
// background. It returns a status and the new connection id.
func (g *Gateway) open(pid byte, spec string) (byte, byte) {
	if len(spec) > 200 {
		return StInvalidDevspec, 0
	}
	u, err := url.Parse(spec)
	if err != nil || u.Host == "" {
		return StInvalidDevspec, 0
	}
	scheme := strings.ToLower(u.Scheme)
	port := u.Port()
	switch scheme {
	case "http":
		if port == "" {
			port = "80"
		}
	case "https":
		if port == "" {
			port = "443"
		}
	case "tcp":
		if port == "" {
			return StInvalidDevspec, 0
		}
	default:
		return StInvalidDevspec, 0
	}
	pn, err := strconv.Atoi(port)
	if err != nil || pn <= 0 || pn > 65535 {
		return StInvalidDevspec, 0
	}
	if !g.cfg.Policy.MayAllow(u.Hostname(), pn) {
		g.mu.Lock()
		g.stats.Denied++
		g.mu.Unlock()
		g.logf("pid %d: %s denied by policy", pid, u.Host)
		return StAccessDenied, 0
	}
	g.mu.Lock()
	defer g.mu.Unlock()
	mine := 0
	for _, c := range g.conns {
		if c.pid == pid {
			mine++
		}
	}
	if len(g.conns) >= g.cfg.MaxConns || mine >= g.cfg.MaxPerPid {
		g.stats.NoBuffers++
		return StNoBuffers, 0
	}
	id := g.allocIDLocked()
	ctx, cancel := context.WithCancel(context.Background())
	c := &conn{id: id, pid: pid, tcp: scheme == "tcp", cancel: cancel, last: time.Now()}
	c.cond = sync.NewCond(&c.mu)
	g.conns[id] = c
	g.stats.Opens++
	if len(g.conns) > g.stats.MaxActive {
		g.stats.MaxActive = len(g.conns)
	}
	g.logf("pid %d: conn %d %s://%s", pid, id, scheme, u.Host)
	if c.tcp {
		go g.runTCP(ctx, c, net.JoinHostPort(u.Hostname(), port))
	} else {
		go g.runHTTP(ctx, c, u.String())
	}
	return StSuccess, id
}

// errCode maps a Go network error onto a FujiNet status.
func errCode(err error) byte {
	var dnsErr *net.DNSError
	var certErr *tls.CertificateVerificationError
	var uerr x509.UnknownAuthorityError
	var herr x509.HostnameError
	switch {
	case errors.Is(err, ErrDenied):
		return StAccessDenied
	case errors.As(err, &certErr), errors.As(err, &uerr), errors.As(err, &herr):
		return StClientGeneral
	case errors.As(err, &dnsErr):
		return StUnreachable
	case errors.Is(err, syscall.ECONNREFUSED):
		return StConnRefused
	case errors.Is(err, syscall.ECONNRESET):
		return StConnReset
	case errors.Is(err, syscall.EPIPE), errors.Is(err, io.ErrClosedPipe):
		return StNotConnected
	case errors.Is(err, os.ErrDeadlineExceeded), errors.Is(err, context.DeadlineExceeded):
		return StSocketTimeout
	}
	var ne net.Error
	if errors.As(err, &ne) && ne.Timeout() {
		return StSocketTimeout
	}
	return StGeneral
}

// sendUDP implements CmdSendU: one fire-and-forget UDP datagram (N13
// remote syslog). Payload is "host:port" NUL datagram-bytes; both parts are
// required and the whole frame is already bounded by MaxPayload. The payload
// is sent with a single Write (one Write is one datagram on the wire; a
// second Write would be a second datagram, so partial writes are errors,
// never retried). Dialing goes through the policy Dialer like TCP, and
// errors map through errCode like every other opcode. No sessions, no
// credits, no stats changes: existing TCP opcodes are untouched.
func (g *Gateway) sendUDP(p []byte) byte {
	i := bytes.IndexByte(p, 0)
	if i <= 0 || i+1 >= len(p) {
		return StInvalidDevspec
	}
	host, ps, err := net.SplitHostPort(string(p[:i]))
	if err != nil || host == "" {
		return StInvalidDevspec
	}
	port, err := strconv.Atoi(ps)
	if err != nil || port < 1 || port > 65535 {
		return StInvalidDevspec
	}
	msg := p[i+1:]
	to := g.cfg.DialTimeout
	if to <= 0 {
		to = 10 * time.Second
	}
	ctx, cancel := context.WithTimeout(context.Background(), to)
	defer cancel()
	c, err := g.dial(ctx, "udp", net.JoinHostPort(host, ps))
	if err != nil {
		return errCode(err)
	}
	defer c.Close()
	if wd := g.cfg.WriteTimeout; wd > 0 {
		_ = c.SetWriteDeadline(time.Now().Add(wd))
	}
	n, err := c.Write(msg)
	if err != nil {
		return errCode(err)
	}
	if n != len(msg) {
		return StGeneral
	}
	return StSuccess
}

func httpCode(code int) byte {
	switch {
	case code == 404 || code == 410:
		return StFileNotFound
	case code == 401 || code == 403:
		return StAccessDenied
	case code >= 500:
		return StServerGeneral
	}
	return StClientGeneral
}

func (c *conn) fail(code byte) {
	c.mu.Lock()
	if c.closed || c.errCode != 0 {
		c.mu.Unlock()
		return
	}
	c.errCode = code
	c.state = StateClosed
	rc := c.remote
	c.cond.Broadcast()
	c.mu.Unlock()
	c.cancel()
	if rc != nil {
		rc.Close()
	}
}

func recordPeak(dst *atomic.Uint64, n int) {
	for old := dst.Load(); uint64(n) > old; old = dst.Load() {
		if dst.CompareAndSwap(old, uint64(n)) {
			return
		}
	}
}

// push appends data, waiting while the buffer is full (backpressure: the
// remote is not read until the Apple drains it).
func (g *Gateway) push(c *conn, data []byte) bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	for len(data) > 0 {
		for len(c.in) >= g.cfg.BufSize && !c.closed && c.errCode == 0 {
			c.cond.Wait()
		}
		if c.closed || c.errCode != 0 {
			return false
		}
		n := min(len(data), g.cfg.BufSize-len(c.in))
		c.in = append(c.in, data[:n]...)
		recordPeak(&g.maxRx, len(c.in))
		data = data[n:]
	}
	return true
}

func (g *Gateway) pump(c *conn, r io.Reader) {
	buf := make([]byte, min(4096, g.cfg.BufSize))
	for {
		n, err := r.Read(buf)
		if n > 0 && !g.push(c, buf[:n]) {
			return
		}
		if err == io.EOF {
			c.mu.Lock()
			c.eof = true
			if c.state != StateClosed {
				c.state = StateEOF
			}
			c.cond.Broadcast()
			c.mu.Unlock()
			return
		}
		if err != nil {
			c.fail(errCode(err))
			return
		}
	}
}

func (g *Gateway) runHTTP(ctx context.Context, c *conn, u string) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, u, nil)
	if err != nil {
		c.fail(StInvalidDevspec)
		return
	}
	req.Header.Set("User-Agent", "apple2-lab-netgw/"+strconv.Itoa(Version))
	resp, err := g.client.Do(req)
	if err != nil {
		if errors.Is(err, ErrDenied) {
			g.mu.Lock()
			g.stats.Denied++
			g.mu.Unlock()
		}
		g.logf("conn %d: %v", c.id, err)
		c.fail(errCode(err))
		return
	}
	defer resp.Body.Close()
	c.mu.Lock()
	c.httpStatus = resp.StatusCode
	c.mu.Unlock()
	if resp.StatusCode >= 400 {
		c.fail(httpCode(resp.StatusCode))
		return
	}
	c.mu.Lock()
	c.state = StateOpen
	c.mu.Unlock()
	// A2-680: the guest sees the raw HTTP response, exactly as a FujiNet N:
	// read would. Go's client consumed the real status line and headers, so
	// rebuild them from resp (httpget parses the head to learn the status).
	var head bytes.Buffer
	fmt.Fprintf(&head, "HTTP/1.0 %s\r\n", resp.Status)
	_ = resp.Header.Write(&head)
	head.WriteString("\r\n")
	g.pump(c, io.MultiReader(bytes.NewReader(head.Bytes()), resp.Body))
}

func (g *Gateway) runTCP(ctx context.Context, c *conn, addr string) {
	rc, err := g.dial(ctx, "tcp", addr)
	if err != nil {
		if errors.Is(err, ErrDenied) {
			g.mu.Lock()
			g.stats.Denied++
			g.mu.Unlock()
		}
		c.fail(errCode(err))
		return
	}
	g.serveConn(c, rc)
}

// serveConn drives an established net.Conn (freshly dialed by runTCP or
// accepted by a listener) through the shared read/write/poll machinery.
func (g *Gateway) serveConn(c *conn, rc net.Conn) {
	c.mu.Lock()
	if c.closed && len(c.out) == 0 {
		c.mu.Unlock()
		rc.Close()
		return
	}
	c.remote = rc
	c.wrActive = true
	if !c.closed {
		c.state = StateOpen
	}
	c.mu.Unlock()
	defer func() {
		c.mu.Lock()
		c.wrActive = false
		closing := c.closing
		c.cond.Broadcast()
		c.mu.Unlock()
		// closeLocked may have seen wrActive=true just before this exit
		// and left rc to us; it is drained (or failed) by now.
		if closing {
			rc.Close()
		}
	}()
	go g.pump(c, rc)
	// writer: drain c.out to the remote; half-close after shutdown
	for {
		c.mu.Lock()
		for len(c.out) == 0 && !c.shutWr && c.errCode == 0 {
			c.cond.Wait()
		}
		if c.errCode != 0 {
			c.mu.Unlock()
			return
		}
		if len(c.out) == 0 && c.shutWr {
			c.mu.Unlock()
			if tcp, ok := rc.(interface{ CloseWrite() error }); ok {
				if err := tcp.CloseWrite(); err != nil {
					c.fail(errCode(err))
					return
				}
			} else {
				c.fail(StNotImplemented)
				return
			}
			c.mu.Lock()
			c.fin = true
			closing := c.closing
			c.mu.Unlock()
			// A2-3852: closeLocked handed rc to this writer; c.out is
			// drained and FIN sent, so now close rc itself. Without a
			// close (plain shutdown) rc stays open for CmdClose to end.
			if closing {
				rc.Close()
			}
			return
		}
		// Keep in-flight bytes in the queue until the socket accepts
		// them so a blocked writer still counts toward the limit.
		data := c.out
		closing := c.closing
		c.mu.Unlock()
		// NETGW-01: a closing drain is bounded by closeDrainTimeout, not
		// the normal stall timeout, so a peer that never reads cannot
		// hold this goroutine (and rc, and pump's Read) indefinitely.
		timeout := g.cfg.WriteTimeout
		if closing {
			timeout = closeDrainTimeout
		}
		rc.SetWriteDeadline(time.Now().Add(timeout))
		n, err := rc.Write(data)
		if err != nil {
			c.fail(errCode(err))
			return
		}
		if n == 0 {
			c.fail(StGeneral)
			return
		}
		c.mu.Lock()
		c.out = c.out[n:]
		c.mu.Unlock()
	}
}

// Serve runs the protocol over a serial byte stream. The client grants one
// reply byte at a time so scheduler or disk work cannot overrun the 6551's
// single-byte receive register. A new request supersedes any unsent reply.
func (g *Gateway) Serve(rw io.ReadWriteCloser) error {
	defer rw.Close()
	reader := bufio.NewReader(rw)
	var pending []byte
	var pendingReq *Frame
	var pendingLen, txCredits, txWritten int
	var generation uint32
	var paused bool
	var creditCount int // P14: replies are released one byte per credit byte
	defer func() {
		if len(pending) > 0 {
			g.unsent.Add(uint64(len(pending)))
			g.inFlight.Store(0)
			if pendingReq != nil {
				g.logf("serve close unsent: pid %d seq %d cmd %c conn %d sent %d/%d unsent %d credits %d paused %v",
					pendingReq.Pid, pendingReq.Seq, pendingReq.Cmd, pendingReq.Conn, txWritten, pendingLen, len(pending), txCredits, paused)
			}
		}
	}()
	dec := &Decoder{Flow: func(xon bool) {
		paused = !xon
		g.logf("serve flow: xon=%v pending=%d", xon, len(pending))
	}}
	for {
		b, err := reader.ReadByte()
		if err != nil {
			return err
		}
		if b == Credit {
			g.credits.Add(1)
			txCredits++
			if creditCount < g.cfg.MaxCredit {
				creditCount++
			}
		} else if f, err := dec.Feed(b); err != nil {
			g.mu.Lock()
			g.stats.BadFrames++
			g.mu.Unlock()
			g.logf("serve bad frame byte=%02x", b)
		} else if f != nil {
			if len(pending) > 0 {
				g.unsent.Add(uint64(len(pending)))
				if pendingReq != nil {
					g.logf("serve superseded: pid %d seq %d cmd %c conn %d sent %d/%d unsent %d credits %d paused %v -> by pid %d seq %d cmd %c conn %d",
						pendingReq.Pid, pendingReq.Seq, pendingReq.Cmd, pendingReq.Conn, txWritten, pendingLen, len(pending), txCredits, paused,
						f.Pid, f.Seq, f.Cmd, f.Conn)
				}
			}
			// P14 (A2-479): drop any banked credits on EVERY new request, so an
			// unconsumed trailing credit from an odd-length reply frame can never
			// leak a premature byte into the next reply before the guest enters
			// receive_frame().
			creditCount = 0
			pending, pendingReq, pendingLen, txCredits, txWritten = nil, nil, 0, 0, 0
			paused = false
			g.inFlight.Store(0)
			if r, ok := g.Handle(f); ok {
				pending = Encode(r)
				reqCopy := *f
				pendingReq = &reqCopy
				pendingLen = len(pending)
				generation = r.Epoch
				g.inFlight.Store(uint64(len(pending)))
				g.logf("serve req: pid %d seq %d cmd %c conn %d reply_len %d status %d",
					f.Pid, f.Seq, f.Cmd, f.Conn, pendingLen, r.Payload[0])
			}
		}
		// P14 counter gate: each $16 credit releases exactly one reply byte (the
		// old boolean collapsed a burst of credits arriving while paused or idle
		// down to a single send). Bounded by MaxCredit and dropped on supersede.
		for creditCount > 0 && !paused && len(pending) > 0 {
			g.mu.Lock()
			stale := generation != g.epoch
			g.mu.Unlock()
			if stale {
				g.unsent.Add(uint64(len(pending)))
				pending = nil
				g.inFlight.Store(0)
				creditCount = 0
				break
			}
			n := creditCount
			if n > len(pending) {
				n = len(pending)
			}
			written, err := rw.Write(pending[:n])
			if err != nil {
				return err
			}
			if written <= 0 || written > n {
				return io.ErrShortWrite
			}
			g.replyBytes.Add(uint64(written))
			txWritten += written
			pending = pending[written:]
			creditCount -= written
			g.inFlight.Store(uint64(len(pending)))
			if len(pending) == 0 && pendingReq != nil {
				g.logf("serve done: pid %d seq %d cmd %c conn %d sent %d/%d credits %d",
					pendingReq.Pid, pendingReq.Seq, pendingReq.Cmd, pendingReq.Conn, txWritten, pendingLen, txCredits)
			}
		}
	}
}

// ---- inbound TCP listeners (CmdListen/CmdAccept) -------------------------

// listener is an open inbound TCP listener owned by one pid. Accepted
// connections queue on ch (bounded by ListenMax) until CmdAccept promotes
// one into a normal conn slot.
type listener struct {
	id     byte
	pid    byte
	ln     net.Listener
	ch     chan net.Conn
	cancel context.CancelFunc
}

// allocIDLocked reserves a connection/listener id free in both tables.
// Caller holds g.mu.
func (g *Gateway) allocIDLocked() byte {
	id := g.next
	for {
		id++
		if id == 0 {
			id = 1
		}
		if g.conns[id] == nil && g.listeners[id] == nil {
			break
		}
	}
	g.next = id
	return id
}

func drainListener(l *listener) {
	for {
		select {
		case rc := <-l.ch:
			rc.Close()
		default:
			return
		}
	}
}

func (g *Gateway) runListen(ctx context.Context, l *listener) {
	for {
		rc, err := l.ln.Accept()
		if err != nil {
			return
		}
		select {
		case l.ch <- rc:
		case <-ctx.Done():
			rc.Close()
			return
		default:
			rc.Close() // queue full: refuse rather than block the acceptor
		}
	}
}

// listen opens a TCP listener bound to cfg.ListenBind and returns
// (status, listenerID, actualPort). port 0 asks the OS for an ephemeral port.
func (g *Gateway) listen(pid byte, p []byte) (byte, byte, int) {
	if !g.cfg.AllowListen {
		return StAccessDenied, 0, 0
	}
	if len(p) != 2 {
		return StInvalidDevspec, 0, 0
	}
	port := int(binary.LittleEndian.Uint16(p))
	g.mu.Lock()
	if len(g.listeners) >= g.cfg.ListenMax {
		g.mu.Unlock()
		return StNoBuffers, 0, 0
	}
	g.mu.Unlock()
	address := net.JoinHostPort(g.cfg.ListenBind, strconv.Itoa(port))
	listen := g.cfg.ListenTCP
	if listen == nil {
		listen = func(address string) (net.Listener, error) { return net.Listen("tcp", address) }
	}
	ln, err := listen(address)
	if err != nil {
		return errCode(err), 0, 0
	}
	g.mu.Lock()
	if len(g.listeners) >= g.cfg.ListenMax {
		g.mu.Unlock()
		ln.Close()
		return StNoBuffers, 0, 0
	}
	id := g.allocIDLocked()
	ctx, cancel := context.WithCancel(context.Background())
	l := &listener{id: id, pid: pid, ln: ln, ch: make(chan net.Conn, g.cfg.ListenMax), cancel: cancel}
	g.listeners[id] = l
	g.mu.Unlock()
	go g.runListen(ctx, l)
	actual := 0
	if ta, ok := ln.Addr().(*net.TCPAddr); ok {
		actual = ta.Port
	}
	g.logf("pid %d: listener %d on %s:%d", pid, id, g.cfg.ListenBind, actual)
	return StSuccess, id, actual
}

// accept promotes one queued listener connection into a normal conn slot
// (reusing serveConn). Non-blocking: (StSuccess, 0) means "nothing queued".
func (g *Gateway) accept(pid, lid byte) (byte, byte) {
	g.mu.Lock()
	l := g.listeners[lid]
	if l == nil || l.pid != pid {
		g.mu.Unlock()
		return StNotConnected, 0
	}
	g.mu.Unlock()
	select {
	case rc := <-l.ch:
		g.mu.Lock()
		if len(g.conns) >= g.cfg.MaxConns {
			g.mu.Unlock()
			rc.Close()
			return StNoBuffers, 0
		}
		id := g.allocIDLocked()
		_, cancel := context.WithCancel(context.Background())
		c := &conn{id: id, pid: pid, tcp: true, cancel: cancel, last: time.Now()}
		c.cond = sync.NewCond(&c.mu)
		g.conns[id] = c
		g.stats.Opens++
		if len(g.conns) > g.stats.MaxActive {
			g.stats.MaxActive = len(g.conns)
		}
		g.mu.Unlock()
		go g.serveConn(c, rc)
		g.logf("pid %d: listener %d accepted conn %d", pid, lid, id)
		return StSuccess, id
	default:
		return StSuccess, 0
	}
}

// closeListener tears down listener lid (owned by pid) and any queued
// sockets. Returns false when lid is not a listener owned by pid, so the
// caller falls back to the normal conn-close path.
// closeListenerLocked tears one listener down: cancel the acceptor goroutine,
// close the socket and drain any queued sockets. Caller holds g.mu.
func (g *Gateway) closeListenerLocked(l *listener) {
	delete(g.listeners, l.id)
	l.cancel()
	l.ln.Close()
	drainListener(l)
}

func (g *Gateway) closeListener(pid, lid byte) bool {
	g.mu.Lock()
	l := g.listeners[lid]
	if l == nil || l.pid != pid {
		g.mu.Unlock()
		return false
	}
	g.closeListenerLocked(l)
	g.mu.Unlock()
	return true
}

// closeListenersLocked tears down every listener (restart/Close/CmdHello
// orphan reap). Caller holds g.mu.
func (g *Gateway) closeListenersLocked() {
	for _, l := range g.listeners {
		g.closeListenerLocked(l)
	}
}

// ---- reachability probe (CmdPing) ----------------------------------------

// ping answers a fail-closed reachability/RTT probe.
//
// An explicit ASCII "host:port" is an unprivileged TCP connect (immediately
// closed) with PingTimeout as the budget. A bare "host" (no port) is an
// unprivileged IPv4 ICMP Echo Request/Reply: Linux admits
// SOCK_DGRAM/IPPROTO_ICMP to any process whose group is inside
// net.ipv4.ping_group_range, so this needs no root.
//
// Reply is [StSuccess, rttLo, rttHi] for a TCP probe and
// [StSuccess, rttLo, rttHi, ip0, ip1, ip2, ip3] for ICMP (the first three
// bytes stay backward compatible with older 3-byte parsers), or a single
// status byte on failure.
func (g *Gateway) ping(p []byte) []byte {
	if !g.cfg.AllowPing {
		return []byte{StAccessDenied}
	}
	if len(p) < 1 || len(p) > MaxPayload-1 {
		return []byte{StInvalidDevspec}
	}
	for _, b := range p {
		if b <= ' ' || b == 0x7F { // no whitespace/control in the spec
			return []byte{StInvalidDevspec}
		}
	}
	target := string(p)

	// A colon that separates a host and a port keeps the TCP-connect probe.
	if host, ps, err := net.SplitHostPort(target); err == nil {
		if host == "" || ps == "" {
			return []byte{StInvalidDevspec}
		}
		return g.pingTCP(host, ps, target)
	}
	// A colon that is not a valid host:port (and is not an IPv6 literal we
	// probe) is malformed; ICMP here is IPv4 only.
	if strings.Contains(target, ":") {
		return []byte{StInvalidDevspec}
	}
	return g.pingICMP(target)
}

// pingTCP is the explicit-port probe: an unprivileged connect, closed at once.
func (g *Gateway) pingTCP(host, ps, target string) []byte {
	port, err := strconv.Atoi(ps)
	if err != nil || port < 1 || port > 65535 {
		return []byte{StInvalidDevspec}
	}
	if !g.cfg.Policy.MayAllow(host, port) {
		g.mu.Lock()
		g.stats.Denied++
		g.mu.Unlock()
		return []byte{StAccessDenied}
	}
	ctx, cancel := context.WithTimeout(context.Background(), g.cfg.PingTimeout)
	defer cancel()

	if g.cfg.PingProbe != nil {
		ms, err := g.cfg.PingProbe(ctx, target)
		if err != nil {
			return []byte{errCode(err)}
		}
		return []byte{StSuccess, byte(ms), byte(ms >> 8)}
	}

	start := time.Now()
	c, err := g.dial(ctx, "tcp", net.JoinHostPort(host, ps))
	if err != nil {
		return []byte{errCode(err)}
	}
	c.Close()
	ms := uint16(time.Since(start) / time.Millisecond)
	return []byte{StSuccess, byte(ms), byte(ms >> 8)}
}

// pingICMP is the bare-host probe: resolve to IPv4 and send a real ICMP Echo.
func (g *Gateway) pingICMP(host string) []byte {
	// Cheap pre-check before resolving. Port 80 stands in for "any port": a
	// rule with no Ports matches every port, so a bare CIDR such as
	// 0.0.0.0/0 admits ICMP. A host rule also passes here.
	if !g.cfg.Policy.MayAllow(host, 80) {
		g.mu.Lock()
		g.stats.Denied++
		g.mu.Unlock()
		return []byte{StAccessDenied}
	}
	ctx, cancel := context.WithTimeout(context.Background(), g.cfg.PingTimeout)
	defer cancel()

	ip, err := resolveIPv4(ctx, host)
	if err != nil {
		return []byte{errCode(err)}
	}
	// The resolved address must be allowed too: a host rule admits a name
	// only while it resolves to a public address (DNS-rebinding protection).
	if !g.cfg.Policy.AllowAddr(host, ip, 80) {
		g.mu.Lock()
		g.stats.Denied++
		g.mu.Unlock()
		return []byte{StAccessDenied}
	}

	var ms uint16
	if g.cfg.ICMPProbe != nil {
		ms, err = g.cfg.ICMPProbe(ctx, ip.String())
	} else {
		ms, err = icmpEcho(ctx, ip)
	}
	if err != nil {
		return []byte{errCode(err)}
	}
	b := ip.As4()
	return []byte{StSuccess, byte(ms), byte(ms >> 8), b[0], b[1], b[2], b[3]}
}

// resolveIPv4 turns a host name or literal into one IPv4 address.
func resolveIPv4(ctx context.Context, host string) (netip.Addr, error) {
	if a, err := netip.ParseAddr(host); err == nil {
		if a.Is4() {
			return a, nil
		}
		if a.Is4In6() {
			return a.Unmap(), nil
		}
		return netip.Addr{}, fmt.Errorf("%s: no IPv4 address", host)
	}
	ips, err := net.DefaultResolver.LookupNetIP(ctx, "ip4", host)
	if err != nil {
		return netip.Addr{}, err
	}
	for _, a := range ips {
		if a.Is4() {
			return a, nil
		}
	}
	return netip.Addr{}, fmt.Errorf("%s: no IPv4 address", host)
}

// icmpEcho sends one unprivileged IPv4 ICMP Echo Request and waits for the
// matching Echo Reply, returning the RTT in milliseconds. The SOCK_DGRAM
// IPPROTO_ICMP socket is the "ping socket" Linux grants any process in
// net.ipv4.ping_group_range; the kernel owns the identifier.
func icmpEcho(ctx context.Context, a netip.Addr) (uint16, error) {
	ip4 := a.As4()
	fd, err := syscall.Socket(syscall.AF_INET, syscall.SOCK_DGRAM, syscall.IPPROTO_ICMP)
	if err != nil {
		return 0, err
	}
	defer syscall.Close(fd)
	sa := &syscall.SockaddrInet4{Addr: ip4}
	pkt := makeICMPEcho(uint16(os.Getpid()&0xFFFF), 1)
	start := time.Now()
	if err := syscall.Sendto(fd, pkt, 0, sa); err != nil {
		return 0, err
	}
	buf := make([]byte, 1500)
	for {
		if err := ctx.Err(); err != nil {
			return 0, err
		}
		if dl, ok := ctx.Deadline(); ok {
			remain := time.Until(dl)
			if remain <= 0 {
				return 0, context.DeadlineExceeded
			}
			tv := syscall.NsecToTimeval(remain.Nanoseconds())
			_ = syscall.SetsockoptTimeval(fd, syscall.SOL_SOCKET, syscall.SO_RCVTIMEO, &tv)
		}
		n, from, err := syscall.Recvfrom(fd, buf, 0)
		if err != nil {
			if err == syscall.EAGAIN || err == syscall.EWOULDBLOCK || err == syscall.EINTR {
				continue
			}
			return 0, err
		}
		if fa, ok := from.(*syscall.SockaddrInet4); !ok || fa.Addr != ip4 {
			continue
		}
		if n >= 8 && buf[0] == 0 && buf[1] == 0 { // Echo Reply
			return uint16(time.Since(start) / time.Millisecond), nil
		}
	}
}

// makeICMPEcho builds an 8-byte ICMP Echo Request header plus a small payload,
// checksum included.
func makeICMPEcho(id, seq uint16) []byte {
	p := make([]byte, 16)
	p[0] = 8 // Echo Request
	binary.BigEndian.PutUint16(p[4:6], id)
	binary.BigEndian.PutUint16(p[6:8], seq)
	copy(p[8:], "a2netgw\x00")
	binary.BigEndian.PutUint16(p[2:4], icmpChecksum(p))
	return p
}

// icmpChecksum is the RFC 1071 Internet checksum over b.
func icmpChecksum(b []byte) uint16 {
	var sum uint32
	for i := 0; i+1 < len(b); i += 2 {
		sum += uint32(b[i])<<8 | uint32(b[i+1])
	}
	if len(b)%2 == 1 {
		sum += uint32(b[len(b)-1]) << 8
	}
	for sum>>16 != 0 {
		sum = (sum & 0xFFFF) + (sum >> 16)
	}
	return ^uint16(sum)
}

// resolve answers CmdResolve: the payload is a hostname, the reply is the
// resolved addresses, NUL-separated, bounded by MaxPayload. It is a plain,
// unprivileged name lookup (no dial, no capability bit): it holds no
// connection state and takes no option beyond the gateway's own resolver,
// so unlike CmdPing it needs no Allow gate. Failures -- including a name
// with no addresses -- return StServerGeneral, fail-closed.
func (g *Gateway) resolve(p []byte) []byte {
	name := strings.TrimSpace(string(p))
	if name == "" || len(name) > 255 {
		return []byte{StInvalidCommand}
	}
	addrs, err := net.LookupHost(name)
	if err != nil || len(addrs) == 0 {
		return []byte{StServerGeneral}
	}
	out := make([]byte, 0, MaxPayload)
	for _, a := range addrs {
		if len(out)+len(a)+1 > MaxPayload {
			break
		}
		out = append(out, a...)
		out = append(out, 0)
	}
	if len(out) == 0 {
		return []byte{StServerGeneral}
	}
	return append([]byte{StSuccess}, out...)
}
