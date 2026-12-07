package main

// Compact line-oriented package index for the 6502 native client.
// One line per package: name|version|size|sha256|relpath|summary
// Fields never contain '|' or newlines (build rejects them); lines are
// ordered by package name, matching index.json.

import (
	"bufio"
	"fmt"
	"io"
	"sort"
	"strconv"
	"strings"
)

// IndexEntry mirrors one index.txt line.
type IndexEntry struct {
	Name    string
	Version string
	Size    int
	SHA256  string
	RelPath string
	Summary string
}

// writeIndexTxt writes the compact index. relPaths[i] is the repo-relative
// path of index[i]'s binary (e.g. the packages.json "binary" path).
func writeIndexTxt(w io.Writer, index []Manifest, relPaths []string) error {
	if len(relPaths) != len(index) {
		return fmt.Errorf("a2pkg: %d relpaths for %d packages", len(relPaths), len(index))
	}
	for i, m := range index {
		if len(m.Files) == 0 {
			return fmt.Errorf("a2pkg: %s has no files", m.Name)
		}
		f := m.Files[0]
		fields := []string{m.Name, m.Version, strconv.Itoa(f.Size), f.SHA256, relPaths[i], m.Summary}
		for _, s := range fields {
			if strings.ContainsAny(s, "|\n\r") {
				return fmt.Errorf("a2pkg: %s: field contains delimiter or newline", m.Name)
			}
		}
		if _, err := fmt.Fprintf(w, "%s\n", strings.Join(fields, "|")); err != nil {
			return err
		}
	}
	return nil
}

// parseIndexTxt reads the compact index back, rejecting malformed lines.
func parseIndexTxt(r io.Reader) ([]IndexEntry, error) {
	var out []IndexEntry
	sc := bufio.NewScanner(r)
	sc.Buffer(make([]byte, 64*1024), 64*1024)
	line := 0
	for sc.Scan() {
		line++
		text := strings.TrimRight(sc.Text(), "\r")
		if text == "" {
			continue
		}
		parts := strings.Split(text, "|")
		if len(parts) != 6 {
			return nil, fmt.Errorf("a2pkg: index.txt line %d: want 6 fields, got %d", line, len(parts))
		}
		size, err := strconv.Atoi(parts[2])
		if err != nil || size < 0 {
			return nil, fmt.Errorf("a2pkg: index.txt line %d: bad size %q", line, parts[2])
		}
		out = append(out, IndexEntry{Name: parts[0], Version: parts[1], Size: size, SHA256: parts[3], RelPath: parts[4], Summary: parts[5]})
	}
	if err := sc.Err(); err != nil {
		return nil, err
	}
	return out, nil
}

// sortedIndexTxt reports whether entries are ordered by name.
func sortedIndexTxt(entries []IndexEntry) bool {
	return sort.SliceIsSorted(entries, func(i, j int) bool { return entries[i].Name < entries[j].Name })
}
