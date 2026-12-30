// a2pkg: host-side package manifests for native maux programs.
//
//	a2pkg build [-o build/pkg]    manifests + index from packages.json and the built binaries
//	a2pkg list | info NAME        read the index
//
// packages.json holds what cannot be measured (provenance, license,
// requirements); everything else (SHA-256, size, load address, memory
// left, compiler version) is taken from the built files. Installing on
// maux (a native `pkg`) is future work; docs/packages.md.
package main

import (
	"bufio"
	"crypto/sha256"
	"io"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

type spec struct {
	ABI      string `json:"abi"`
	Packages []struct {
		Name, Version, Summary, Source, License, Binary, Compiler string
		LCOverlay                                                 bool                `json:"lc_overlay"`
		Requires                                                  map[string][]string `json:"requires"`
	} `json:"packages"`
}

type Manifest struct {
	Name         string              `json:"name"`
	Version      string              `json:"version"`
	Summary      string              `json:"summary"`
	Source       string              `json:"source"`
	License      string              `json:"license"`
	ABI          string              `json:"abi"`
	Compiler     string              `json:"compiler"`
	CompilerVer  string              `json:"compiler_version"`
	Requires     map[string][]string `json:"requires"`
	Files        []File              `json:"files"`
	MinBankBytes int                 `json:"min_process_bytes"` // image + 2 KiB stack, of the 46,848 a process has ($0800-$BEFF)
}

type File struct {
	Path   string `json:"path"` // on the maux volume
	Type   string `json:"prodos_type"`
	Aux    string `json:"aux"`
	Size   int    `json:"size"`
	SHA256 string `json:"sha256"`
}

func versions(root string) map[string]string {
	v := map[string]string{}
	f, err := os.Open(filepath.Join(root, "toolchains", "versions.lock"))
	if err != nil {
		return v
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		k, val, ok := strings.Cut(sc.Text(), "=")
		if ok && strings.HasSuffix(k, "_VERSION") {
			v[strings.ToLower(strings.TrimSuffix(k, "_VERSION"))] = val
		}
	}
	return v
}

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: a2pkg build|list|info NAME")
		os.Exit(2)
	}
	root, _ := os.Getwd()
	out := filepath.Join(root, "build", "pkg")
	switch os.Args[1] {
	case "build":
		b, err := os.ReadFile(filepath.Join(root, "packages.json"))
		check(err)
		var s spec
		check(json.Unmarshal(b, &s))
		vers := versions(root)
		check(os.MkdirAll(out, 0o755))
		var index []Manifest
		relByName := map[string]string{}
		for _, p := range s.Packages {
			relByName[p.Name] = p.Binary
			bin, err := os.ReadFile(filepath.Join(root, p.Binary))
			check(err)
			cv := vers[strings.ReplaceAll(p.Compiler, "-", "_")]
			minBytes := len(bin) + 2048
			if p.LCOverlay {
				// Language Card overlay binaries relocate .lc ($D000-$FEFF) out of
				// main RAM at crt0-lc startup, so the flat load limit is $B600 (46,592 B).
				if len(bin) > 46592 {
					fmt.Fprintf(os.Stderr, "a2pkg: %s: LC overlay image exceeds $B600 (%d B)\n", p.Name, len(bin))
					os.Exit(1)
				}
				minBytes = len(bin)
			} else if minBytes > 46848 {
				fmt.Fprintf(os.Stderr, "a2pkg: %s: image too large for a maux process\n", p.Name)
				os.Exit(1)
			}
			m := Manifest{Name: p.Name, Version: p.Version, Summary: p.Summary, Source: p.Source, License: p.License,
				ABI: s.ABI, Compiler: p.Compiler, CompilerVer: cv, Requires: p.Requires,
				Files:        []File{{Path: "/bin/" + p.Name, Type: "BIN", Aux: "$0800", Size: len(bin), SHA256: fmt.Sprintf("%x", sha256.Sum256(bin))}},
				MinBankBytes: minBytes}
			j, _ := json.MarshalIndent(m, "", "  ")
			check(os.WriteFile(filepath.Join(out, p.Name+"-"+p.Version+".json"), append(j, '\n'), 0o644))
			// Copy the payload into the output repo at its index relpath
			// so `out` is a servable static repo: index.txt plus, for each
			// package, the binary at <repo>/<relpath> (A2-1076).
			check(copyIntoRepo(bin, filepath.Join(out, p.Binary)))
			index = append(index, m)
		}
		sort.Slice(index, func(i, j int) bool { return index[i].Name < index[j].Name })
		j, _ := json.MarshalIndent(index, "", "  ")
		check(os.WriteFile(filepath.Join(out, "index.json"), append(j, '\n'), 0o644))
		relPaths := make([]string, len(index))
		for i, m := range index {
			relPaths[i] = relByName[m.Name]
		}
		txt, err := os.Create(filepath.Join(out, "index.txt"))
		check(err)
		check(writeIndexTxt(txt, index, relPaths))
		check(txt.Close())
		fmt.Printf("%d packages -> %s\n", len(index), out)
	case "list", "info":
		b, err := os.ReadFile(filepath.Join(out, "index.json"))
		check(err)
		var idx []Manifest
		check(json.Unmarshal(b, &idx))
		for _, m := range idx {
			if os.Args[1] == "list" {
				fmt.Printf("%-10s %-7s %6d B  %s\n", m.Name, m.Version, m.Files[0].Size, m.Summary)
			} else if len(os.Args) > 2 && m.Name == os.Args[2] {
				j, _ := json.MarshalIndent(m, "", "  ")
				fmt.Println(string(j))
			}
		}
	default:
		fmt.Fprintln(os.Stderr, "usage: a2pkg build|list|info NAME")
		os.Exit(2)
	}
}

// copyIntoRepo writes data to dst (creating parent dirs) with mode 0755.
func copyIntoRepo(data []byte, dst string) error {
	if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
		return err
	}
	f, err := os.Create(dst)
	if err != nil {
		return err
	}
	if _, err := io.WriteString(f, string(data)); err != nil {
		f.Close()
		return err
	}
	return f.Close()
}

func check(err error) {
	if err != nil {
		fmt.Fprintln(os.Stderr, "a2pkg:", err)
		os.Exit(1)
	}
}
