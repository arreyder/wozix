package syslogd

import (
	"bufio"
	"context"
	"fmt"
	"io"
	"net"
	"os"
	"sync"
	"sync/atomic"
	"time"
)

// Stats are cumulative UDP receive counters.
type Stats struct {
	Received  uint64 // datagrams read off the socket
	Logged    uint64 // messages written to the log
	Dropped   uint64 // oversized datagrams discarded whole
	Malformed uint64 // unparseable datagrams
}

// Server is a UDP syslog receiver writing JSONL (+ optional human lines)
// to one output file. It is safe for concurrent use; only Run touches the
// socket, and writes are serialized by an internal mutex.
type Server struct {
	conn   *net.UDPConn
	out    *bufio.Writer
	f      *os.File
	human  bool
	mirror io.Writer // optional live copy of human lines (e.g. stdout)
	mu     sync.Mutex
	stats  Stats
	closed atomic.Bool
}

// New binds addr (e.g. "127.0.0.1:1514") and opens outPath for append. When
// human is true every message is also appended in Human() form; when mirror
// is non-nil the same human line is written there too (mirror errors are
// ignored: a stuck console must not lose log lines).
func New(addr, outPath string, human bool, mirror io.Writer) (*Server, error) {
	a, err := net.ResolveUDPAddr("udp", addr)
	if err != nil {
		return nil, fmt.Errorf("syslogd: resolve %s: %w", addr, err)
	}
	c, err := net.ListenUDP("udp", a)
	if err != nil {
		return nil, fmt.Errorf("syslogd: listen %s: %w", addr, err)
	}
	f, err := os.OpenFile(outPath, os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0o644)
	if err != nil {
		c.Close()
		return nil, fmt.Errorf("syslogd: open %s: %w", outPath, err)
	}
	return &Server{conn: c, out: bufio.NewWriterSize(f, 64*1024), f: f, human: human, mirror: mirror}, nil
}

// Addr returns the bound address (useful when the port was 0).
func (s *Server) Addr() net.Addr { return s.conn.LocalAddr() }

// Stats returns a copy of the counters.
func (s *Server) Stats() Stats {
	return Stats{
		Received:  atomic.LoadUint64(&s.stats.Received),
		Logged:    atomic.LoadUint64(&s.stats.Logged),
		Dropped:   atomic.LoadUint64(&s.stats.Dropped),
		Malformed: atomic.LoadUint64(&s.stats.Malformed),
	}
}

// handle parses one datagram and appends it. Oversized packets are dropped
// whole (counted); malformed ones are counted and skipped.
func (s *Server) handle(pkt []byte) {
	atomic.AddUint64(&s.stats.Received, 1)
	if len(pkt) > MaxDatagram {
		atomic.AddUint64(&s.stats.Dropped, 1)
		return
	}
	m, err := Parse(pkt, time.Now())
	if err != nil {
		atomic.AddUint64(&s.stats.Malformed, 1)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed.Load() {
		return
	}
	if _, err := s.out.Write(MarshalJSONL(m)); err != nil {
		return
	}
	h := m.Human() + "\n"
	if s.human {
		if _, err := s.out.WriteString(h); err != nil {
			return
		}
	}
	if s.mirror != nil {
		_, _ = io.WriteString(s.mirror, h)
	}
	atomic.AddUint64(&s.stats.Logged, 1)
}

// Run serves until ctx is done, then flushes and closes the output file.
// Each datagram is handled inline (parse + buffered append is cheap);
// shutdown drains nothing because UDP has no backlog to drain.
func (s *Server) Run(ctx context.Context) error {
	defer s.Close()
	buf := make([]byte, 64*1024)
	for {
		if err := s.conn.SetReadDeadline(time.Now().Add(200 * time.Millisecond)); err != nil {
			return err
		}
		n, _, err := s.conn.ReadFromUDP(buf)
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			if ne, ok := err.(net.Error); ok && ne.Timeout() {
				continue
			}
			return err
		}
		pkt := make([]byte, n)
		copy(pkt, buf[:n])
		s.handle(pkt)
	}
}

// Close flushes and closes the output file and the socket. It is safe to
// call twice; Run calls it on exit.
func (s *Server) Close() error {
	if s.closed.Swap(true) {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	err1 := s.out.Flush()
	err2 := s.f.Close()
	err3 := s.conn.Close()
	if err1 != nil {
		return err1
	}
	if err2 != nil {
		return err2
	}
	return err3
}
