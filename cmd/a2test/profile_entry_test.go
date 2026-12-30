package main

import (
	"encoding/hex"
	"strings"
	"testing"

	"apple2-lab/internal/prof"
)

// First-32-byte vectors from the launched A2-118 builds (msh.bin, awk.bin).
// Both share the 16-byte crt0-lc prologue and diverge at byte 16.
const (
	mshPrefix32 = "4c040800ad8bc0ad8bc0a007b900d0d9e98bd0058810f53052a007b99a8e"
	awkPrefix32 = "4c040800ad8bc0ad8bc0a007b900d0d99687d0058810f53052a007b9c78c"
)

func mustDecode(t *testing.T, h string) []byte {
	t.Helper()
	b, err := hex.DecodeString(h)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

// The 16-byte default collides on the known LC pair (documents the bug).
func TestEntrySignatureCollisionAt16(t *testing.T) {
	msh, awk := mustDecode(t, mshPrefix32), mustDecode(t, awkPrefix32)
	if string(msh[:16]) != string(awk[:16]) {
		t.Fatal("expected shared 16-byte crt0-lc prologue")
	}
	got := entryStart(profTarget{}, &prof.Image{Base: 0x0800, Data: msh})
	want := "entry:0800:4C040800AD8BC0AD8BC0A007B900D0D9"
	if got != want {
		t.Fatalf("default signature = %s, want %s", got, want)
	}
}

// LC targets extend past the prologue; the known pair is distinct at 20.
func TestEntrySignatureLCExtends(t *testing.T) {
	msh, awk := mustDecode(t, mshPrefix32), mustDecode(t, awkPrefix32)
	for _, tc := range []struct {
		name string
		data []byte
		want string
	}{
		{"msh", msh, "entry:0800:4C040800AD8BC0AD8BC0A007B900D0D9E98BD005"},
		{"awk", awk, "entry:0800:4C040800AD8BC0AD8BC0A007B900D0D99687D005"},
	} {
		got := entryStart(profTarget{LC: true}, &prof.Image{Base: 0x0800, Data: tc.data})
		if got != tc.want {
			t.Errorf("%s: got %s, want %s", tc.name, got, tc.want)
		}
	}
	if entryStart(profTarget{LC: true}, &prof.Image{Base: 0x0800, Data: msh}) ==
		entryStart(profTarget{LC: true}, &prof.Image{Base: 0x0800, Data: awk}) {
		t.Error("LC signatures still collide on the known pair")
	}
}

// Short images truncate instead of panicking, LC or not.
func TestEntrySignatureShortImage(t *testing.T) {
	short := []byte{0x4c, 0x04, 0x08, 0x00, 0xad, 0x8b, 0xc0, 0xad, 0xb1, 0xc0}
	for _, lc := range []bool{false, true} {
		got := entryStart(profTarget{LC: lc}, &prof.Image{Base: 0x2000, Data: short})
		if !strings.HasPrefix(got, "entry:2000:4C040800AD8BC0ADB1C0") {
			t.Errorf("lc=%v: got %s", lc, got)
		}
	}
}

// Only the colliding LC cases are registered; everything else keeps 16.
func TestEntrySignatureRegistration(t *testing.T) {
	for _, name := range []string{"maux-awk", "maux-pipe-msh"} {
		tg, ok := profTargets[name]
		if !ok || !tg.LC {
			t.Errorf("%s: want registered LC target", name)
		}
		if tg.Start != "" {
			t.Errorf("%s: LC case must use the automatic entry path, have Start %q", name, tg.Start)
		}
	}
	for _, name := range []string{"maux-bsort", "maux-rgrep-llvm", "maux-rgrep-cc65", "hello-asm", "maux-chello", "maux-vi-edit"} {
		if tg, ok := profTargets[name]; ok && tg.LC {
			t.Errorf("%s: must not be LC-flagged", name)
		}
	}
}
