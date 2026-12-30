// Package romset acquires, verifies and installs the ROM images that MAME
// needs for the apple2-lab emulator configuration.
//
// The manifest (roms/manifest.json) holds only identities (size, CRC32, SHA1
// as reported by `mame -listroms`) and pinned sources. ROM bytes never enter
// git: downloads are cached under roms/downloads/cache and installed under
// roms/mame/<set>/<name>, both git-ignored.
package romset

import (
	"archive/zip"
	"bytes"
	"context"
	"crypto/sha1"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"hash/crc32"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"time"
)

// Source describes one way to obtain a ROM image.
type Source struct {
	Kind   string `json:"kind"` // url | zip | dump | placeholder
	Vendor string `json:"vendor,omitempty"`
	URL    string `json:"url,omitempty"`
	SHA256 string `json:"sha256,omitempty"` // of the downloaded file
	Member string `json:"member,omitempty"` // zip member name
	Offset int    `json:"offset,omitempty"` // byte offset within the file/member
}

// ROM is one MAME ROM identity.
type ROM struct {
	Name            string   `json:"name"`
	Desc            string   `json:"desc"`
	Sets            []string `json:"sets"`
	Size            int      `json:"size"`
	CRC32           string   `json:"crc32"`
	SHA1            string   `json:"sha1"`
	CPUDump         string   `json:"cpu_dump"`
	PlaceholderOK   bool     `json:"placeholder_ok,omitempty"`
	PlaceholderNote string   `json:"placeholder_note,omitempty"`
	Sources         []Source `json:"sources"`
}

// Manifest is the parsed roms/manifest.json.
type Manifest struct {
	Schema int   `json:"schema"`
	ROMs   []ROM `json:"roms"`
}

// Load reads a manifest file.
func Load(path string) (*Manifest, error) {
	b, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var m Manifest
	if err := json.Unmarshal(b, &m); err != nil {
		return nil, fmt.Errorf("parse %s: %w", path, err)
	}
	if m.Schema != 1 {
		return nil, fmt.Errorf("unsupported manifest schema %d", m.Schema)
	}
	return &m, nil
}

// Status values reported per ROM.
const (
	StatusOK          = "ok"          // installed, CRC32+SHA1 match MAME
	StatusPlaceholder = "placeholder" // installed placeholder, MAME will warn
	StatusMissing     = "missing"     // no source produced bytes
	StatusMismatch    = "mismatch"    // bytes found but hashes differ
)

// Result is the outcome for one ROM.
type Result struct {
	Name    string   `json:"name"`
	Sets    []string `json:"sets"`
	Status  string   `json:"status"`
	Source  string   `json:"source,omitempty"`
	Detail  string   `json:"detail,omitempty"`
	CPUDump string   `json:"cpu_dump,omitempty"`
}

// Options controls Install.
type Options struct {
	Root    string // roms/ directory
	Offline bool   // never touch the network; use cache and dumps only
	Client  *http.Client
	Log     func(format string, args ...any)
}

// Verify checks data against the ROM identity.
func (r *ROM) Verify(data []byte) error {
	if len(data) != r.Size {
		return fmt.Errorf("size %d, want %d", len(data), r.Size)
	}
	if c := fmt.Sprintf("%08x", crc32.ChecksumIEEE(data)); c != r.CRC32 {
		return fmt.Errorf("crc32 %s, want %s", c, r.CRC32)
	}
	s := sha1.Sum(data)
	if h := hex.EncodeToString(s[:]); h != r.SHA1 {
		return fmt.Errorf("sha1 %s, want %s", h, r.SHA1)
	}
	return nil
}

// Install obtains every ROM in the manifest and writes MAME rompath layout.
func (m *Manifest) Install(ctx context.Context, o Options) []Result {
	if o.Client == nil {
		o.Client = &http.Client{Timeout: 60 * time.Second}
	}
	if o.Log == nil {
		o.Log = func(string, ...any) {}
	}
	var out []Result
	for i := range m.ROMs {
		r := &m.ROMs[i]
		res := Result{Name: r.Name, Sets: r.Sets, Status: StatusMissing, CPUDump: r.CPUDump}
		var errs []error
		for _, src := range r.Sources {
			data, label, err := o.obtain(ctx, r, src)
			if err != nil {
				errs = append(errs, fmt.Errorf("%s: %w", label, err))
				continue
			}
			if src.Kind == "placeholder" {
				res.Status, res.Source, res.Detail = StatusPlaceholder, label, r.PlaceholderNote
			} else if err := r.Verify(data); err != nil {
				res.Status, res.Source, res.Detail = StatusMismatch, label, err.Error()
				errs = append(errs, fmt.Errorf("%s: %w", label, err))
				continue
			} else {
				res.Status, res.Source, res.Detail = StatusOK, label, ""
			}
			if err := writeSets(o.Root, r, data); err != nil {
				res.Status, res.Detail = StatusMissing, err.Error()
			}
			break
		}
		if res.Status == StatusMissing || res.Status == StatusMismatch {
			res.Detail = errors.Join(errs...).Error()
		}
		o.Log("%-16s %-11s %s", r.Name, res.Status, res.Source)
		out = append(out, res)
	}
	return out
}

