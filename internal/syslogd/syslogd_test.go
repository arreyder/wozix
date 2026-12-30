package syslogd

import (
	"bufio"
	"context"
	"encoding/json"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestParseFull(t *testing.T) {
	m, err := Parse([]byte("<34>Oct 11 22:14:15 myhost mytag[12]: hello"), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	if m.Facility != 4 || m.Severity != 2 {
		t.Fatalf("facility/severity = %d/%d, want 4/2", m.Facility, m.Severity)
	}
	if m.Hostname != "myhost" || m.Tag != "mytag" || m.Msg != "hello" {
		t.Fatalf("parsed = %+v", m)
	}
}

func TestParseNoTimestamp(t *testing.T) {
	// An Apple IIe without an RTC omits the timestamp entirely.
	m, err := Parse([]byte("<13>apple2 logger: hi"), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	if m.Facility != 1 || m.Severity != 5 {
		t.Fatalf("facility/severity = %d/%d, want 1/5", m.Facility, m.Severity)
	}
	if m.Hostname != "apple2" || m.Tag != "logger" || m.Msg != "hi" {
		t.Fatalf("parsed = %+v", m)
	}
	if time.Since(m.Time) > time.Minute {
		t.Fatalf("receipt time not stamped: %v", m.Time)
	}
}

func TestParseSpacePaddedDay(t *testing.T) {
	// Single-digit day is space-padded ("Oct  1", 15-byte stamp): the
	// token splitter used to misread the doubled space (A2-510).
	m, err := Parse([]byte("<34>Oct  1 22:14:15 myhost mytag: hello"), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	if m.Hostname != "myhost" || m.Tag != "mytag" || m.Msg != "hello" {
		t.Fatalf("parsed = %+v", m)
	}
	if m.Facility != 4 || m.Severity != 2 {
		t.Fatalf("facility/severity = %d/%d, want 4/2", m.Facility, m.Severity)
	}
}

func TestParseNoHostname(t *testing.T) {
	m, err := Parse([]byte("<13>tag: bare"), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	if m.Hostname != "-" || m.Tag != "tag" || m.Msg != "bare" {
		t.Fatalf("parsed = %+v", m)
	}
}

func TestParseNoTag(t *testing.T) {
	m, err := Parse([]byte("<13>myhost just a message"), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	if m.Hostname != "myhost" || m.Tag != "" || m.Msg != "just a message" {
		t.Fatalf("parsed = %+v", m)
	}
}

func TestParseTimestampOnly(t *testing.T) {
	m, err := Parse([]byte("<13>Oct 11 22:14:15"), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	if m.Msg != "" || m.Hostname != "-" {
		t.Fatalf("parsed = %+v", m)
	}
}

func TestParseBad(t *testing.T) {
	for _, s := range []string{
		"no priority here",
		"<999>oct 11 x: over range",
		"<1x>bad: non-numeric",
		"<>empty: no digits",
		"<13",
	} {
		if _, err := Parse([]byte(s), time.Now()); err == nil {
			t.Fatalf("expected error for %q", s)
		}
	}
}

func TestSanitize(t *testing.T) {
	m, err := Parse([]byte("<13>h\tA\x01b\x7fc"), time.Now())
	if err != nil {
		t.Fatal(err)
	}
	if strings.ContainsAny(m.Msg, "\x01\x7f") {
		t.Fatalf("control chars survived: %q", m.Msg)
	}
	if !strings.Contains(m.Msg, "\t") {
		t.Fatalf("tab should be preserved: %q", m.Msg)
	}
	// Sanitized output must be valid JSON string content.
	if _, err := json.Marshal(m.Msg); err != nil {
		t.Fatal(err)
	}
}

func TestHuman(t *testing.T) {
	m, err := Parse([]byte("<13>apple2 logger: hi"), time.Date(2026, 12, 8, 3, 4, 5, 0, time.UTC))
	if err != nil {
		t.Fatal(err)
	}
	if got, want := m.Human(), "2026-12-08T03:04:05Z apple2 logger: hi"; got != want {
		t.Fatalf("human = %q, want %q", got, want)
	}
}

// TestLoopbackEndToEnd starts a server on an ephemeral port, sends valid,
// malformed and oversized datagrams, and checks the file, the mirror, the
// JSONL encoding, and the counters.
func TestLoopbackEndToEnd(t *testing.T) {
	dir := t.TempDir()
	out := filepath.Join(dir, "syslog.jsonl")
	var mirror strings.Builder
	srv, err := New("127.0.0.1:0", out, true, &mirror)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- srv.Run(ctx) }()

	conn, err := net.Dial("udp", srv.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	send := func(b []byte) {
		t.Helper()
		if _, err := conn.Write(b); err != nil {
			t.Fatal(err)
		}
	}
	send([]byte("<13>apple2 logger: one"))
	send([]byte("garbage without priority"))
	big := make([]byte, MaxDatagram+100)
	for i := range big {
		big[i] = 'x'
	}
	big[0], big[1], big[2] = '<', '1', '3'
	big[3] = '>'
	send(big)
	send([]byte("<13>apple2 logger: two"))

	deadline := time.Now().Add(5 * time.Second)
	for {
		if st := srv.Stats(); st.Logged == 2 && st.Malformed == 1 && st.Dropped == 1 {
			break
		}
		if time.Now().After(deadline) {
			t.Fatalf("timed out waiting for delivery: %+v", srv.Stats())
		}
		time.Sleep(10 * time.Millisecond)
	}
	cancel()
	if err := <-done; err != nil {
		t.Fatal(err)
	}

	raw, err := os.ReadFile(out)
	if err != nil {
		t.Fatal(err)
	}
	lines := strings.Split(strings.TrimSpace(string(raw)), "\n")
	// 2 messages x (JSONL + human) = 4 lines.
	if len(lines) != 4 {
		t.Fatalf("got %d lines:\n%s", len(lines), raw)
	}
	var m Message
	if err := json.Unmarshal([]byte(lines[0]), &m); err != nil {
		t.Fatalf("line 1 is not JSON: %v", err)
	}
	if m.Hostname != "apple2" || m.Tag != "logger" || m.Msg != "one" {
		t.Fatalf("decoded = %+v", m)
	}
	if !strings.Contains(lines[1], "apple2 logger: one") {
		t.Fatalf("human line = %q", lines[1])
	}
	if got := mirror.String(); !strings.Contains(got, "apple2 logger: two") {
		t.Fatalf("mirror = %q", got)
	}
	st := srv.Stats()
	if st.Received != 4 {
		t.Fatalf("received = %d, want 4", st.Received)
	}
}

// TestShutdownFlushes proves a message received just before SIGINT-style
// cancel still reaches the file.
func TestShutdownFlushes(t *testing.T) {
	dir := t.TempDir()
	out := filepath.Join(dir, "syslog.jsonl")
	srv, err := New("127.0.0.1:0", out, false, nil)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- srv.Run(ctx) }()

	conn, err := net.Dial("udp", srv.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	if _, err := conn.Write([]byte("<13>h t: last")); err != nil {
		t.Fatal(err)
	}
	deadline := time.Now().Add(5 * time.Second)
	for srv.Stats().Logged != 1 {
		if time.Now().After(deadline) {
			t.Fatal("message never logged")
		}
		time.Sleep(10 * time.Millisecond)
	}
	cancel()
	if err := <-done; err != nil {
		t.Fatal(err)
	}
	raw, err := os.ReadFile(out)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(raw), `"msg":"last"`) {
		t.Fatalf("flushed file = %q", raw)
	}
	// Double close is safe (Run already closed).
	if err := srv.Close(); err != nil {
		t.Fatal(err)
	}
}

func TestOversizeBound(t *testing.T) {
	if MaxDatagram != 1024 {
		t.Fatalf("MaxDatagram = %d, want 1024", MaxDatagram)
	}
}

// TestOutputIsAppendOnly guards the open flags: the collector must never
// truncate an existing log.
func TestOutputIsAppendOnly(t *testing.T) {
	dir := t.TempDir()
	out := filepath.Join(dir, "syslog.jsonl")
	if err := os.WriteFile(out, []byte("{\"ts\":\"seed\"}\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	srv, err := New("127.0.0.1:0", out, false, nil)
	if err != nil {
		t.Fatal(err)
	}
	srv.handle([]byte("<13>h t: x"))
	if err := srv.Close(); err != nil {
		t.Fatal(err)
	}
	raw, err := os.ReadFile(out)
	if err != nil {
		t.Fatal(err)
	}
	sc := bufio.NewScanner(strings.NewReader(string(raw)))
	n := 0
	for sc.Scan() {
		n++
	}
	if n != 2 || !strings.HasPrefix(string(raw), "{\"ts\":\"seed\"}") {
		t.Fatalf("seed line lost or overwritten:\n%s", raw)
	}
}
