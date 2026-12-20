package main

// Host-side validation for tests/diff/native-extra.json: N6 coverage for 19
// native maux commands not otherwise exercised by the existing suites (echo,
// pwd, sleep, cmp, diff, find, strings, split, csplit, pathchk, sum, tee,
// uname, mkdir, rm, chmod, touch, ls, du) on maux-unix.po.
// A2-2306 adds bounded ls option cases (-a -l -al -1 -d -R) and directory
// du -s/-a cases and enforces that every requested flag stays in the suite.
//
// Strict schema parse, unique case names, ProDOS fixture names, sh-quotability,
// and a live run of every case's Linux/GNU reference (dtLinux) twice, so a
// missing host binary, bad fixture or non-deterministic reference fails here on
// HOST with 0 MAME. The guest side runs under MAME via `a2test difftest`.

import (
	"bytes"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

func TestNativeExtraHostReference(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "..", "tests", "diff", "native-extra.json"))
	if err != nil {
		t.Fatal(err)
	}
	var spec dtSpec
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&spec); err != nil {
		t.Fatalf("strict schema parse: %v", err)
	}
	if spec.Suite != "native-extra" {
		t.Fatalf("suite = %q", spec.Suite)
	}
	if spec.Image != "build/disks/maux-unix.po" {
		t.Fatalf("image = %q (native commands ship on maux-unix.po)", spec.Image)
	}
	if len(spec.Cases) < 25 || len(spec.Cases) > 45 {
		t.Fatalf("cases = %d, want 25-45", len(spec.Cases))
	}
	seen := map[string]bool{}
	cmds := map[string]bool{}
	argsByCmd := map[string][]string{}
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
		// ref_args is nil; here every case declares ref_args explicitly).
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
		// Status and stderr must be stable; stdout may legitimately embed the
		// run directory (pwd) or a directory order that varies (find).
		if side2.Status != side.Status || side2.Stderr != side.Stderr {
			t.Errorf("case %q reference is not deterministic: exit %d->%d stderr %q->%q",
				c.Name, side.Status, side2.Status, truncNE(side.Stderr, 40), truncNE(side2.Stderr, 40))
		}
		t.Logf("%-22s exit=%d stdout=%q stderr=%q files=%d", c.Name, side.Status,
			truncNE(side.Stdout, 60), truncNE(side.Stderr, 60), len(side.Files))
		cmds[c.Args[0]] = true
		argsByCmd[c.Args[0]] = append(argsByCmd[c.Args[0]], c.Args[1:]...)
	}
	if len(cmds) < 15 {
		t.Fatalf("only %d distinct commands covered, want >= 15", len(cmds))
	}
	required := map[string][]string{
		"/bin/ls": {"-a", "-l", "-al", "-1", "-d", "-R"},
		"/bin/du": {"-s", "-a"},
	}
	for cmd, flags := range required {
		args, ok := argsByCmd[cmd]
		if !ok {
			t.Errorf("no native-extra cases for %s", cmd)
			continue
		}
		for _, flag := range flags {
			found := false
			for _, a := range args {
				if a == flag {
					found = true
					break
				}
			}
			if !found {
				t.Errorf("command %s has no case exercising %s", cmd, flag)
			}
		}
	}
}

// truncNE shortens log lines (named distinctly from the other suites' helpers
// so independently-authored difftest tests keep merging cleanly).
func truncNE(s string, n int) string {
	if len(s) > n {
		return s[:n] + "..."
	}
	return s
}
