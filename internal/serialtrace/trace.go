// Package serialtrace copies the physical transport to a local recording.
// Viewers follow the recording independently of serial reads and writes.
package serialtrace

import (
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

type Event struct {
	At        time.Time         `json:"at"`
	PID       int               `json:"pid"`
	Kind      string            `json:"kind"`
	Mode      string            `json:"mode,omitempty"`
	Direction string            `json:"direction,omitempty"`
	Raw       []byte            `json:"raw,omitempty"`
	Operation string            `json:"operation,omitempty"`
	Text      string            `json:"text,omitempty"`
	Result    string            `json:"result,omitempty"`
	Address   string            `json:"address,omitempty"`
	N         int               `json:"n,omitempty"`
	Total     int               `json:"total,omitempty"`
	Duration  time.Duration     `json:"duration_ns,omitempty"`
	Counters  map[string]uint64 `json:"counters,omitempty"`
}

type Trace struct {
	queue   chan Event
	done    chan struct{}
	mu      sync.RWMutex
	closed  bool
	dropped atomic.Int64
	err     error
}

// OpenEnv records when A2_TRACE names a file. The physical tool remains the
// only process using the port. Disabled tracing returns a nil Trace.
func OpenEnv() (*Trace, error) { return Open(os.Getenv("A2_TRACE")) }

func Open(path string) (*Trace, error) {
	if path == "" {
		return nil, nil
	}
	if err := os.MkdirAll(filepath.Dir(path), 0o700); err != nil {
		return nil, err
	}
	f, err := os.OpenFile(path, os.O_CREATE|os.O_WRONLY|os.O_APPEND|syscall.O_NONBLOCK, 0o600)
	if err != nil {
		return nil, err
	}
	info, err := f.Stat()
	if err != nil {
		f.Close()
		return nil, err
	}
	if !info.Mode().IsRegular() {
		f.Close()
		return nil, errors.New("serial recording needs a regular file")
	}
	t := &Trace{queue: make(chan Event, 4096), done: make(chan struct{})}
	go t.record(f)
	return t, nil
}

func (t *Trace) record(f *os.File) {
	defer close(t.done)
	defer f.Close()
	write := json.NewEncoder(f).Encode // one append per event, with no user-space buffering
	reportDrops := func() {
		if n := t.dropped.Swap(0); n != 0 && t.err == nil {
			t.err = write(Event{At: time.Now(), PID: os.Getpid(), Kind: "dropped", N: int(n)})
		}
	}
	for e := range t.queue {
		if t.err == nil {
			t.err = write(e)
		}
		reportDrops()
	}
	reportDrops()
}

func (t *Trace) Emit(e Event) {
	if t == nil {
		return
	}
	e.At = time.Now()
	e.PID = os.Getpid()
	t.mu.RLock()
	defer t.mu.RUnlock()
	if t.closed {
		return
	}
	select {
	case t.queue <- e:
	default:
		t.dropped.Add(1)
	}
}

func (t *Trace) Close() error {
	if t == nil {
		return nil
	}
	t.mu.Lock()
	if !t.closed {
		t.closed = true
		close(t.queue)
	}
	t.mu.Unlock()
	<-t.done
	return t.err
}

type link struct {
	io.ReadWriter
	trace *Trace
	mode  string
}

func (t *Trace) Wrap(rw io.ReadWriter, mode string) io.ReadWriter {
	if t == nil {
		return rw
	}
	return link{ReadWriter: rw, trace: t, mode: mode}
}

func (l link) Read(p []byte) (int, error) {
	n, err := l.ReadWriter.Read(p)
	l.copy("rx", p[:n], 0)
	return n, err
}

func (l link) Write(p []byte) (int, error) {
	start := time.Now()
	n, err := l.ReadWriter.Write(p)
	l.copy("tx", p[:n], time.Since(start))
	return n, err
}

func (l link) copy(direction string, data []byte, duration time.Duration) {
	if len(data) != 0 {
		l.trace.Emit(Event{Kind: "wire", Mode: l.mode, Direction: direction, Duration: duration, Raw: append([]byte(nil), data...)})
	}
}
