package main

import "testing"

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
