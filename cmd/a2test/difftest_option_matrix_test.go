package main

// Host-side validation for tests/diff/option-matrix.json (A2-2139): a
// per-command option coverage matrix on maux-unix.po.
//
// This pins everything checkable without MAME: strict schema parse, unique
// case names, ProDOS fixture names, sh-quotability of every guest argument,
// required flag coverage per command, and a live run of every Linux/GNU
// reference (dtLinux) with designed exit statuses. The guest side runs under
// MAME via `a2test difftest`; ls C-lsx option semantics live in the HOST
// scripts/test-a22085-ls-matrix.py matrix because lsx is not on this image.

import (
	"bytes"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

func TestOptionMatrixHostReference(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "..", "tests", "diff", "option-matrix.json"))
	if err != nil {
		t.Fatal(err)
	}
	var spec dtSpec
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&spec); err != nil {
		t.Fatalf("strict schema parse: %v", err)
	}
	if spec.Suite != "option-matrix" {
		t.Fatalf("suite = %q", spec.Suite)
	}
	if spec.Image != "build/disks/maux-unix.po" {
		t.Fatalf("image = %q (commands ship on maux-unix.po)", spec.Image)
	}
	if spec.RefPrefix != "gnu" {
		t.Fatalf("reference_prefix = %q, want gnu", spec.RefPrefix)
	}
	if len(spec.Cases) < 45 || len(spec.Cases) > 70 {
		t.Fatalf("cases = %d, want 45-70", len(spec.Cases))
	}
	seen := map[string]bool{}
	argsByCmd := map[string][]string{}
	for i, c := range spec.Cases {
		if c.Name == "" {
			t.Fatalf("case %d has no name", i)
		}
		if seen[c.Name] {
			t.Fatalf("duplicate case name %q", c.Name)
		}
		seen[c.Name] = true
		if !strings.HasPrefix(c.Name, "opt-") {
			t.Fatalf("case %q is not an opt-* case", c.Name)
		}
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
		for _, a := range c.Args[1:] {
			argsByCmd[c.Args[0]] = append(argsByCmd[c.Args[0]], a)
		}
		if _, ok := argsByCmd[c.Args[0]]; !ok {
			argsByCmd[c.Args[0]] = nil
		}
		// Mirror runDifftest: apply reference_prefix unless ref_args is explicit
		// (grep and /bin/du name their GNU binary explicitly).
		if c.RefArgs == nil && spec.RefPrefix != "" {
			c.RefArgs = append([]string{spec.RefPrefix + c.Args[0]}, c.Args[1:]...)
		}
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
		want := 0
		if c.Name == "opt-cat-missing" || c.Name == "opt-grep-nomatch" {
			want = 1
		}
		if side.Status != want {
			t.Errorf("case %q reference exit=%d, want %d (stdout=%q stderr=%q)",
				c.Name, side.Status, want, truncOM(side.Stdout, 80), truncOM(side.Stderr, 80))
		}
		t.Logf("%-24s exit=%d stdout=%q stderr=%q", c.Name, side.Status,
			truncOM(side.Stdout, 60), truncOM(side.Stderr, 60))
	}
	// Required option coverage for the OWNER P1 command list (A2-2255 adds
	// the A2-2247 audit gaps: wc -m, cut -n, tr -t, head -c, the remaining
	// grep modes, and tar create/list/verbose/extract options).
	required := map[string][]string{
		"cat":     {},
		"head":    {"-n", "-c"},
		"tail":    {"-n", "-c"},
		"wc":      {"-l", "-w", "-c", "-m"},
		"sort":    {"-r", "-n", "-u"},
		"grep":    {"-i", "-v", "-n", "-c", "-e", "-F", "-l", "-q", "-E"},
		"cut":     {"-c", "-b", "-f", "-n"},
		"tr":      {"-d", "-s", "-c", "-t"},
		"stat":    {"-c"},
		"/bin/du": {"-s", "-a"},
		"tar":     {"-c", "-f", "-t", "-v", "-x", "-C"},
	}
	for cmd, flags := range required {
		args, ok := argsByCmd[cmd]
		if !ok {
			t.Errorf("no option-matrix cases for %s", cmd)
			continue
		}
		for _, flag := range flags {
			found := false
			for _, a := range args {
				if a == flag || (strings.HasPrefix(a, "-") && len(flag) == 2 &&
					!strings.HasPrefix(a, "--") && strings.Contains(a[1:], flag[1:])) {
					found = true
					break
				}
			}
			if !found {
				t.Errorf("command %s has no case exercising %s", cmd, flag)
			}
		}
	}
	// ls flags are covered on HOST by scripts/test-a22085-ls-matrix.py and
	// scripts/test-a21841-lsx.py; assert their requested option strings stay
	// present there so this suite's coverage note cannot silently rot.
	lsm, err := os.ReadFile(filepath.Join("..", "..", "scripts", "test-a22085-ls-matrix.py"))
	if err != nil {
		t.Fatal(err)
	}
	for _, opt := range []string{"-a", "-l", "-al", "-an", "-i", "-1", "-C", "-d", "-R"} {
		if !strings.Contains(string(lsm), `"`+opt+`"`) &&
			!strings.Contains(string(lsm), `'`+opt+`'`) &&
			!strings.Contains(string(lsm), opt+" ") {
			t.Errorf("ls option %s not found as literal in test-a22085-ls-matrix.py", opt)
		}
	}
}

func truncOM(s string, n int) string {
	if len(s) > n {
		return s[:n] + "..."
	}
	return s
}
