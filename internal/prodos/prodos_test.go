package prodos

import (
	"encoding/binary"
	"testing"
	"time"
)

// synth builds a minimal 16-block volume: volume dir in block 2 with one
// SYS file and one subdirectory (key block 6) containing one TXT file.
func synth() *Image {
	d := make([]byte, 16*BlockSize)
	vd := d[2*BlockSize:]
	hdr := vd[4:]
	hdr[0] = StorageVolHdr<<4 | 4
	copy(hdr[1:], "TEST")
	hdr[0x1F], hdr[0x20] = 0x27, 0x0D
	binary.LittleEndian.PutUint16(hdr[0x25:], 16)
	copy(hdr[0x18:], []byte{1, 2, 3, 4}) // non-zero creation stamp

	f := vd[4+0x27:]
	f[0] = StorageSeedling<<4 | 12
	copy(f[1:], "HELLO.SYSTEM")
	f[0x10] = 0xFF
	binary.LittleEndian.PutUint16(f[0x11:], 7)
	binary.LittleEndian.PutUint16(f[0x13:], 1)
	f[0x15] = 130
	binary.LittleEndian.PutUint16(f[0x1F:], 0x2000)
	copy(f[0x18:], []byte{9, 9, 9, 9})
	copy(f[0x21:], []byte{9, 9, 9, 9})

	s := vd[4+2*0x27:]
	s[0] = StorageSubdir<<4 | 3
	copy(s[1:], "SUB")
	s[0x10] = 0x0F
	binary.LittleEndian.PutUint16(s[0x11:], 6)

	sd := d[6*BlockSize:]
	sh := sd[4:]
	sh[0] = StorageSubHdr<<4 | 3
	copy(sh[1:], "SUB")
	sh[0x1F], sh[0x20] = 0x27, 0x0D
	t := sd[4+0x27:]
	t[0] = StorageSeedling<<4 | 5
	copy(t[1:], "NOTES")
	t[0x10] = 0x04
	return &Image{Data: d}
}

func TestWalk(t *testing.T) {
	im := synth()
	v, err := im.VolumeName()
	if err != nil || v != "TEST" {
		t.Fatalf("volume %q %v", v, err)
	}
	es, err := im.Walk()
	if err != nil {
		t.Fatal(err)
	}
	want := []string{"HELLO.SYSTEM", "SUB", "SUB/NOTES"}
	if len(es) != len(want) {
		t.Fatalf("got %d entries: %+v", len(es), es)
	}
	for i, w := range want {
		if es[i].Path != w {
			t.Errorf("entry %d = %q want %q", i, es[i].Path, w)
		}
	}
	if es[0].AuxType != 0x2000 || es[0].EOF != 130 || FileTypeName(es[0].FileType) != "SYS" {
		t.Errorf("bad HELLO entry %+v", es[0])
	}
}

func TestNormalizeIsIdempotentAndComplete(t *testing.T) {
	a, b := synth(), synth()
	copy(b.Data[2*BlockSize+4+0x27+0x18:], []byte{7, 7, 7, 7}) // different stamp
	ts := time.Date(2026, 1, 2, 3, 4, 0, 0, time.UTC)
	na, err := a.Normalize(ts)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := b.Normalize(ts); err != nil {
		t.Fatal(err)
	}
	// vol hdr(1) + HELLO(2) + SUB entry(2) + SUB hdr(1) + NOTES(2)
	if na != 8 {
		t.Fatalf("rewrote %d fields, want 8", na)
	}
	if string(a.Data) != string(b.Data) {
		t.Fatal("normalized images differ")
	}
	es, _ := a.Walk()
	if !es[0].Created.Equal(ts) || !es[2].Modified.Equal(ts) {
		t.Fatalf("timestamps not applied: %v %v", es[0].Created, es[2].Modified)
	}
}

func TestDateRoundTrip(t *testing.T) {
	for _, ts := range []time.Time{
		time.Date(1986, 9, 15, 13, 45, 0, 0, time.UTC),
		time.Date(2026, 11, 29, 23, 59, 0, 0, time.UTC),
	} {
		b := EncodeDateTime(ts)
		if got := DecodeDateTime(b[:]); !got.Equal(ts) {
			t.Errorf("%v -> %v", ts, got)
		}
	}
}
