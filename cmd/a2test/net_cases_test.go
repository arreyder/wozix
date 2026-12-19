package main

import (
	"regexp"
	"strings"
	"testing"
)

func TestReplacementEchoRequiresPeerPayloadAndEOF(t *testing.T) {
	valid := scalePeer{Prefix: "52", ReceivedBytes: 1, EchoedBytes: 1, EOF: true}
	for _, tc := range []struct {
		name  string
		peers []scalePeer
		ok    bool
	}{
		{"match", []scalePeer{valid}, true},
		{"missing", nil, false},
		{"duplicate", []scalePeer{valid, valid}, false},
		{"wrong payload", []scalePeer{{Prefix: "58", ReceivedBytes: 1, EchoedBytes: 1, EOF: true}}, false},
		{"no EOF", []scalePeer{{Prefix: "52", ReceivedBytes: 1, EchoedBytes: 1}}, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			bad := checkReplacementEcho(tc.peers)
			if (len(bad) == 0) != tc.ok {
				t.Fatalf("expected valid=%v, got %v", tc.ok, bad)
			}
		})
	}
}

const (
	tcpCleanLog1 = "anc: tx 768 rx 768, 9761 ticks, 53 frames\nSSC: 2975 IRQs, 0 overruns, 0 drops\n"
	tcpCleanLog2 = "anc: tx 768 rx 768, 9292 ticks, 44 frames\nSSC: 2975 IRQs, 0 overruns, 0 drops\n"
)

func tcpLogs(one, two string) map[string]string {
	return map[string]string{"TMP/LOG1": one, "TMP/LOG2": two}
}

// Console text from two concurrent clients, copied from A2-374 (diag run and
// candidate run 2): both transfers were clean, yet the old contiguous screen
// match found fewer than two "0 overruns, 0 drops" summaries.
var tcpInterleavedScreens = []string{
	"$ anc: tx 768 rx 768, 9761 ticks, 53 frames\nSSC: 2975 IRQs, 0 overruns, anc: tx 768 rx 0 drops\n\nSSC: 2975 IRQs, 0 overruns, 0 drops\n",
	"$ anc: tx 768 rx 768, 9324 ticks, 45 frames\nSSC: 3061 IRQs, anc: tx 768 rx 768, 9963 ticks, 56 frames\n0 overruns, 0 droSSC: 3062 IRQs, 0 overruns, 0 drops\n",
}

func TestTCPInterleavedConsoleIsNotTheEvidence(t *testing.T) {
	legacy := regexp.MustCompile(`SSC: \d+ IRQs, 0 overruns, 0 drops`)
	for i, screen := range tcpInterleavedScreens {
		if n := len(legacy.FindAllString(screen, -1)); n == 2 {
			t.Fatalf("screen %d: legacy match unexpectedly found both summaries; sample no longer shows the bug", i)
		}
	}
	// The same two clients, each reading its own log, are clean.
	if bad := checkTCPClientLogs(tcpLogs(tcpCleanLog1, tcpCleanLog2)); len(bad) != 0 {
		t.Fatalf("clean per-client logs rejected: %v", bad)
	}
}

func TestTCPClientLogsFailClosed(t *testing.T) {
	for _, tc := range []struct {
		name   string
		logs   map[string]string
		reason string
	}{
		{"real overruns", tcpLogs(tcpCleanLog1, "anc: tx 768 rx 768, 9292 ticks, 44 frames\nSSC: 2975 IRQs, 3 overruns, 0 drops\n"), "3 overruns"},
		{"real drops", tcpLogs("anc: tx 768 rx 768, 9761 ticks, 53 frames\nSSC: 2975 IRQs, 0 overruns, 2 drops\n", tcpCleanLog2), "2 drops"},
		{"both nonzero", tcpLogs("anc: tx 1 rx 1, 1 ticks, 1 frames\nSSC: 1 IRQs, 1 overruns, 1 drops\n", tcpCleanLog2), "1 overruns, 1 drops"},
		{"client timed out", tcpLogs("anc: Connection timed out (status 138)\nanc: tx 0 rx 0, 1801 ticks, 5 frames\nSSC: 404 IRQs, 0 overruns, 0 drops\n", tcpCleanLog2), "client failed"},
		{"missing log", map[string]string{"TMP/LOG1": tcpCleanLog1}, "TMP/LOG2 was not written"},
		{"empty log", tcpLogs(tcpCleanLog1, ""), "found 0"},
		{"garbled fragment", tcpLogs(tcpCleanLog1, "anc: tx 768 rx 768, 9292 ticks, 44 frames\nSSC: 3061 IRQs, 0 overruns, 0 dro"), "SSC counter line"},
		{"interleaved text in a log", tcpLogs(tcpCleanLog1, "SSC: 3061 IRQs, anc: tx 768 rx 768, 9963 ticks, 56 frames\n0 overruns, 0 drops\n"), "SSC counter line"},
		{"duplicate summary", tcpLogs(tcpCleanLog1+tcpCleanLog1, tcpCleanLog2), "exactly one"},
		{"no transfer summary", tcpLogs("SSC: 2975 IRQs, 0 overruns, 0 drops\n", tcpCleanLog2), "transfer summary"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			bad := checkTCPClientLogs(tc.logs)
			if len(bad) == 0 {
				t.Fatal("expected a failure, got none")
			}
			if !strings.Contains(strings.Join(bad, "; "), tc.reason) {
				t.Fatalf("failure %v does not mention %q", bad, tc.reason)
			}
		})
	}
}

func TestTCPClientLogsDecodeMauxText(t *testing.T) {
	// The files hold SDK text: bit 7 set, $8D line ends.
	enc := func(s string) []byte {
		b := make([]byte, len(s))
		for i := range s {
			c := s[i]
			if c == '\n' {
				c = '\r'
			}
			b[i] = c | 0x80
		}
		return b
	}
	one, _ := mauxText(enc(tcpCleanLog1))
	two, _ := mauxText(enc(tcpCleanLog2))
	if bad := checkTCPClientLogs(tcpLogs(one, two)); len(bad) != 0 {
		t.Fatalf("decoded SDK text rejected: %v", bad)
	}
	bad, _ := mauxText(enc("anc: tx 768 rx 768, 9292 ticks, 44 frames\nSSC: 9 IRQs, 0 overruns, 5 drops\n"))
	if len(checkTCPClientLogs(tcpLogs(one, bad))) == 0 {
		t.Fatal("decoded text with 5 drops was accepted")
	}
}

func TestTCPCaseSendsEachClientsStderrToItsOwnLog(t *testing.T) {
	for _, c := range emuCases {
		if c.Name != "maux-tcp" {
			continue
		}
		for _, want := range []string{"/tmp/log1 2>&1 &", "/tmp/log2 2>&1 &"} {
			if !strings.Contains(c.Keys, want) {
				t.Fatalf("maux-tcp keys lack %q: stderr would interleave on the console", want)
			}
		}
		return
	}
	t.Fatal("maux-tcp case not found")
}
