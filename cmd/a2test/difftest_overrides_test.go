package main

// HOST unit tests for the A2-439 difftest -image/-out wiring. No MAME, no
// sandbox: resolveGuestImage and the Markdown writer are pure local logic,
// and the empty-mdOut no-op is asserted by observing the filesystem.
import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestResolveGuestImage(t *testing.T) {
	// Explicit override wins verbatim, independent of the repo root.
	if got := resolveGuestImage("build/disks/maux-ports.po", "/tmp/x/test.po"); got != "/tmp/x/test.po" {
		t.Fatalf("absolute override = %q", got)
	}
	// Relative override stays relative (the OS resolves it from CWD).
	dir := t.TempDir()
	cwd, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	defer func() { _ = os.Chdir(cwd) }()
	if err := os.Chdir(dir); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile("test.po", []byte("po"), 0o644); err != nil {
		t.Fatal(err)
	}
	if got := resolveGuestImage("build/disks/maux-ports.po", "test.po"); got != "test.po" {
		t.Fatalf("relative override = %q", got)
	}
	if _, err := os.Stat("test.po"); err != nil {
		t.Fatalf("relative override does not resolve from CWD: %v", err)
	}
	// Empty override keeps the legacy repo-root resolution.
	if got := resolveGuestImage("build/disks/maux-ports.po", ""); got != p("build/disks/maux-ports.po") {
		t.Fatalf("default resolution = %q", got)
	}
}

// TestDifftestImageLabel: the report must record the effective image, not the
// suite default, when -image overrides it; with no override the declared
// image is preserved verbatim (default reports stay byte-identical).
func TestDifftestImageLabel(t *testing.T) {
	const spec = "build/disks/maux-unix.po"
	if got := difftestImageLabel(spec, "/tmp/alt/override.po"); got != "/tmp/alt/override.po" {
		t.Fatalf("override label = %q", got)
	}
	if got := difftestImageLabel(spec, ""); got != spec {
		t.Fatalf("default label = %q, want %q", got, spec)
	}

	// The label flows into the Markdown Image: header both ways.
	overrideRep := sampleDifftestReport()
	overrideRep.Image = difftestImageLabel(spec, "/tmp/alt/override.po")
	if md := difftestMarkdown(overrideRep); !strings.Contains(md, "Image: `/tmp/alt/override.po`") {
		t.Fatalf("markdown missing override image:\n%s", md)
	}
	defaultRep := sampleDifftestReport()
	defaultRep.Image = difftestImageLabel(spec, "")
	if md := difftestMarkdown(defaultRep); !strings.Contains(md, "Image: `build/disks/maux-unix.po`") {
		t.Fatalf("markdown missing default image:\n%s", md)
	}
}

func sampleDifftestReport() *dtReport {
	return &dtReport{
		Suite:  "coreutils-ext",
		Image:  "build/disks/maux-unix.po",
		When:   "2026-12-07T00:00:00Z",
		Counts: map[string]int{"PASS": 2, "KNOWN": 1},
		Results: []dtResult{
			{Name: "rev-stdin", Args: []string{"rev"}, Verdict: "PASS"},
			{Name: "which-missing", Args: []string{"which", "nope"}, Verdict: "KNOWN", Mismatches: []string{"exit 2 vs 1"}},
		},
	}
}

func TestDifftestMarkdownContent(t *testing.T) {
	md := difftestMarkdown(sampleDifftestReport())
	for _, want := range []string{
		"# difftest coreutils-ext",
		"build/disks/maux-unix.po",
		"PASS 2", "KNOWN 1",
		"| rev-stdin | `rev` | PASS |",
		"| which-missing | `which nope` | KNOWN | exit 2 vs 1;  |",
	} {
		if !strings.Contains(md, want) {
			t.Fatalf("markdown missing %q:\n%s", want, md)
		}
	}
}

func TestMaybeWriteDifftestMarkdown(t *testing.T) {
	dir := t.TempDir()
	// Empty mdOut writes nothing anywhere.
	cwd, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	before, err := os.ReadDir(cwd)
	if err != nil {
		t.Fatal(err)
	}
	if err := maybeWriteDifftestMarkdown("", sampleDifftestReport()); err != nil {
		t.Fatalf("empty mdOut errored: %v", err)
	}
	after, err := os.ReadDir(cwd)
	if err != nil {
		t.Fatal(err)
	}
	if len(before) != len(after) {
		t.Fatal("empty mdOut wrote a stray file")
	}
	// Nested path: parent dirs created, content matches the formatter.
	out := filepath.Join(dir, "sub", "dir", "summary.md")
	if err := maybeWriteDifftestMarkdown(out, sampleDifftestReport()); err != nil {
		t.Fatal(err)
	}
	got, err := os.ReadFile(out)
	if err != nil {
		t.Fatal(err)
	}
	if string(got) != difftestMarkdown(sampleDifftestReport()) {
		t.Fatal("written markdown differs from formatter output")
	}
}
