package main

import (
	"bytes"
	"encoding/json"
	"strings"
	"testing"
)

func sampleIndex() ([]Manifest, []string) {
	mk := func(name, ver, sum, rel, summary string, size int) Manifest {
		return Manifest{Name: name, Version: ver, Summary: summary,
			Files: []File{{Path: "/bin/" + name, Type: "BIN", Aux: "$0800", Size: size, SHA256: sum}}}
	}
	index := []Manifest{
		mk("awk", "1.0.0", strings.Repeat("c", 64), "build/bin/maux-llvm/awk.bin", "pattern scanning", 512),
		mk("rev", "0.2.1", strings.Repeat("b", 64), "build/bin/ports/rev.bin", "reverse lines, commas, ok", 1024),
		mk("tac", "0.1.0", strings.Repeat("a", 64), "build/bin/maux-llvm/tac.bin", "reverse lines, last first", 2048),
	}
	rel := []string{"build/bin/maux-llvm/awk.bin", "build/bin/ports/rev.bin", "build/bin/maux-llvm/tac.bin"}
	return index, rel
}

// The compact index must round-trip byte-exactly and stay sorted by name.
func TestIndexTxtRoundTrip(t *testing.T) {
	index, rel := sampleIndex()
	var buf bytes.Buffer
	if err := writeIndexTxt(&buf, index, rel); err != nil {
		t.Fatal(err)
	}
	got, err := parseIndexTxt(&buf)
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != len(index) {
		t.Fatalf("got %d entries, want %d", len(got), len(index))
	}
	for i, m := range index {
		g := got[i]
		if g.Name != m.Name || g.Version != m.Version || g.Size != m.Files[0].Size ||
			g.SHA256 != m.Files[0].SHA256 || g.RelPath != rel[i] || g.Summary != m.Summary {
			t.Fatalf("entry %d mismatch: %+v vs %+v / %q", i, g, m, rel[i])
		}
	}
	if !sortedIndexTxt(got) {
		t.Fatal("round-tripped index is not sorted by name")
	}
}

// index.txt must agree field-by-field with index.json generated from the
// same manifests (hashes, sizes, order).
func TestIndexTxtMatchesIndexJSON(t *testing.T) {
	index, rel := sampleIndex()
	j, err := json.MarshalIndent(index, "", "  ")
	if err != nil {
		t.Fatal(err)
	}
	var decoded []Manifest
	if err := json.Unmarshal(j, &decoded); err != nil {
		t.Fatal(err)
	}
	var buf bytes.Buffer
	if err := writeIndexTxt(&buf, decoded, rel); err != nil {
		t.Fatal(err)
	}
	text := buf.String()
	got, err := parseIndexTxt(strings.NewReader(text))
	if err != nil {
		t.Fatal(err)
	}
	for i, m := range decoded {
		g := got[i]
		if g.Name != m.Name || g.SHA256 != m.Files[0].SHA256 || g.Size != m.Files[0].Size || g.RelPath != rel[i] {
			t.Fatalf("json/txt mismatch at %d: %+v vs %+v", i, g, m)
		}
	}
	lines := strings.Count(strings.TrimRight(text, "\n"), "\n") + 1
	if lines != len(decoded) {
		t.Fatalf("want one line per package, got %d lines for %d packages", lines, len(decoded))
	}
}

// Malformed inputs fail closed with explicit errors.
func TestIndexTxtRejectsMalformed(t *testing.T) {
	for _, body := range []string{
		"only|two|fields\n",
		"a|b|notanumber|c|d|e\n",
		"a|b|-3|c|d|e\n",
		"a|b|1|c|d|e|EXTRA\n",
	} {
		if _, err := parseIndexTxt(strings.NewReader(body)); err == nil {
			t.Fatalf("accepted malformed line: %q", body)
		}
	}
	if _, err := parseIndexTxt(strings.NewReader("")); err != nil {
		t.Fatalf("empty index should parse as empty: %v", err)
	}
}

// Delimiter-bearing fields must fail the build loudly, not silently
// produce an unparseable line.
func TestIndexTxtRejectsDelimiters(t *testing.T) {
	index, rel := sampleIndex()
	index[0].Summary = "has|pipe"
	var buf bytes.Buffer
	if err := writeIndexTxt(&buf, index, rel); err == nil {
		t.Fatal("accepted summary containing |")
	}
	index[0].Summary = "has\nnewline"
	buf.Reset()
	if err := writeIndexTxt(&buf, index, rel); err == nil {
		t.Fatal("accepted summary containing newline")
	}
	index[0].Summary = "reverse lines, last first"
	if err := writeIndexTxt(&buf, index, rel); err != nil {
		t.Fatal(err)
	}
}
