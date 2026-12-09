package a2minix

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"apple2-lab/internal/prodos"
)

// buildSyntheticPO writes a real ProDOS .po using the A2-548 generator.
func buildSyntheticPO(t *testing.T, dir string) string {
	t.Helper()
	py, err := exec.LookPath("python3")
	if err != nil {
		t.Fatalf("python3 not found (needed for mkprodos_test_image.py): %v", err)
	}
	script := filepath.Join("..", "..", "scripts", "mkprodos_test_image.py")
	if _, err := os.Stat(script); err != nil {
		t.Fatalf("mkprodos_test_image.py not found at %s: %v", script, err)
	}
	po := filepath.Join(dir, "test.po")
	out, err := exec.Command(py, script, po).CombinedOutput()
	if err != nil {
		t.Fatalf("mkprodos_test_image.py: %v\n%s", err, out)
	}
	return po
}

// patchEntryBytes sets an entry's aux type and/or mod date, located by name.
func patchEntry(t *testing.T, po, name string, aux *uint16, modUnix *int64) {
	t.Helper()
	data, err := os.ReadFile(po)
	if err != nil {
		t.Fatal(err)
	}
	i := bytes.Index(data, []byte(name))
	if i < 0 {
		t.Fatalf("entry %q not found in %s", name, po)
	}
	entry := i - 1 // ProDOS: byte 0 = storage/namelen, name at +1
	if aux != nil {
		data[entry+0x1F] = byte(*aux)
		data[entry+0x20] = byte(*aux >> 8)
	}
	if modUnix != nil {
		tm := time.Unix(*modUnix, 0).UTC()
		d := uint16((tm.Year()-1900)<<9 | int(tm.Month())<<5 | tm.Day())
		tv := uint16(tm.Hour()<<8 | tm.Minute())
		data[entry+0x21] = byte(d)
		data[entry+0x22] = byte(d >> 8)
		data[entry+0x23] = byte(tv)
		data[entry+0x24] = byte(tv >> 8)
	}
	if err := os.WriteFile(po, data, 0o644); err != nil {
		t.Fatal(err)
	}
}

