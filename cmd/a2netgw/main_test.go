package main

import (
	"testing"
	"time"
)

// A2-667: the -allow-ping flag must default to refusing ping probes and flip
// exactly the gateway's AllowPing gate when given.
func TestParseOptionsDefaults(t *testing.T) {
	o, err := parseOptions(nil)
	if err != nil {
		t.Fatalf("no args must parse: %v", err)
	}
	if o.allowPing {
		t.Fatal("allow-ping defaults to false (ping probes refused)")
	}
	if o.addr != "127.0.0.1:6502" {
		t.Fatalf("default listen = %q", o.addr)
	}
	if o.idle != 120*time.Second {
		t.Fatalf("default idle = %v", o.idle)
	}
	if o.maxCredit != 8 {
		t.Fatalf("default max-credit = %d, want 8 (A2-1047 pipelined default)", o.maxCredit)
	}
	if o.stdio || o.verbose || o.device != "" || o.cfgPath != "" || o.caPath != "" {
		t.Fatal("unrelated options must stay at zero values")
	}
	if len(o.allow) != 0 {
		t.Fatal("no -allow means no rules")
	}
}

func TestParseOptionsAllowPing(t *testing.T) {
	o, err := parseOptions([]string{"-allow-ping"})
	if err != nil {
		t.Fatalf("-allow-ping must parse: %v", err)
	}
	if !o.allowPing {
		t.Fatal("-allow-ping must set allowPing")
	}
}

func TestParseOptionsConflicts(t *testing.T) {
	if _, err := parseOptions([]string{"-stdio", "-serial", "/dev/ttyUSB0"}); err == nil {
		t.Fatal("-stdio with -serial must be rejected")
	}
	if _, err := parseOptions([]string{"-bogus-flag"}); err == nil {
		t.Fatal("unknown flags must be rejected")
	}
}

func TestParseOptionsCarriesOthers(t *testing.T) {
	o, err := parseOptions([]string{"-allow-ping", "-listen", "203.0.113.1:9999", "-allow", "example.com:443", "-v"})
	if err != nil {
		t.Fatalf("combined flags must parse: %v", err)
	}
	if !o.allowPing || o.addr != "203.0.113.1:9999" || !o.verbose {
		t.Fatalf("flags lost in translation: %+v", o)
	}
	if len(o.allow) != 1 || o.allow[0].Host != "example.com" || len(o.allow[0].Ports) != 1 || o.allow[0].Ports[0] != 443 {
		t.Fatalf("allow rules lost in translation: %+v", o.allow)
	}
}

// TestParseOptionsIPv6CIDR: the play-maux --netgw line passes a bare IPv6
// CIDR; its ':' must be read as part of the prefix, not as a port list.
func TestParseOptionsIPv6CIDR(t *testing.T) {
	o, err := parseOptions([]string{"-allow-ping", "-allow", "0.0.0.0/0", "-allow", "::/0"})
	if err != nil {
		t.Fatalf("IPv6 CIDR allow must parse: %v", err)
	}
	if len(o.allow) != 2 {
		t.Fatalf("want 2 rules, got %+v", o.allow)
	}
	if o.allow[0].CIDR != "0.0.0.0/0" || o.allow[1].CIDR != "::/0" {
		t.Fatalf("CIDRs lost: %+v", o.allow)
	}
	for _, r := range o.allow {
		if len(r.Ports) != 0 {
			t.Fatalf("CIDR %q gained ports %v", r.CIDR, r.Ports)
		}
	}
}

// TestParseOptionsCIDRPortsStillWork: a CIDR with an explicit port list keeps
// the old host:ports split.
func TestParseOptionsCIDRPortsStillWork(t *testing.T) {
	o, err := parseOptions([]string{"-allow", "192.0.2.0/24:22,80"})
	if err != nil {
		t.Fatalf("CIDR:ports must parse: %v", err)
	}
	if len(o.allow) != 1 || o.allow[0].CIDR != "192.0.2.0/24" ||
		len(o.allow[0].Ports) != 2 || o.allow[0].Ports[0] != 22 || o.allow[0].Ports[1] != 80 {
		t.Fatalf("CIDR:ports lost: %+v", o.allow)
	}
}

func TestMaxCreditOptions(t *testing.T) {
	for _, tc := range []struct {
		input string
		ok    bool
		want  int
	}{
		{"0", false, 0}, {"1", true, 1}, {"2", true, 2}, {"8", true, 8}, {"9", false, 0}, {"-1", false, 0},
	} {
		o, err := parseOptions([]string{"-max-credit", tc.input})
		if (err == nil) != tc.ok || (tc.ok && o.maxCredit != tc.want) {
			t.Fatalf("%s: %+v %v", tc.input, o, err)
		}
	}
}
