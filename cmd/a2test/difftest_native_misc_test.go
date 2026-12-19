package main

// Host-side validation for tests/diff/native-misc.json: N6 batch 3 coverage for
// 11 native maux commands not otherwise exercised by the existing suites or
// A2-487's native-extra.json (cp, mv, rmdir, dd, env, pr, patch, realpath,
// unexpand, timeout, xargs) on maux-unix.po.
//
// Strict schema parse, unique case names, ProDOS fixture names, sh-quotability,
// reference-binary resolution, and a live two-run host-oracle execution
// (dtLinux) so a missing host binary, bad fixture or non-deterministic status
// fails here on HOST with 0 MAME. The guest side runs under MAME via
// `a2test difftest`.

import (
	"bytes"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

func TestNativeMiscHostReference(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "..", "tests", "diff", "native-misc.json"))
	if err != nil {
		t.Fatal(err)
	}
	var spec dtSpec
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&spec); err != nil {
		t.Fatalf("strict schema parse: %v", err)
	}
	if spec.Suite != "native-misc" {
		t.Fatalf("suite = %q", spec.Suite)
	}
	if spec.Image != "build/disks/maux-unix.po" {
		t.Fatalf("image = %q (native commands ship on maux-unix.po)", spec.Image)
	}
	if len(spec.Cases) < 20 || len(spec.Cases) > 30 {
		t.Fatalf("cases = %d, want 20-30", len(spec.Cases))
	}
	seen := map[string]bool{}
	cmds := map[string]bool{}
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
		// The reference binary must exist (dtLinux prepends reference_prefix if
		// ref_args is nil; every case here declares ref_args explicitly).
		ref := c.RefArgs
		if ref == nil {
			ref = c.Args
		}
		if _, err := exec.LookPath(ref[0]); err != nil {
			t.Fatalf("case %q reference binary %q not found: %v", c.Name, ref[0], err)
		}
		side, err := dtLinux(c, filepath.Join(t.TempDir(), "linux"))
		if err != nil {
			t.Fatalf("case %q reference failed to run: %v", c.Name, err)
		}
		side2, err := dtLinux(c, filepath.Join(t.TempDir(), "linux2"))
		if err != nil {
			t.Fatalf("case %q second reference run: %v", c.Name, err)
		}
		// Status and the stderr presence class must be stable. The exact stderr
		// text may vary (dd appends a wall-clock time) and stdout may embed the
		// run directory (realpath), so neither is compared byte-for-byte here.
		if side2.Status != side.Status || (side2.Stderr == "") != (side.Stderr == "") {
			t.Errorf("case %q reference is not deterministic: exit %d->%d stderr present %v->%v",
				c.Name, side.Status, side2.Status, side.Stderr != "", side2.Stderr != "")
		}
		t.Logf("%-18s exit=%d stdout=%q stderr=%q files=%d", c.Name, side.Status,
			truncNM(side.Stdout, 60), truncNM(side.Stderr, 60), len(side.Files))
		cmds[c.Args[0]] = true
	}
	if len(cmds) < 10 {
		t.Fatalf("only %d distinct commands covered, want >= 10", len(cmds))
	}
}

// truncNM shortens log lines (named distinctly from the other suites' helpers
// so independently-authored difftest tests keep merging cleanly).
func truncNM(s string, n int) string {
	if len(s) > n {
		return s[:n] + "..."
	}
	return s
}