func TestImportPORoundTrip(t *testing.T) {
	dir := t.TempDir()
	po := buildSyntheticPO(t, dir)
	// A non-exec aux type on a TXT file, and a known mod date on the BIN.
	aux := uint16(0x1234)
	patchEntry(t, po, "RC.CONF", &aux, nil)
	mod := time.Date(2026, 12, 7, 12, 0, 0, 0, time.UTC).Unix()
	patchEntry(t, po, "HELLO", nil, &mod)

	img := filepath.Join(dir, "out.minix")
	var log bytes.Buffer
	if err := ImportPO(po, img, POImportOptions{Verbose: &log}); err != nil {
		t.Fatalf("ImportPO: %v", err)
	}

	// The ProDOS source of truth.
	pdata, err := os.ReadFile(po)
	if err != nil {
		t.Fatal(err)
	}
	im := &prodos.Image{Data: pdata}
	entries, err := im.Walk()
	if err != nil {
		t.Fatal(err)
	}

	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck: %v", err)
	}

	execWant := 0
	for _, e := range entries {
		switch e.StorageType {
		case prodos.StorageSubdir:
			st, err := fs.Stat("/" + e.Path)
			if err != nil {
				t.Fatalf("Stat(/%s): %v", e.Path, err)
			}
			if !st.IsDir || st.Mode&0o7777 != 0o755 {
				t.Errorf("/%s: mode %04o isDir=%v, want dir 0755", e.Path, st.Mode&0o7777, st.IsDir)
			}
		case prodos.StorageSeedling, prodos.StorageSapling, prodos.StorageTree:
			want, err := im.ReadFile(e)
			if err != nil {
				t.Fatalf("ReadFile(/%s): %v", e.Path, err)
			}
			got, err := fs.Cat("/" + e.Path)
			if err != nil {
				t.Fatalf("Cat(/%s): %v", e.Path, err)
			}
			if !bytes.Equal(got, want) {
				t.Errorf("/%s: %d bytes != ProDOS %d bytes", e.Path, len(got), len(want))
			}
			st, err := fs.Stat("/" + e.Path)
			if err != nil {
				t.Fatalf("Stat(/%s): %v", e.Path, err)
			}
			if e.FileType == 0x06 {
				execWant++
				if st.Mode&0o111 == 0 {
					t.Errorf("/%s: BIN lost the exec bit (mode %04o)", e.Path, st.Mode&0o7777)
				}
			} else if st.Mode&0o7777 != 0o644 {
				t.Errorf("/%s: mode %04o, want 0644", e.Path, st.Mode&0o7777)
			}
		}
	}

	// mode specifics: BIN -> 0755, TXT -> 0644.
	if st, _ := fs.Stat("/HELLO"); st.Mode&0o7777 != 0o755 {
		t.Errorf("/HELLO mode %04o, want 0755", st.Mode&0o7777)
	}
	if st, _ := fs.Stat("/ETC/RC.CONF"); st.Mode&0o7777 != 0o644 {
		t.Errorf("/ETC/RC.CONF mode %04o, want 0644", st.Mode&0o7777)
	}
	// mtime mapping: HELLO's ProDOS mod date -> inode mtime.
	if st, _ := fs.Stat("/HELLO"); st.Mtime != uint32(mod) {
		t.Errorf("/HELLO mtime %d, want %d", st.Mtime, uint32(mod))
	}
	// exec-bit count matches the BIN file count (SYS $FF is 0644, A2-729).
	execGot := 0
	for _, e := range entries {
		if e.StorageType == prodos.StorageSubdir {
			continue
		}
		if st, err := fs.Stat("/" + e.Path); err == nil && st.Mode&0o111 != 0 {
			execGot++
		}
	}
	if execGot != execWant {
		t.Errorf("exec-bit count %d != BIN/SYS count %d", execGot, execWant)
	}

	// A2-590: the ProDOS aux type is stored verbatim in gid, not dropped.
	if !strings.Contains(log.String(), "stored aux $1234 (gid)") {
		t.Errorf("verbose log missing stored aux for RC.CONF:\n%s", log.String())
	}
	if st, err := fs.Stat("/ETC/RC.CONF"); err != nil || st.Gid != 0x1234 {
		t.Errorf("Stat(/ETC/RC.CONF).Gid = %#x, %v (want 0x1234)", st.Gid, err)
	}
	if !strings.Contains(log.String(), "DIR mode=040755") {
		t.Errorf("verbose log missing a DIR line")
	}
}

