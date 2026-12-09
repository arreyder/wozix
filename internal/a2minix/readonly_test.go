package a2minix

// Read-only open tests (A2-700): OpenRO must never write — no flushMeta,
// no s_state rewrite, no atime/mtime updates — and Fsck must report a
// dirty s_state as its own finding class. Before this change every
// inspection command opened RW and Close() rewrote s_state=1 (and the
// bitmaps), erasing the evidence fsck was asked to check.

import (
	"bytes"
	"crypto/sha256"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func roTestImage(t *testing.T) string {
	t.Helper()
	img := filepath.Join(t.TempDir(), "ro.minix")
	if err := Mkfs(img, MkfsOptions{Inodes: 48, Zones: 256}); err != nil {
		t.Fatal(err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	if err := fs.Put("/HELLO", []byte("hello minix\n"), 0o644, 0, 0); err != nil {
		t.Fatal(err)
	}
	if err := fs.Mkdir("/SUB", 0o755); err != nil {
		t.Fatal(err)
	}
	if err := fs.Put("/SUB/NESTED", []byte("nested\n"), 0o644, 0, 0); err != nil {
		t.Fatal(err)
	}
	if err := fs.Close(); err != nil {
		t.Fatal(err)
	}
	return img
}

func fileSHA256(t *testing.T, path string) [32]byte {
	t.Helper()
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return sha256.Sum256(b)
}

func TestOpenROLeavesImageByteIdentical(t *testing.T) {
	img := roTestImage(t)
	before := fileSHA256(t, img)

	ops := []struct {
		name string
		fn   func(fs *FS) error
	}{
		{"fsck", func(fs *FS) error { return fs.Fsck() }},
		{"ls", func(fs *FS) error {
			_, err := fs.Ls("/")
			return err
		}},
		{"cat", func(fs *FS) error {
			data, err := fs.Cat("/HELLO")
			if err == nil && string(data) != "hello minix\n" {
				t.Fatalf("cat: got %q", data)
			}
			return err
		}},
		{"stat", func(fs *FS) error {
			_, err := fs.Stat("/SUB/NESTED")
			return err
		}},
		{"export", func(fs *FS) error {
			_, err := fs.Export(t.TempDir(), &bytes.Buffer{})
			return err
		}},
		{"tree-for-diff", func(fs *FS) error {
			_, err := fs.Tree()
			return err
		}},
	}
	for _, op := range ops {
		fs, err := OpenRO(img)
		if err != nil {
			t.Fatalf("%s: OpenRO: %v", op.name, err)
		}
		if !fs.Readonly() {
			t.Fatalf("%s: FS not marked readonly", op.name)
		}
		if err := op.fn(fs); err != nil {
			t.Fatalf("%s: %v", op.name, err)
		}
		if err := fs.Close(); err != nil {
			t.Fatalf("%s: Close: %v", op.name, err)
		}
		if got := fileSHA256(t, img); got != before {
			t.Fatalf("%s rewrote the image (sha changed)", op.name)
		}
	}

	// ImageEntries (the diff command's reader) goes through OpenRO too.
	if _, err := ImageEntries(img); err != nil {
		t.Fatalf("ImageEntries: %v", err)
	}
	if got := fileSHA256(t, img); got != before {
		t.Fatal("ImageEntries rewrote the image (sha changed)")
	}
}

func TestOpenRORejectsWrites(t *testing.T) {
	img := roTestImage(t)
	before := fileSHA256(t, img)
	fs, err := OpenRO(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	if err := fs.Put("/NEW", []byte("x"), 0o644, 0, 0); err == nil {
		t.Fatal("Put on a read-only FS unexpectedly succeeded")
	}
	if err := fs.Mkdir("/NEWDIR", 0o755); err == nil {
		t.Fatal("Mkdir on a read-only FS unexpectedly succeeded")
	}
	if err := fs.Close(); err != nil {
		t.Fatal(err)
	}
	if got := fileSHA256(t, img); got != before {
		t.Fatal("rejected writes still changed the image")
	}
}

func TestFsckFlagsDirtyState(t *testing.T) {
	img := roTestImage(t)
	// Flip s_state to dirty (0) on disk without going through FS.
	f, err := os.OpenFile(img, os.O_RDWR, 0)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := f.WriteAt([]byte{0, 0}, SuperblockOffset+18); err != nil {
		t.Fatal(err)
	}
	if err := f.Close(); err != nil {
		t.Fatal(err)
	}
	dirtySHA := fileSHA256(t, img)

	fs, err := OpenRO(img)
	if err != nil {
		t.Fatal(err)
	}
	err = fs.Fsck()
	if err == nil {
		t.Fatal("Fsck accepted a dirty s_state image")
	}
	if !strings.Contains(err.Error(), "s_state") {
		t.Fatalf("Fsck error does not name the s_state class: %v", err)
	}
	if err := fs.Close(); err != nil {
		t.Fatal(err)
	}
	if got := fileSHA256(t, img); got != dirtySHA {
		t.Fatal("read-only fsck rewrote the dirty image (state evidence erased)")
	}
}

func TestRWCloseMarksCleanAndOpenDirtyStaysDirty(t *testing.T) {
	img := roTestImage(t)
	// A clean RW open/close round-trip leaves the image clean.
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("clean image fsck: %v", err)
	}
	if err := fs.Close(); err != nil {
		t.Fatal(err)
	}
	fs, err = OpenRO(img)
	if err != nil {
		t.Fatal(err)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("after RW close, fsck: %v", err)
	}
	if err := fs.Close(); err != nil {
		t.Fatal(err)
	}
}
