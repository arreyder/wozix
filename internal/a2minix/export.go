package a2minix

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
)

var binaryLE = binary.LittleEndian

// Entry is one node of a tree, as seen from an image or a manifest.
type Entry struct {
	Path   string // absolute Minix path, "/" separated
	Type   string // "file", "dir" or "link"
	Mode   uint16 // permission bits (type bits stripped)
	Uid    uint16
	Gid    uint16
	Size   uint32
	Mtime  uint32
	SHA256 string // regular files only
	Link   string // symlinks only
}

func entryType(mode uint16) string {
	switch mode & S_IFMT {
	case S_IFDIR:
		return "dir"
	case S_IFLNK:
		return "link"
	default:
		return "file"
	}
}

func (e Entry) String() string {
	what := fmt.Sprintf("%s mode %04o uid %d gid %d size %d", e.Type, e.Mode, e.Uid, e.Gid, e.Size)
	if e.Type == "file" {
		what += " sha256 " + e.SHA256
	}
	if e.Type == "link" {
		what += " -> " + e.Link
	}
	return fmt.Sprintf("%-48s %s", e.Path, what)
}

// Tree walks the image from the root and returns every node, path-sorted.
func (fs *FS) Tree() ([]Entry, error) {
	var out []Entry
	if err := fs.walk("/", &out); err != nil {
		return nil, err
	}
	sort.Slice(out, func(a, b int) bool { return out[a].Path < out[b].Path })
	return out, nil
}

func (fs *FS) walk(dir string, out *[]Entry) error {
	kids, err := fs.Ls(dir)
	if err != nil {
		return err
	}
	for _, k := range kids {
		p := dir
		if p != "/" {
			p += "/"
		}
		p += k.Name
		_, in, err := fs.resolve(p)
		if err != nil {
			return err
		}
		e := Entry{Path: p, Type: entryType(in.Mode), Mode: in.Mode & 0o7777,
			Uid: in.Uid, Gid: in.Gid, Size: in.Size, Mtime: in.Mtime}
		if e.Type == "link" {
			data, err := fs.readInodeData(&in)
			if err != nil {
				return err
			}
			e.Link = string(data)
		}
		if e.Type == "file" {
			data, err := fs.readInodeData(&in)
			if err != nil {
				return err
			}
			sum := sha256.Sum256(data)
			e.SHA256 = hex.EncodeToString(sum[:])
		}
		*out = append(*out, e)
		if e.Type == "dir" {
			if err := fs.walk(p, out); err != nil {
				return err
			}
		}
	}
	return nil
}

// Export extracts every node under dir and, when manifest is non-nil, writes
// an import-format manifest: one line per regular file (host path, Minix
// path, octal mode, aux = gid) plus `# dir` / `# symlink` comments for what
// the import format cannot express. `mkfs` + `import` of that manifest
// therefore rebuilds the file set, byte for byte.
func (fs *FS) Export(dir string, manifest io.Writer) ([]Entry, error) {
	tree, err := fs.Tree()
	if err != nil {
		return nil, err
	}
	for _, e := range tree {
		host := filepath.Join(dir, filepath.FromSlash(strings.TrimPrefix(e.Path, "/")))
		switch e.Type {
		case "dir":
			if err := os.MkdirAll(host, 0o755); err != nil {
				return nil, err
			}
		case "link":
			if err := os.MkdirAll(filepath.Dir(host), 0o755); err != nil {
				return nil, err
			}
			_ = os.Remove(host)
			if err := os.Symlink(e.Link, host); err != nil {
				return nil, err
			}
		default:
			if err := os.MkdirAll(filepath.Dir(host), 0o755); err != nil {
				return nil, err
			}
			_, in, err := fs.resolve(e.Path)
			if err != nil {
				return nil, err
			}
			data, err := fs.readInodeData(&in)
			if err != nil {
				return nil, err
			}
			if err := os.WriteFile(host, data, 0o644); err != nil {
				return nil, err
			}
			if err := os.Chmod(host, os.FileMode(e.Mode)); err != nil {
				return nil, err
			}
		}
	}
	if manifest != nil {
		for _, e := range tree {
			switch e.Type {
			case "dir":
				fmt.Fprintf(manifest, "# dir %s %04o\n", e.Path, e.Mode)
			case "link":
				fmt.Fprintf(manifest, "# symlink %s -> %s\n", e.Path, e.Link)
			default:
				host := filepath.Join(dir, filepath.FromSlash(strings.TrimPrefix(e.Path, "/")))
				fmt.Fprintf(manifest, "%s %s %#o $%04X\n", host, e.Path, e.Mode, e.Gid)
			}
		}
	}
	return tree, nil
}

