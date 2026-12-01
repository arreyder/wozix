package serialtrace

import (
	"bytes"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestRecordingCopiesWireAndFlushes(t *testing.T) {
	path := filepath.Join(t.TempDir(), "trace.jsonl")
	trace, err := Open(path)
	if err != nil {
		t.Fatal(err)
	}
	buf := new(bytes.Buffer)
	link := trace.Wrap(buf, "basic")
	data := []byte{0x8d, 0x8a, 0xdd}
	if _, err = link.Write(data); err != nil {
		t.Fatal(err)
	}
	data[0] = 0
	replay := make([]byte, 3)
	if _, err = io.ReadFull(link, replay); err != nil {
		t.Fatal(err)
	}
	replay[0] = 0
	trace.Emit(Event{Kind: "apple", Text: "]"})
	if err = trace.Close(); err != nil {
		t.Fatal(err)
	}
	f, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	r := json.NewDecoder(f)
	for _, want := range []string{"tx", "rx", ""} {
		var e Event
		if err = r.Decode(&e); err != nil {
			t.Fatal(err)
		}
		if e.Direction != want || e.At.IsZero() || (want != "" && !bytes.Equal(e.Raw, []byte{0x8d, 0x8a, 0xdd})) {
			t.Fatalf("event %+v for %q", e, want)
		}
	}
}

func TestRecorderEnqueueDoesNotWaitForConsumer(t *testing.T) {
	trace := &Trace{queue: make(chan Event, 1)}
	for range 100 {
		trace.Emit(Event{Kind: "wire"})
	}
	if n := trace.dropped.Load(); n != 99 {
		t.Fatalf("dropped %d events", n)
	}
}

func TestPrometheusScrape(t *testing.T) {
	m := NewMetrics()
	m.Observe(Event{Kind: "wire", Direction: "rx", Raw: []byte{1, 2}})
	m.Observe(Event{Kind: "reply", Operation: "Read memory", N: 7, Result: "ok", Duration: 15 * time.Millisecond})
	m.Observe(Event{Kind: "target_counters", Counters: map[string]uint64{"uart_overruns": 3}})
	m.Observe(Event{Kind: "target_counters", Counters: map[string]uint64{"ip_checksum_failures": 2}})
	m.Observe(Event{Kind: "network", Result: "IPv4 checksum"})
	m.Observe(Event{Kind: "network", Result: "reply"})
	m.Observe(Event{Kind: "retry"})
	w := httptest.NewRecorder()
	m.ServeHTTP(w, httptest.NewRequest(http.MethodGet, "/metrics", nil))
	for _, want := range []string{
		`apple2_serial_wire_bytes_total{direction="rx"} 2`,
		`apple2_serial_payload_bytes_total{direction="rx"} 7`,
		`apple2_serial_operation_seconds_bucket{operation="Read memory",le="0.025"} 1`,
		`apple2_monitor_snapshot{counter="uart_overruns"} 3`,
		`apple2_monitor_snapshot{counter="ip_checksum_failures"} 2`,
		`apple2_native_ipv4_packets_total{result="IPv4 checksum"} 1`,
		`apple2_native_ipv4_packets_total{result="reply"} 1`,
		`apple2_serial_retries_total 1`,
	} {
		if !strings.Contains(w.Body.String(), want) {
			t.Fatalf("missing %q in %s", want, w.Body.String())
		}
	}
}
