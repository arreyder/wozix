package main

import (
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
)

// A2-1529: `a2prof -folded` export -> scripts/a2zp-advisor.py --profile
// round trip.  The exporter runs the real MAME capture fixture
// (internal/prof/testdata/proftest.trace), so the advisor's dynamic
// attribution is driven by actual a2prof per-PC cycles.
func TestFoldedCLIAdvisorRoundTrip(t *testing.T) {
	if _, err := exec.LookPath("python3"); err != nil {
		t.Skip("python3 not on PATH; a2zp-advisor round trip needs it")
	}
	root, err := filepath.Abs("../..")
	if err != nil {
		t.Fatal(err)
	}
	trace := filepath.Join(root, "internal/prof/testdata/proftest.trace")
	dbg := filepath.Join(root, "internal/prof/testdata/proftest.dbg")
	advisor := filepath.Join(root, "scripts/a2zp-advisor.py")

	dir := t.TempDir()
	bin := filepath.Join(dir, "a2prof")
	if out, err := exec.Command("go", "build", "-buildvcs=false", "-o", bin, ".").CombinedOutput(); err != nil {
		t.Fatalf("go build cmd/a2prof: %v\n%s", err, out)
	}

	folded := filepath.Join(dir, "folded.txt")
	folded2 := filepath.Join(dir, "folded2.txt")
	for _, out := range []string{folded, folded2} {
		if o, err := exec.Command(bin, "-trace", trace, "-sym", "main="+dbg,
			"-folded", out).CombinedOutput(); err != nil {
			t.Fatalf("a2prof -folded %s: %v\n%s", out, err, o)
		}
	}
	first, err := os.ReadFile(folded)
	if err != nil {
		t.Fatal(err)
	}
	second, err := os.ReadFile(folded2)
	if err != nil {
		t.Fatal(err)
	}
	if string(first) != string(second) {
		t.Fatalf("folded export not byte-deterministic:\n%s\n---\n%s", first, second)
	}

	// `main:$2103` is the bne of the 10-iteration loop in the fixture.
	// Learn its cycles from the export (the fixture is the ground truth)
	// and require a non-zero, sorted line.
	var hotCycles int
	foundHot, foundBank := false, false
	var prev string
	for _, line := range strings.Split(strings.TrimSuffix(string(first), "\n"), "\n") {
		if line <= prev {
			t.Fatalf("folded output not sorted: %q after %q", line, prev)
		}
		prev = line
		if v, ok := strings.CutPrefix(line, "main:$2103 "); ok {
			hotCycles, err = strconv.Atoi(v)
			if err != nil {
				t.Fatalf("bad cycles in %q: %v", line, err)
			}
			foundHot = true
		}
		if strings.HasPrefix(line, "aux.b03:$0600 ") {
			foundBank = true
		}
	}
	if !foundHot || hotCycles <= 0 {
		t.Fatalf("main:$2103 missing/zero in folded export:\n%s", first)
	}
	if !foundBank {
		t.Fatalf("aux.b03 bank context missing from folded export:\n%s", first)
	}

	// Advisor fixture: a data symbol referenced from the hot PC.
	if err := os.WriteFile(filepath.Join(dir, "fix.lbl"),
		[]byte("al 002000 hot_var\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "fix.txt"),
		[]byte("   2103:\tlda\t$2000 <hot_var>\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	out, err := exec.Command("python3", "-B", advisor,
		filepath.Join(dir, "fix.lbl"), filepath.Join(dir, "fix.txt"),
		"--profile", folded, "--json").CombinedOutput()
	if err != nil {
		t.Fatalf("a2zp-advisor: %v\n%s", err, out)
	}
	var result struct {
		ProfilePCs int `json:"profile_pcs"`
		Candidates []struct {
			Name    string `json:"name"`
			Dynamic int    `json:"dynamic_cycles_saved"`
			Status  string `json:"status"`
		} `json:"candidates"`
	}
	if err := json.Unmarshal(out, &result); err != nil {
		t.Fatalf("advisor JSON: %v\n%s", err, out)
	}
	if result.ProfilePCs == 0 {
		t.Fatalf("advisor parsed no PCs from the folded export:\n%s", out)
	}
	for _, c := range result.Candidates {
		if c.Name != "hot_var" {
			continue
		}
		if c.Status != "safe" {
			t.Fatalf("hot_var status %q, want safe", c.Status)
		}
		if c.Dynamic != hotCycles {
			t.Fatalf("hot_var dynamic %d, want the a2prof cycles at $2103 (%d)",
				c.Dynamic, hotCycles)
		}
		return
	}
	t.Fatalf("hot_var candidate missing from advisor output:\n%s", out)
}
