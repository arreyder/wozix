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
