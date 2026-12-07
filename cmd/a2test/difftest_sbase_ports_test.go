package main

// Host-side validation for tests/diff/sbase-ports.json (N6 sbase utilities:
// test, unlink, printenv on maux-unix.po).
//
// Strict schema parse, unique case names, ProDOS fixture names,
// sh-quotability, and a live run of each Linux reference command
// (dtLinux) with the exit codes observed on this host (uutils-flavoured
// coreutils for test/unlink/printenv). The maux side runs under MAME via
// `a2test difftest`.
import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestSbasePortsHostReference(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "..", "tests", "diff", "sbase-ports.json"))
	if err != nil {
		t.Fatal(err)
	}
	var spec dtSpec
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&spec); err != nil {
		t.Fatalf("strict schema parse: %v", err)
	}
	if spec.Suite != "sbase-ports" {
		t.Fatalf("suite = %q", spec.Suite)
	}
	if spec.Image != "build/disks/maux-unix.po" {
		t.Fatalf("image = %q (all five BINs ship on maux-unix.po)", spec.Image)
	}
	if len(spec.Cases) < 20 || len(spec.Cases) > 28 {
		t.Fatalf("cases = %d, want 20-28", len(spec.Cases))
	}
	seen := map[string]bool{}
	wantExit := map[string]int{
		"test-str-eq": 0, "test-str-ne": 0, "test-int-eq": 0, "test-int-lt": 0,
		"test-int-gt-false": 1, "test-int-nonnumeric": 2,
		"test-z-empty": 0, "test-n-nonempty": 0, "test-n-empty": 1,
		"test-file-f": 0, "test-file-s-empty": 1, "test-file-d-onfile": 1,
		"test-file-missing": 1, "test-not": 0, "test-noargs": 1,
		"test-too-many": 2, "test-bad-binary": 2, "test-bad-unary": 2,
		"unlink-file": 0, "unlink-missing": 1, "unlink-noargs": 1, "unlink-two-args": 1,
		"printenv-missing": 1, "printenv-two-missing": 1, "printenv-bad-flag": 2,
		"printenv-all": 0, "printenv-path": 0,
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
			truncStr(side.Stdout, 60), truncStr(side.Stderr, 60), len(side.Files))
		if want, ok := wantExit[c.Name]; !ok {
			t.Fatalf("case %q missing from exit-code table", c.Name)
		} else if side.Status != want {
			t.Errorf("case %q reference exit=%d, want %d (stdout=%q stderr=%q)",
				c.Name, side.Status, want, side.Stdout, side.Stderr)
		}
	}
	for name := range wantExit {
		if !seen[name] {
			t.Fatalf("exit-code table names unknown case %q", name)
		}
	}
}

// truncStr shortens log lines. (Named distinctly from other suites' helpers
// so independently-authored difftest spec tests keep merging cleanly.)
func truncStr(s string, n int) string {
	if len(s) > n {
		return s[:n] + "..."
	}
	return s
}
