package main

// Regression tests for ProDOS directory handling in difftest's maux file
// harvest. A case that creates a directory (mktemp -d) leaves a
// StorageSubdir entry inside its TMP/DT/C<n>/ temp dir; dtMaux must skip it
// the way dtLinux skips non-regular files, not call ReadFile and fail with
// "storage type 13 is not a plain file".

import (
	"encoding/binary"
	"testing"

	"apple2-lab/internal/prodos"
)

func TestDtIsPlainFile(t *testing.T) {
	cases := []struct {
		st   int
		want bool
	}{
		{prodos.StorageSeedling, true},
		{prodos.StorageSapling, true},
		{prodos.StorageTree, true},
		{prodos.StorageSubdir, false},  // mktemp -d: a directory, not a file
		{prodos.StorageVolHdr, false},  // volume/subdir header slots
		{prodos.StorageSubHdr, false},
		{prodos.StorageDeleted, false}, // deleted slot
	}
	for _, c := range cases {
		if got := dtIsPlainFile(prodos.Entry{StorageType: c.st}); got != c.want {
			t.Errorf("dtIsPlainFile(st=%d) = %v, want %v", c.st, got, c.want)
		}
	}
}

// dirHeader fills the first directory header slot at b[4:] with a 0x27-byte
// entry length and 13 entries per block, the values prodos.visit requires.
func dirHeader(b []byte, name string, storage int) {
	h := b[4:]
	h[0] = byte(storage<<4) | byte(len(name))
	copy(h[1:], name)
	h[0x1F], h[0x20] = 0x27, 0x0D
}

// dirEntry writes one 0x27-byte entry at b[4+(slot+1)*0x27:]. Slot 0 of a
// ProDOS directory block is its header, so file entries start at slot 1.
func dirEntry(b []byte, slot int, storage int, name string, key uint16, eof uint32) {
	e := b[4+(slot+1)*0x27:]
	e[0] = byte(storage<<4) | byte(len(name))
	copy(e[1:], name)
	binary.LittleEndian.PutUint16(e[0x11:], key)
	e[0x15] = byte(eof)
	e[0x16] = byte(eof >> 8)
	e[0x17] = byte(eof >> 16)
}

// synthDirImage builds a 16-block volume TMP/DT/C0/ holding one directory
// (MYDIR.HN0010, key block 6) and one seedling (ZZRC = "0", block 7) --
// exactly the shape a mktemp -d case leaves behind.
func synthDirImage() *prodos.Image {
	d := make([]byte, 16*prodos.BlockSize)
	dirHeader(d[2*prodos.BlockSize:], "TEST", prodos.StorageVolHdr)
	dirEntry(d[2*prodos.BlockSize:], 0, prodos.StorageSubdir, "TMP", 3, 0)

	dirHeader(d[3*prodos.BlockSize:], "TMP", prodos.StorageSubHdr)
	dirEntry(d[3*prodos.BlockSize:], 0, prodos.StorageSubdir, "DT", 4, 0)

	dirHeader(d[4*prodos.BlockSize:], "DT", prodos.StorageSubHdr)
	dirEntry(d[4*prodos.BlockSize:], 0, prodos.StorageSubdir, "C0", 5, 0)

	dirHeader(d[5*prodos.BlockSize:], "C0", prodos.StorageSubHdr)
	dirEntry(d[5*prodos.BlockSize:], 0, prodos.StorageSubdir, "MYDIR.HN0010", 6, 0)
	dirEntry(d[5*prodos.BlockSize:], 1, prodos.StorageSeedling, "ZZRC", 7, 1)

	dirHeader(d[6*prodos.BlockSize:], "MYDIR.HN0010", prodos.StorageSubHdr)
	copy(d[7*prodos.BlockSize:], "0")
	return &prodos.Image{Data: d}
}

func TestDtMauxSkipsProdosDirectory(t *testing.T) {
	im := synthDirImage()
	ents, err := im.Walk()
	if err != nil {
		t.Fatalf("Walk: %v", err)
	}
	// Sanity: the walk sees both the directory and the file under C0.
	var sawDir bool
	for _, e := range ents {
		if e.Path == "TMP/DT/C0/MYDIR.HN0010" && e.StorageType == prodos.StorageSubdir {
			sawDir = true
		}
	}
	if !sawDir {
		t.Fatalf("Walk did not return the C0 subdirectory entry: %+v", ents)
	}

	side, err := dtMaux(im, ents, 0)
	if err != nil {
		t.Fatalf("dtMaux errored on a directory entry: %v", err)
	}
	if side.Status != 0 {
		t.Errorf("ZZRC status = %d, want 0", side.Status)
	}
	for n := range side.Files {
		if n == "mydir.hn0010" {
			t.Errorf("directory recorded as a case file: %v", side.Files)
		}
	}
}