// TestImportPOSysModeNotExec is the A2-729 / A2-575-contract regression:
// BIN $06 -> 0755 (P13 $0800 loader), SYS $FF -> 0644 (a $2000 ProDOS
// launcher must never carry the Minix x-bit, or P13 cold-spawn would load
// it at $0800).
func TestImportPOSysModeNotExec(t *testing.T) {
	t.Parallel()
	dir := t.TempDir()
	po := buildSyntheticPO(t, dir)
	patchType(t, po, "BIG.BIN", 0xFF) // retag BIG.BIN as SYS $FF

	img := filepath.Join(dir, "sysmode.minix")
	if err := ImportPO(po, img, POImportOptions{}); err != nil {
		t.Fatalf("ImportPO: %v", err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	if st, err := fs.Stat("/BIN/BIG.BIN"); err != nil {
		t.Fatalf("Stat SYS: %v", err)
	} else if st.Mode&0o7777 != 0o644 {
		t.Errorf("SYS $FF mode %04o, want 0644 (no exec bit)", st.Mode&0o7777)
	}
	if st, err := fs.Stat("/HELLO"); err != nil {
		t.Fatalf("Stat BIN: %v", err)
	} else if st.Mode&0o7777 != 0o755 {
		t.Errorf("BIN $06 mode %04o, want 0755", st.Mode&0o7777)
	}
}

// TestImportPOLowercase (A2-729): --lowercase folds ProDOS uppercase paths
// to Minix lowercase (BIN/HTTPGET -> /bin/httpget); modes and bytes are
// unchanged, and the uppercase spelling no longer resolves.
func TestImportPOLowercase(t *testing.T) {
	t.Parallel()
	dir := t.TempDir()
	po := buildSyntheticPO(t, dir)

	img := filepath.Join(dir, "lower.minix")
	if err := ImportPO(po, img, POImportOptions{Lowercase: true}); err != nil {
		t.Fatalf("ImportPO(lowercase): %v", err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	for path, wantMode := range map[string]uint16{
		"/hello":       0o755, // BIN $06
		"/bin/big.bin": 0o755, // BIN $06
		"/bin/mid.bin": 0o755, // BIN $06
		"/etc/rc.conf": 0o644, // TXT $04
		"/usr/log":     0o755, // directory
	} {
		st, err := fs.Stat(path)
		if err != nil {
			t.Errorf("Stat(%s): %v", path, err)
			continue
		}
		if st.Mode&0o7777 != wantMode {
			t.Errorf("%s mode %04o, want %04o", path, st.Mode&0o7777, wantMode)
		}
	}
	if _, err := fs.Stat("/HELLO"); err == nil {
		t.Error("uppercase /HELLO still resolves after lowercase folding")
	}
	// Bytes survive the fold byte-exact.
	pdata, err := os.ReadFile(po)
	if err != nil {
		t.Fatal(err)
	}
	im := &prodos.Image{Data: pdata}
	entries, err := im.Walk()
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range entries {
		if e.StorageType == prodos.StorageSubdir {
			continue
		}
		want, err := im.ReadFile(e)
		if err != nil {
			t.Fatal(err)
		}
		got, err := fs.Cat("/" + strings.ToLower(e.Path))
		if err != nil {
			t.Fatalf("Cat folded %s: %v", e.Path, err)
		}
		if !bytes.Equal(got, want) {
			t.Errorf("/%s folded bytes differ", e.Path)
		}
	}
}

// TestImportPOLowercaseCollision (A2-729): folding must fail closed when
// two entries differ only by case. Renames BIN/MID.BIN's stored name to
// "big.bin" (same 7-byte length) beside BIN/BIG.BIN; the folded paths
// collide, so ImportPO errors before Mkfs and writes no image.
func TestImportPOLowercaseCollision(t *testing.T) {
	t.Parallel()
	dir := t.TempDir()
	po := buildSyntheticPO(t, dir)
	data, err := os.ReadFile(po)
	if err != nil {
		t.Fatal(err)
	}
	i := bytes.Index(data, []byte("MID.BIN"))
	if i < 0 {
		t.Fatal("MID.BIN entry not found")
	}
	copy(data[i:i+7], []byte("big.bin"))
	if err := os.WriteFile(po, data, 0o644); err != nil {
		t.Fatal(err)
	}

	img := filepath.Join(dir, "collide.minix")
	err = ImportPO(po, img, POImportOptions{Lowercase: true})
	if err == nil {
		t.Fatal("lowercase import of a colliding volume succeeded, want error")
	}
	if !strings.Contains(err.Error(), "collision") {
		t.Errorf("error %q does not name the collision", err)
	}
	if _, err := os.Stat(img); !os.IsNotExist(err) {
		t.Errorf("image %s exists after a rejected import (err=%v)", img, err)
	}
}

func TestImportPORejectsLongName(t *testing.T) {
	if err := poMinixName(strings.Repeat("A", 31)); err == nil {
		t.Fatal("31-char name should be rejected")
	}
	if err := poMinixName(strings.Repeat("A", 30)); err != nil {
		t.Fatalf("30-char name should be accepted: %v", err)
	}
	if err := poMinixName(""); err == nil {
		t.Fatal("empty name should be rejected")
	}
}

func TestImportPOAutoGeometry(t *testing.T) {
	dir := t.TempDir()
	po := buildSyntheticPO(t, dir)
	img := filepath.Join(dir, "out.minix")
	if err := ImportPO(po, img, POImportOptions{}); err != nil {
		t.Fatalf("ImportPO: %v", err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	zones, inodes, first := fs.Geometry()
	if zones < 16 || inodes < 2 || first == 0 {
		t.Fatalf("auto geometry zones=%d inodes=%d firstdata=%d", zones, inodes, first)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck(auto): %v", err)
	}
}

// TestImportPOFreePct (A2-577): auto-sizing reserves at least FreePct% of the
// image's zones and inodes for a writable root, and a larger FreePct yields a
// larger image. Default (zero value) is DefaultFreePct.
func TestImportPOFreePct(t *testing.T) {
	dir := t.TempDir()
	po := buildSyntheticPO(t, dir)
	type geom struct{ zones, inodes, freeZ, freeI uint32 }
	importAt := func(pct int) geom {
		img := filepath.Join(dir, fmt.Sprintf("f%d.minix", pct))
		if err := ImportPO(po, img, POImportOptions{FreePct: pct}); err != nil {
			t.Fatalf("ImportPO(free-pct=%d): %v", pct, err)
		}
		fs, err := Open(img)
		if err != nil {
			t.Fatal(err)
		}
		defer fs.Close()
		if err := fs.Fsck(); err != nil {
			t.Fatalf("Fsck(free-pct=%d): %v", pct, err)
		}
		z, i, _ := fs.Geometry()
		_, fz, _, fi := fs.Usage()
		return geom{z, i, fz, fi}
	}
	g10 := importAt(10)
	g40 := importAt(40)
	gdef := importAt(0) // zero value -> DefaultFreePct (25)

	if g40.zones <= g10.zones || g40.inodes < g10.inodes {
		t.Errorf("free-pct 40 not larger than 10: z10=%d i10=%d z40=%d i40=%d",
			g10.zones, g10.inodes, g40.zones, g40.inodes)
	}
	for _, c := range []struct {
		name string
		g    geom
		pct  uint32
	}{{"10", g10, 10}, {"25/default", gdef, DefaultFreePct}, {"40", g40, 40}} {
		if c.g.freeZ*100 < c.g.zones*c.pct {
			t.Errorf("free-pct %s: free zones %d < %d%% of %d", c.name, c.g.freeZ, c.pct, c.g.zones)
		}
		if c.g.freeI*100 < c.g.inodes*c.pct {
			t.Errorf("free-pct %s: free inodes %d < %d%% of %d", c.name, c.g.freeI, c.pct, c.g.inodes)
		}
	}
	// Out-of-range reservations are rejected.
	for _, bad := range []int{-1, 100} {
		if err := ImportPO(po, filepath.Join(dir, "bad.minix"), POImportOptions{FreePct: bad}); err == nil {
			t.Errorf("FreePct %d should be rejected", bad)
		}
	}
}

// TestImportPOFreePctExplicitWins (A2-577): an explicit Inodes/Zones overrides
// the free-space reservation.
func TestImportPOFreePctExplicitWins(t *testing.T) {
	dir := t.TempDir()
	po := buildSyntheticPO(t, dir)
	img := filepath.Join(dir, "explicit.minix")
	if err := ImportPO(po, img, POImportOptions{Inodes: 64, Zones: 256, FreePct: 40}); err != nil {
		t.Fatalf("ImportPO: %v", err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	z, i, _ := fs.Geometry()
	if z != 256 || i != 64 {
		t.Errorf("explicit geometry ignored: zones=%d inodes=%d, want 256/64", z, i)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck: %v", err)
	}
}

// patchType sets an entry's ProDOS file type, located by name.
func patchType(t *testing.T, po, name string, ftype byte) {
	t.Helper()
	data, err := os.ReadFile(po)
	if err != nil {
		t.Fatal(err)
	}
	i := bytes.Index(data, []byte(name))
	if i < 0 {
		t.Fatalf("entry %q not found in %s", name, po)
	}
	data[i-1+0x10] = ftype
	if err := os.WriteFile(po, data, 0o644); err != nil {
		t.Fatal(err)
	}
}

// TestImportPOStoresAuxInGid (A2-590): the ProDOS aux type is stored verbatim
// in the inode gid for every file, whatever its type, and entries with aux 0
// (including directories) keep gid 0.
func TestImportPOStoresAuxInGid(t *testing.T) {
	dir := t.TempDir()
	po := buildSyntheticPO(t, dir)
	binAux := uint16(0xD400) // BIN with a non-default load address
	sysAux := uint16(0x2000) // SYS
	txtAux := uint16(0x1234) // TXT with a non-zero aux
	patchEntry(t, po, "HELLO", &binAux, nil)
	patchEntry(t, po, "BIG.BIN", &sysAux, nil)
	patchType(t, po, "BIG.BIN", 0xFF)
	patchEntry(t, po, "RC.CONF", &txtAux, nil)

	img := filepath.Join(dir, "aux.minix")
	var log bytes.Buffer
	if err := ImportPO(po, img, POImportOptions{Verbose: &log}); err != nil {
		t.Fatalf("ImportPO: %v", err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck: %v", err)
	}
	for path, want := range map[string]uint16{
		"/HELLO":       0xD400,
		"/BIN/BIG.BIN": 0x2000,
		"/ETC/RC.CONF": 0x1234,
		"/":            0, // a directory whose ProDOS aux is 0
		"/BIN":         0,
	} {
		st, err := fs.Stat(path)
		if err != nil {
			t.Fatalf("Stat(%s): %v", path, err)
		}
		if st.Gid != want {
			t.Errorf("%s gid=$%04X, want $%04X", path, st.Gid, want)
		}
	}
	if !strings.Contains(log.String(), "stored aux $D400 (gid)") {
		t.Errorf("verbose log missing the stored-aux line:\n%s", log.String())
	}
	if strings.Contains(log.String(), "dropped aux") {
		t.Errorf("verbose log still reports a dropped aux:\n%s", log.String())
	}
}

// TestMkfsFreshInodeGidZero (A2-590): a fresh image's inodes carry gid 0 on
// disk, and natively created files/directories keep it 0.
func TestMkfsFreshInodeGidZero(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "fresh.minix")
	if err := Mkfs(img, MkfsOptions{Inodes: 32, Zones: 64}); err != nil {
		t.Fatalf("Mkfs: %v", err)
	}
	// raw on-disk gid of inode 1 (offset 6 of the 64-byte inode)
	raw, err := os.ReadFile(img)
	if err != nil {
		t.Fatal(err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	off := fs.g.inodeOffset(RootIno)
	if got := binary.LittleEndian.Uint16(raw[off+6:]); got != 0 {
		t.Errorf("raw root inode gid=$%04X, want $0000", got)
	}
	if st, err := fs.Stat("/"); err != nil || st.Gid != 0 {
		t.Errorf("Stat(/).Gid = %#x, %v (want 0)", st.Gid, err)
	}
	if err := fs.Mkdir("/d", 0o755); err != nil {
		t.Fatal(err)
	}
	if err := fs.WriteFile("/f", []byte("x"), 0o644); err != nil {
		t.Fatal(err)
	}
	for _, p := range []string{"/d", "/f"} {
		if st, err := fs.Stat(p); err != nil || st.Gid != 0 {
			t.Errorf("Stat(%s).Gid = %#x, %v (want 0)", p, st.Gid, err)
		}
	}
	fs.Close()
	if rc, out := fsckMinix(t, img); rc != 0 {
		t.Fatalf("fsck.minix rc=%d\n%s", rc, out)
	}
}