// Diff returns the difference between two trees as deterministic lines, one
// per differing node (a `-` line for a, a `+` line for b). Empty means equal.
func Diff(a, b []Entry) []string {
	byPath := func(es []Entry) map[string]Entry {
		m := make(map[string]Entry, len(es))
		for _, e := range es {
			m[e.Path] = e
		}
		return m
	}
	ma, mb := byPath(a), byPath(b)
	seen := make(map[string]bool, len(ma)+len(mb))
	var paths []string
	for p := range ma {
		seen[p] = true
		paths = append(paths, p)
	}
	for p := range mb {
		if !seen[p] {
			paths = append(paths, p)
		}
	}
	sort.Strings(paths)
	var out []string
	for _, p := range paths {
		ea, oka := ma[p]
		eb, okb := mb[p]
		switch {
		case !okb:
			out = append(out, "-"+ea.String())
		case !oka:
			out = append(out, "+"+eb.String())
		case !entryEqual(ea, eb):
			out = append(out, "-"+ea.String(), "+"+eb.String())
		}
	}
	return out
}

// entryEqual compares two tree entries. A directory's Size is deliberately not
// compared: the manifest format records a directory's mode but not its on-disk
// size (which counts the "." and ".." dirents), so an image and a manifest that
// describe the same tree must still compare equal (A2-641).
func entryEqual(a, b Entry) bool {
	if a.Type == "dir" && b.Type == "dir" {
		return a.Path == b.Path && a.Mode == b.Mode && a.Uid == b.Uid && a.Gid == b.Gid
	}
	return a == b
}

// IsImage reports whether path looks like a Minix v2 image.
func IsImage(path string) bool {
	f, err := os.Open(path)
	if err != nil {
		return false
	}
	defer f.Close()
	var buf [28]byte
	if _, err := f.ReadAt(buf[:], SuperblockOffset); err != nil {
		return false
	}
	return parseSuperblock(buf[:]).Magic == Magic
}

// ImageEntries opens an image and returns its tree ("/", plus every node).
func ImageEntries(path string) ([]Entry, error) {
	fs, err := OpenRO(path) // diff/inspection must never write (A2-700)
	if err != nil {
		return nil, err
	}
	defer fs.Close()
	return fs.Tree()
}

// ManifestEntries reads an import-format manifest and stats the host files it
// names, producing the same shape as Tree so the two can be diffed. Manifest
// comments give back the dirs and symlinks the format cannot carry.
func ManifestEntries(manifestPath string) ([]Entry, error) {
	raw, err := os.ReadFile(manifestPath)
	if err != nil {
		return nil, err
	}
	var out []Entry
	for lineno, line := range strings.Split(string(raw), "\n") {
		trimmed := strings.TrimSpace(line)
		if strings.HasPrefix(trimmed, "# dir ") {
			f := strings.Fields(trimmed)
			if len(f) >= 4 {
				mode, _ := strconv.ParseUint(strings.TrimPrefix(f[3], "0"), 8, 16)
				out = append(out, Entry{Path: f[2], Type: "dir", Mode: uint16(mode)})
			}
			continue
		}
		if strings.HasPrefix(trimmed, "# symlink ") {
			f := strings.SplitN(strings.TrimPrefix(trimmed, "# symlink "), " -> ", 2)
			if len(f) == 2 {
				out = append(out, Entry{Path: strings.TrimSpace(f[0]), Type: "link", Link: strings.TrimSpace(f[1])})
			}
			continue
		}
		if i := strings.IndexByte(line, '#'); i >= 0 {
			line = line[:i]
		}
		fields := strings.Fields(line)
		if len(fields) == 0 {
			continue
		}
		if len(fields) < 3 || len(fields) > 4 {
			return nil, fmt.Errorf("a2minix: %s:%d: want %s", manifestPath, lineno+1, ManifestDoc)
		}
		content, err := os.ReadFile(fields[0])
		if err != nil {
			return nil, fmt.Errorf("a2minix: %s:%d: %w", manifestPath, lineno+1, err)
		}
		mode, err := strconv.ParseUint(strings.TrimPrefix(strings.TrimPrefix(fields[2], "0o"), "0O"), 8, 16)
		if err != nil {
			return nil, fmt.Errorf("a2minix: %s:%d: bad octal mode %q", manifestPath, lineno+1, fields[2])
		}
		gid, err := parseAux(fields[3])
		if len(fields) < 4 {
			gid, err = 0, nil
		}
		if err != nil {
			return nil, fmt.Errorf("a2minix: %s:%d: %w", manifestPath, lineno+1, err)
		}
		sum := sha256.Sum256(content)
		out = append(out, Entry{Path: fields[1], Type: "file", Mode: uint16(mode) & 0o7777,
			Gid: gid, Size: uint32(len(content)), SHA256: hex.EncodeToString(sum[:])})
	}
	if len(out) == 0 {
		return nil, errors.New("a2minix: manifest has no entries")
	}
	sort.Slice(out, func(a, b int) bool { return out[a].Path < out[b].Path })
	return out, nil
}

var _ = bytes.MinRead
