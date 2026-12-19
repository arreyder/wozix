package netgw

import (
	"strings"
	"testing"
)

// A2-650: CmdResolve answers with the resolved addresses, NUL-separated, and
// fails closed on a malformed or unresolvable name. localhost resolves from
// the hosts file, so this needs no network.
func TestResolve(t *testing.T) {
	g := &Gateway{}

	out := g.resolve([]byte("localhost"))
	if len(out) == 0 || out[0] != StSuccess {
		t.Fatalf("resolve(localhost) = %v, want StSuccess first", out)
	}
	if !strings.Contains(string(out[1:]), "127.0.0.1") && !strings.Contains(string(out[1:]), "::1") {
		t.Fatalf("resolve(localhost) carried no loopback address: %q", out[1:])
	}

	if got := g.resolve(nil); len(got) != 1 || got[0] != StInvalidCommand {
		t.Fatalf("resolve(empty) = %v, want StInvalidCommand", got)
	}
	bad := strings.Repeat("a", 256)
	if got := g.resolve([]byte(bad)); len(got) != 1 || got[0] != StInvalidCommand {
		t.Fatalf("resolve(256 bytes) = %v, want StInvalidCommand", got)
	}
	if got := g.resolve([]byte("this name cannot exist .invalid")); len(got) != 1 || got[0] != StServerGeneral {
		t.Fatalf("resolve(bad) = %v, want StServerGeneral", got)
	}
}
