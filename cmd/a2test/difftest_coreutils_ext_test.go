package main

// Host-side validation for tests/diff/coreutils-ext.json (N6 Unix utility
// coverage: rev, which, mktemp, tac, stat on maux-unix.po).
//
// This test pins everything checkable without MAME: strict schema parse,
// unique case names, ProDOS fixture names, sh-quotability of every guest
// argument, and a live run of each Linux reference command (dtLinux) with
// the exit codes the cases were designed around. The maux side runs under
// MAME via `a2test difftest`; KNOWN cases assert nothing about values here
// (their divergence is documented in the spec).

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestCoreutilsExtHostReference(t *testing.T) {
	// Package-dir relative: go test runs with CWD set to the package.
	raw, err := os.ReadFile(filepath.Join("..", "..", "tests", "diff", "coreutils-ext.json"))
	if err != nil {
		t.Fatal(err)
	}
	var spec dtSpec
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&spec); err != nil {
		t.Fatalf("strict schema parse: %v", err)
	}
	if spec.Suite != "coreutils-ext" {
		t.Fatalf("suite = %q", spec.Suite)
	}
	if spec.Image != "build/disks/maux-unix.po" {
		t.Fatalf("image = %q (all target BINs ship on maux-unix.po)", spec.Image)
	}
	if len(spec.Cases) < 25 || len(spec.Cases) > 35 {
		t.Fatalf("cases = %d, want 25-35", len(spec.Cases))
	}
	seen := map[string]bool{}
	// Designed reference exit codes (LC_ALL=C, verified against host tools).
	wantExit := map[string]int{
		"rev-stdin": 0, "rev-stdin-empty": 0, "rev-stdin-no-newline": 0,
		"rev-two-files": 0, "rev-missing": 1,
		"which-noargs": 1, "which-missing": 1, "which-two-missing": 1,
		"rev-utf8-points":     1,
		"mktemp-template-nox": 1, "mktemp-two-templates": 1, "mktemp-bad-flag": 1,
		"mktemp-success": 0, "mktemp-dir": 0, "mktemp-dryrun": 0,
		"tac-empty-file": 0, "tac-empty-stdin": 0, "tac-single-line": 0,
		"tac-two-files": 0, "tac-missing": 1,
		"stat-c-name": 0, "stat-c-size": 0, "stat-c-type": 0,
		"stat-c-two-files": 0, "stat-missing": 1, "stat-noargs": 1,
		"stat-c-ids": 0, "stat-c-blocks": 0,
	}
	for i, c := range spec.Cases {
		if c.Name == "" {
			t.Fatalf("case %d has no name", i)
		}
		if seen[c.Name] {
			t.Fatalf("duplicate case name %q", c.Name)
		}
		seen[c.Name] = true
		if len(c.Args) == 0 {
			t.Fatalf("case %q has no args", c.Name)
		}
		for _, a := range c.Args {
			if _, err := shWord(a); err != nil {
				t.Fatalf("case %q arg %q not sh-safe: %v", c.Name, a, err)
			}
		}
		for n := range c.Files {
			if !prodosName.MatchString(n) || strings.HasPrefix(strings.ToUpper(n), "ZZ") {
				t.Fatalf("case %q fixture %q is not a legal ProDOS name", c.Name, n)
			}
		}
		side, err := dtLinux(c, filepath.Join(t.TempDir(), "linux"))
		if err != nil {
			t.Fatalf("case %q reference failed to run: %v", c.Name, err)
		}
		t.Logf("%-22s exit=%d stdout=%q stderr=%q files=%d", c.Name, side.Status,
			trunc(side.Stdout, 80), trunc(side.Stderr, 80), len(side.Files))
		if want, ok := wantExit[c.Name]; ok && side.Status != want {
			t.Errorf("case %q reference exit=%d, want %d (stdout=%q stderr=%q)",
				c.Name, side.Status, want, side.Stdout, side.Stderr)
		}
	}
	// Every designed case must be covered by the exit-code table above.
	for name := range wantExit {
		if !seen[name] {
			t.Fatalf("exit-code table names unknown case %q", name)
		}
	}
	for _, c := range spec.Cases {
		if _, ok := wantExit[c.Name]; !ok {
			t.Fatalf("case %q missing from exit-code table", c.Name)
		}
	}
}

func trunc(s string, n int) string {
	if len(s) > n {
		return s[:n] + "..."
	}
	return s
}
