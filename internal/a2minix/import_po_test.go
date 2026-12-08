package a2minix

import (
	"bytes"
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
			if e.FileType == 0x06 || e.FileType == 0xFF {
				execWant++
				if st.Mode&0o111 == 0 {
					t.Errorf("/%s: BIN/SYS lost the exec bit (mode %04o)", e.Path, st.Mode&0o7777)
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
	// exec-bit count matches the BIN/SYS file count.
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

	if !strings.Contains(log.String(), "dropped aux type $1234") {
		t.Errorf("verbose log missing dropped aux for RC.CONF:\n%s", log.String())
	}
	if !strings.Contains(log.String(), "DIR mode=040755") {
		t.Errorf("verbose log missing a DIR line")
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