func writeSets(root string, r *ROM, data []byte) error {
	for _, set := range r.Sets {
		dir := filepath.Join(root, "mame", set)
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return err
		}
		if err := os.WriteFile(filepath.Join(dir, r.Name), data, 0o644); err != nil {
			return err
		}
	}
	return nil
}

func (o *Options) obtain(ctx context.Context, r *ROM, s Source) ([]byte, string, error) {
	switch s.Kind {
	case "placeholder":
		return make([]byte, r.Size), "placeholder (zeros)", nil
	case "dump":
		// Operator-provided image from a CPU dump or chip reader.
		p := filepath.Join(o.Root, "dumps", r.Name)
		b, err := os.ReadFile(p)
		if err != nil {
			return nil, "dump " + p, errors.New("not present (see docs/hardware/rom-dump.md)")
		}
		return b, "dump " + p, nil
	case "url", "zip":
		label := s.Vendor
		f, err := o.cached(ctx, s)
		if err != nil {
			return nil, label, err
		}
		if s.Kind == "zip" {
			f, err = zipMember(f, s.Member)
			if err != nil {
				return nil, label, err
			}
		}
		if s.Offset+r.Size > len(f) {
			return nil, label, fmt.Errorf("file too short (%d) for offset %d+%d", len(f), s.Offset, r.Size)
		}
		return f[s.Offset : s.Offset+r.Size], label, nil
	}
	return nil, s.Kind, fmt.Errorf("unknown source kind %q", s.Kind)
}

// cached returns the downloaded file bytes, fetching once and pinning SHA256.
func (o *Options) cached(ctx context.Context, s Source) ([]byte, error) {
	if s.SHA256 == "" {
		return nil, errors.New("source has no sha256 pin")
	}
	p := filepath.Join(o.Root, "downloads", "cache", s.SHA256)
	if b, err := os.ReadFile(p); err == nil {
		if sumHex(b) == s.SHA256 {
			return b, nil
		}
	}
	if o.Offline {
		return nil, errors.New("not cached and offline")
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, s.URL, nil)
	if err != nil {
		return nil, err
	}
	resp, err := o.Client.Do(req)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("GET %s: %s", s.URL, resp.Status)
	}
	b, err := io.ReadAll(io.LimitReader(resp.Body, 64<<20))
	if err != nil {
		return nil, err
	}
	if got := sumHex(b); got != s.SHA256 {
		return nil, fmt.Errorf("download sha256 %s, pinned %s", got, s.SHA256)
	}
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		return nil, err
	}
	return b, os.WriteFile(p, b, 0o644)
}

func zipMember(zb []byte, name string) ([]byte, error) {
	zr, err := zip.NewReader(bytes.NewReader(zb), int64(len(zb)))
	if err != nil {
		return nil, err
	}
	for _, f := range zr.File {
		if f.Name == name {
			rc, err := f.Open()
			if err != nil {
				return nil, err
			}
			defer rc.Close()
			return io.ReadAll(io.LimitReader(rc, 16<<20))
		}
	}
	return nil, fmt.Errorf("zip member %q not found", name)
}

func sumHex(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}

// Match is a location where a known ROM was found inside an arbitrary file.
type Match struct {
	Name   string `json:"name"`
	Offset int    `json:"offset"`
}

// Identify scans data for any manifest ROM at 256-byte-aligned offsets.
// Useful for checking dumps, vendor images (.RMX) and chip-reader output.
func (m *Manifest) Identify(data []byte) []Match {
	var out []Match
	for _, r := range m.ROMs {
		for off := 0; off+r.Size <= len(data); off += 256 {
			if r.Verify(data[off:off+r.Size]) == nil {
				out = append(out, Match{Name: r.Name, Offset: off})
			}
		}
	}
	return out
}
