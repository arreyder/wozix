package main

import (
	"fmt"
	"net"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// Test-fixture-only metadata trace: no request/response payload is recorded.
// Entries are bounded and serialized; all times share a monotonic origin.
type fileStdioTrace struct {
	mu    sync.Mutex
	start time.Time
	path  string
	count int
}

func newFileStdioTrace(path string) (*fileStdioTrace, error) {
	if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		return nil, err
	}
	if err := os.WriteFile(path, nil, 0600); err != nil {
		return nil, err
	}
	return &fileStdioTrace{start: time.Now(), path: path}, nil
}
func (t *fileStdioTrace) event(format string, args ...any) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.count >= 10000 {
		return
	}
	t.count++
	f, err := os.OpenFile(t.path, os.O_WRONLY|os.O_APPEND, 0600)
	if err != nil {
		return
	}
	defer f.Close()
	fmt.Fprintf(f, "%.6f %s\n", time.Since(t.start).Seconds(), fmt.Sprintf(format, args...))
}

type fileStdioListener struct {
	net.Listener
	trace *fileStdioTrace
}

func (l fileStdioListener) Accept() (net.Conn, error) {
	c, err := l.Listener.Accept()
	if err != nil {
		l.trace.event("service_accept_error %v", err)
		return nil, err
	}
	l.trace.event("service_accept remote=%s", c.RemoteAddr())
	return &fileStdioConn{Conn: c, trace: l.trace}, nil
}

type fileStdioConn struct {
	net.Conn
	trace *fileStdioTrace
}

func (c *fileStdioConn) Read(p []byte) (int, error) {
	n, e := c.Conn.Read(p)
	c.trace.event("service_read bytes=%d err=%v", n, e)
	return n, e
}
func (c *fileStdioConn) Write(p []byte) (int, error) {
	n, e := c.Conn.Write(p)
	c.trace.event("service_write bytes=%d err=%v", n, e)
	return n, e
}
func (c *fileStdioConn) Close() error {
	e := c.Conn.Close()
	c.trace.event("service_close err=%v", e)
	return e
}
