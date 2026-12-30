// Package publish places disk images into the TNFS-served tree as
// immutable, content-addressed versions.
//
// Layout under root:
//
//	images/<name>/<id>/<NAME>.po     read-only (0444), never rewritten
//	                                 (dirs stay 0755 so `make clean` works)
//	images/<name>/<id>/manifest.json
//	images/<name>/latest -> <id>     symlink, swapped atomically
//	index.json                       every published version
//
// <id> is the first 16 hex digits of the image's SHA-256, so a path names
// exactly one byte sequence: a FujiNet that has mounted a version can
// never observe it change underneath it. Publishing only adds versions and
// moves `latest`; whether a target picks up the new version is decided by
// the mount coordinator (docs/architecture/storage.md), not by this code.
package publish

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"apple2-lab/internal/prodos"
)

// Entry describes one published version.
type Entry struct {
	Name        string    `json:"name"`
	ID          string    `json:"id"`
	SHA256      string    `json:"sha256"`
	Size        int64     `json:"size"`
	Volume      string    `json:"volume,omitempty"`
	Path        string    `json:"path"` // relative to root (TNFS path)
	Source      string    `json:"source"`
	PublishedAt time.Time `json:"published_at"`
}

// Publish copies img into root. Re-publishing identical bytes is a no-op
// that returns the existing entry.
func Publish(root, img string) (*Entry, error) {
	data, err := os.ReadFile(img)
	if err != nil {
		return nil, err
	}
	sum := sha256.Sum256(data)
	hexsum := hex.EncodeToString(sum[:])
	name := strings.TrimSuffix(filepath.Base(img), filepath.Ext(img))
	id := hexsum[:16]
	vdir := filepath.Join(root, "images", name, id)
	fname := strings.ToUpper(name) + ".po"
	rel := filepath.ToSlash(filepath.Join("images", name, id, fname))

	e := &Entry{Name: name, ID: id, SHA256: hexsum, Size: int64(len(data)), Path: rel,
		Source: img, PublishedAt: time.Now().UTC()}
	if v, err := (&prodos.Image{Data: data}).VolumeName(); err == nil {
		e.Volume = v
	}

	if existing, err := readManifest(filepath.Join(vdir, "manifest.json")); err == nil {
		if existing.SHA256 != hexsum {
			return nil, fmt.Errorf("%s exists with different content (sha256 prefix collision?)", vdir)
		}
		e = existing
	} else {
		tmp, err := os.MkdirTemp(filepath.Join(root), ".publish-")
		if err != nil {
			if err := os.MkdirAll(root, 0o755); err != nil {
				return nil, err
			}
			if tmp, err = os.MkdirTemp(root, ".publish-"); err != nil {
				return nil, err
			}
		}
		defer os.RemoveAll(tmp)
		if err := os.WriteFile(filepath.Join(tmp, fname), data, 0o444); err != nil {
			return nil, err
		}
		mb, _ := json.MarshalIndent(e, "", "  ")
		if err := os.WriteFile(filepath.Join(tmp, "manifest.json"), mb, 0o444); err != nil {
			return nil, err
		}
		if err := os.MkdirAll(filepath.Dir(vdir), 0o755); err != nil {
			return nil, err
		}
		if err := os.Rename(tmp, vdir); err != nil {
			return nil, err
		}
	}
	if err := swapLink(filepath.Join(root, "images", name, "latest"), id); err != nil {
		return nil, err
	}
	return e, rebuildIndex(root)
}

func swapLink(link, target string) error {
	tmp := link + ".tmp"
	os.Remove(tmp)
	if err := os.Symlink(target, tmp); err != nil {
		return err
	}
	return os.Rename(tmp, link)
}

func readManifest(path string) (*Entry, error) {
	b, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var e Entry
	return &e, json.Unmarshal(b, &e)
}

// List returns all published versions, oldest first per name.
func List(root string) ([]Entry, error) {
	ms, err := filepath.Glob(filepath.Join(root, "images", "*", "*", "manifest.json"))
	if err != nil {
		return nil, err
	}
	var out []Entry
	for _, m := range ms {
		if filepath.Base(filepath.Dir(m)) == "latest" {
			continue // symlink to a version already listed
		}
		e, err := readManifest(m)
		if err != nil {
			return nil, err
		}
		out = append(out, *e)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Name != out[j].Name {
			return out[i].Name < out[j].Name
		}
		return out[i].PublishedAt.Before(out[j].PublishedAt)
	})
	return out, nil
}

func rebuildIndex(root string) error {
	es, err := List(root)
	if err != nil {
		return err
	}
	b, _ := json.MarshalIndent(map[string]any{"versions": es}, "", "  ")
	tmp := filepath.Join(root, "index.json.tmp")
	if err := os.WriteFile(tmp, b, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, filepath.Join(root, "index.json"))
}
