package netgw

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"apple2-lab/internal/syslogd"
)

func udpPayload(t *testing.T, addr, msg string) []byte {
	t.Helper()
	var b []byte
	b = append(b, addr...)
	b = append(b, 0)
	b = append(b, msg...)
	return b
}

func TestSendUDPRejectsMalformed(t *testing.T) {
	g := newGW(t, Config{Policy: Policy{Allow: []Rule{{CIDR: "127.0.0.1/32"}}}})
	for _, tc := range []struct {
		name string
		p    []byte
	}{
		{"empty", nil},
		{"no NUL separator", []byte("127.0.0.1:9999")},
		{"leading NUL (empty addr)", []byte{0, 'h', 'i'}},
		{"trailing NUL (empty datagram)", []byte("127.0.0.1:9999\x00")},
		{"empty host", []byte(":9999\x00hi")},
		{"non-numeric port", []byte("127.0.0.1:abc\x00hi")},
		{"zero port", []byte("127.0.0.1:0\x00hi")},
		{"port out of range", []byte("127.0.0.1:65536\x00hi")},
		{"missing port", []byte("127.0.0.1\x00hi")},
	} {
		rep := g.exec(&Frame{Cmd: CmdSendU, Payload: tc.p})
		if len(rep.Payload) != 1 || rep.Payload[0] != StInvalidDevspec {
			t.Fatalf("%s: got %+v, want [StInvalidDevspec]", tc.name, rep.Payload)
		}
	}
}

func TestSendUDPPolicyDenied(t *testing.T) {
	// Only loopback is allowed; 10/8 must be refused without dialing.
	g := newGW(t, Config{Policy: Policy{Allow: []Rule{{CIDR: "127.0.0.1/32"}}}})
	rep := g.exec(&Frame{Cmd: CmdSendU, Payload: udpPayload(t, "203.0.113.1:9999", "hi")})
	if len(rep.Payload) != 1 || rep.Payload[0] != StAccessDenied {
		t.Fatalf("got %+v, want [StAccessDenied]", rep.Payload)
	}
}

func TestSendUDPOversizedFrameRejected(t *testing.T) {
	// A guest frame whose body exceeds HdrLen+MaxPayload+2 never reaches
	// exec: the decoder resynchronizes instead.
	f := Frame{Svc: SvcNet, Pid: 1, Seq: 1, Cmd: CmdSendU, Conn: 0, Payload: make([]byte, MaxPayload+10)}
	wire := Encode(f)
	d := Decoder{}
	var gotErr bool
	for _, b := range wire {
		if _, err := d.Feed(b); err != nil {
			gotErr = true
			break
		}
	}
	if !gotErr {
		t.Fatal("oversized frame decoded without error")
	}
}

// TestSendUDPToSyslogLoopback wires the gateway straight into a live
// syslogd server (brief: guest-framed "<13>apple2e boot: maux up") through
// the real Handle path: HELLO first (session + epoch), then the 'U' frame.
func TestSendUDPToSyslogLoopback(t *testing.T) {
	dir := t.TempDir()
	out := filepath.Join(dir, "syslog.jsonl")
	sys, err := syslogd.New("127.0.0.1:0", out, false, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer sys.Close()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	runErr := make(chan error, 1)
	go func() { runErr <- sys.Run(ctx) }()
	g := newGW(t, Config{Policy: Policy{Allow: []Rule{{CIDR: "127.0.0.1/32"}}}})
	c := &client{t: t, g: g, pid: 7}
	c.hello()
	rep := c.do(CmdSendU, 0, udpPayload(t, sys.Addr().String(), "<13>apple2e boot: maux up")...)
	if len(rep.Payload) != 1 || rep.Payload[0] != StSuccess {
		t.Fatalf("got %+v, want [StSuccess]", rep.Payload)
	}
	// The server buffers output (64 KiB bufio): poll the counters for
	// delivery, then cancel — Run's deferred Close flushes — then read.
	deadline := time.Now().Add(5 * time.Second)
	for {
		if sys.Stats().Logged == 1 {
			break
		}
		if time.Now().After(deadline) {
			t.Fatalf("timed out waiting for syslogd delivery (stats %+v)", sys.Stats())
		}
		time.Sleep(20 * time.Millisecond)
	}
	cancel()
	if err := <-runErr; err != nil {
		t.Fatalf("syslogd Run: %v", err)
	}
	raw, err := os.ReadFile(out)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(raw), `"msg":"maux up"`) {
		t.Fatalf("no maux up line in %q", raw)
	}
	var m struct {
		Host string `json:"host"`
		Tag  string `json:"tag"`
		Msg  string `json:"msg"`
	}
	line := strings.TrimSpace(string(raw))
	if err := json.Unmarshal([]byte(line), &m); err != nil {
		t.Fatalf("not JSON: %v", err)
	}
	if m.Host != "apple2e" || m.Tag != "boot" || m.Msg != "maux up" {
		t.Fatalf("decoded = %+v", m)
	}
}
// NOTE: there is deliberately no "unreachable destination" test. UDP dial
// and write succeed even when nobody listens (ICMP errors arrive
// asynchronously, if at all), so a synchronous unreachability verdict is
// impossible by protocol design; the malformed/denied cases above cover
// every synchronous failure the gateway can report.
