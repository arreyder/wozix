package a2minix

import (
	"bytes"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// findTool locates a required external oracle in PATH plus /sbin,/usr/sbin.
// It FAILS (never skips) when the tool is absent, per A2-542.
func findTool(t *testing.T, name string) string {
	t.Helper()
	if p, err := exec.LookPath(name); err == nil {
		return p
	}
	for _, d := range []string{"/sbin", "/usr/sbin"} {
		p := filepath.Join(d, name)
		if st, err := os.Stat(p); err == nil && !st.IsDir() {
			return p
		}
	}
	t.Fatalf("required oracle %q not found in PATH or /sbin,/usr/sbin (must not be skipped)", name)
	return ""
}

func fsckMinix(t *testing.T, img string) (int, string) {
	t.Helper()
	tool := findTool(t, "fsck.minix")
	out, err := exec.Command(tool, "-f", img).CombinedOutput()
	if err == nil {
		return 0, string(out)
	}
	var ee *exec.ExitError
	if ok := asExit(err, &ee); ok {
		return ee.ExitCode(), string(out)
	}
	t.Fatalf("fsck.minix failed to run: %v\n%s", err, out)
	return -1, string(out)
}

func asExit(err error, target **exec.ExitError) bool {
	if ee, ok := err.(*exec.ExitError); ok {
		*target = ee
		return true
	}
	return false
}

func mkfsMinix(t *testing.T, img string) {
	t.Helper()
	tool := findTool(t, "mkfs.minix")
	out, err := exec.Command(tool, "-2", "-n", "30", img).CombinedOutput()
	if err != nil {
		t.Fatalf("mkfs.minix failed: %v\n%s", err, out)
	}
}

// --- pure unit coverage (no external tools) ---------------------------------

func TestGeometry(t *testing.T) {
	g, err := computeGeometry(1024, 352)
	if err != nil {
		t.Fatal(err)
	}
	if g.imapBlocks != 1 || g.zmapBlocks != 1 || g.inodeBlks != 22 || g.firstdata != 26 {
		t.Fatalf("geometry = %+v, want imap=1 zmap=1 inodeblks=22 firstdata=26", g)
	}
	if _, err := computeGeometry(8, 352); err == nil {
		t.Fatal("tiny volume should not fit metadata")
	}
	if _, err := computeGeometry(1024, 1); err == nil {
		t.Fatal("ninodes<2 should be rejected")
	}
}

func TestNameValidation(t *testing.T) {
	good := []string{"a", "bin", "timesync", strings.Repeat("x", 30)}
	for _, n := range good {
		if !nameOK(n) {
			t.Errorf("nameOK(%q) = false, want true", n)
		}
	}
	bad := []string{"", ".", "..", strings.Repeat("x", 31), "a/b", "a\x00b"}
	for _, n := range bad {
		if nameOK(n) {
			t.Errorf("nameOK(%q) = true, want false", n)
		}
	}
}

func TestDirentName(t *testing.T) {
	var raw [DirEntSize]byte
	copy(raw[2:], "hello")
	if got := direntName(raw[2:]); got != "hello" {
		t.Fatalf("direntName = %q", got)
	}
	long := append([]byte(nil), bytes.Repeat([]byte{'z'}, 30)...)
	if got := direntName(long); got != strings.Repeat("z", 30) {
		t.Fatalf("30-char direntName = %q", got)
	}
}

func TestSplitPath(t *testing.T) {
	if parts, err := splitPath("/bin/sh"); err != nil || strings.Join(parts, ",") != "bin,sh" {
		t.Fatalf("splitPath(/bin/sh) = %v, %v", parts, err)
	}
	if parts, err := splitPath("/"); err != nil || parts != nil {
		t.Fatalf("splitPath(/) = %v, %v", parts, err)
	}
	for _, p := range []string{"/a/../b", "/a//b", "/a/./b"} {
		if _, err := splitPath(p); err == nil {
			t.Errorf("splitPath(%q) should fail", p)
		}
	}
}

// --- forward oracle: our mkfs -> our fsck AND fsck.minix ---------------------

func TestForwardOracle(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "fw.img")
	if err := Mkfs(img, MkfsOptions{Inodes: 352, Zones: 1024}); err != nil {
		t.Fatal(err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	for _, d := range []string{"/bin", "/etc", "/usr", "/tmp"} {
		if err := fs.Mkdir(d, 0o755); err != nil {
			t.Fatalf("Mkdir(%s): %v", d, err)
		}
	}
	cases := map[string][]byte{
		"/bin/small":                      []byte("hello world\n"),
		"/bin/empty":                      {},
		"/etc/rc.conf":                    bytes.Repeat([]byte("k=v\n"), 900),             // 3600 B
		"/usr/big":                        bytes.Repeat([]byte("0123456789abcdef"), 1024), // 16 KiB -> single-indirect
		"/tmp/" + strings.Repeat("q", 30): []byte("thirty"),                               // 30-char name (limit)
	}
	for p, data := range cases {
		if err := fs.WriteFile(p, data, 0o644); err != nil {
			t.Fatalf("WriteFile(%s): %v", p, err)
		}
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("a2minix Fsck on fresh image: %v", err)
	}
	// verify the single-indirect file round-trips
	got, err := fs.Cat("/usr/big")
	if err != nil || !bytes.Equal(got, cases["/usr/big"]) {
		t.Fatalf("Cat(/usr/big) mismatch: err=%v len=%d", err, len(got))
	}
	if got, _ := fs.Cat("/bin/empty"); len(got) != 0 {
		t.Fatalf("empty file has %d bytes", len(got))
	}
	if err := fs.Close(); err != nil {
		t.Fatal(err)
	}
	if rc, out := fsckMinix(t, img); rc != 0 {
		t.Fatalf("fsck.minix rejected our image: rc=%d\n%s", rc, out)
	}
}

func TestForwardOracleSingleIndirectIsUsed(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "si.img")
	if err := Mkfs(img, MkfsOptions{Inodes: 352, Zones: 1024}); err != nil {
		t.Fatal(err)
	}
	fs, _ := Open(img)
	data := bytes.Repeat([]byte{0xAB}, 16*1024) // 16 zones > 7 direct
	if err := fs.WriteFile("/big", data, 0o644); err != nil {
		t.Fatal(err)
	}
	ino, in, err := fs.resolve("/big")
	if err != nil {
		t.Fatal(err)
	}
	if in.Zone[7] == 0 {
		t.Fatalf("16 KiB file did not allocate single-indirect (inode %d zone[7]=0)", ino)
	}
	if got, _ := fs.Cat("/big"); !bytes.Equal(got, data) {
		t.Fatalf("round-trip mismatch len=%d", len(got))
	}
	fs.Close()
	if rc, out := fsckMinix(t, img); rc != 0 {
		t.Fatalf("fsck.minix rc=%d\n%s", rc, out)
	}
}

// --- reverse oracle: real mkfs.minix -> our Open/Ls/Stat/Fsck ----------------

func TestReverseOracle(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "rev.img")
	// mkfs.minix wants a pre-sized regular file.
	f, err := os.Create(img)
	if err != nil {
		t.Fatal(err)
	}
	if err := f.Truncate(1024 * 1024); err != nil {
		t.Fatal(err)
	}
	f.Close()
	mkfsMinix(t, img)

	fs, err := Open(img)
	if err != nil {
		t.Fatalf("Open(mkfs.minix image): %v", err)
	}
	defer fs.Close()
	zones, inodes, first := fs.Geometry()
	if zones != 1024 || inodes != 352 || first != 26 {
		t.Fatalf("geometry from mkfs.minix: zones=%d inodes=%d first=%d", zones, inodes, first)
	}
	if _, err := fs.Ls("/"); err != nil {
		t.Fatalf("Ls(/): %v", err)
	}
	st, err := fs.Stat("/")
	if err != nil || !st.IsDir {
		t.Fatalf("Stat(/): %v isDir=%v", err, st.IsDir)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck(mkfs.minix image): %v", err)
	}
}

// --- negative corruption oracle: both fscks must reject ----------------------

func TestNegativeCorruption(t *testing.T) {
	type corruption struct {
		name string
		do   func(t *testing.T, img string)
	}
	corruptions := []corruption{
		{"bad-magic", func(t *testing.T, img string) {
			b := make([]byte, 2)
			f, _ := os.OpenFile(img, os.O_RDWR, 0)
			defer f.Close()
			f.ReadAt(b, SuperblockOffset+16)
			b[0] &^= 0x78 // clear magic low nibble region
			b[1] = 0x00
			f.WriteAt(b, SuperblockOffset+16)
		}},
		{"double-allocated-zone", func(t *testing.T, img string) {
			fs, err := Open(img)
			if err != nil {
				t.Fatal(err)
			}
			ino1, _, err := fs.resolve("/a")
			if err != nil {
				t.Fatal(err)
			}
			ino2, _, err := fs.resolve("/b")
			if err != nil {
				t.Fatal(err)
			}
			in1, _ := fs.readInode(ino1)
			in2, _ := fs.readInode(ino2)
			in2.Zone[0] = in1.Zone[0]
			if err := fs.writeInode(ino2, in2); err != nil {
				t.Fatal(err)
			}
			fs.Close()
		}},
		{"missing-imap-bit", func(t *testing.T, img string) {
			fs, err := Open(img)
			if err != nil {
				t.Fatal(err)
			}
			ino, _, err := fs.resolve("/a")
			if err != nil {
				t.Fatal(err)
			}
			clearBit(fs.imap, ino)
			fs.flushMeta()
			fs.Close()
		}},
		{"wrong-nlinks", func(t *testing.T, img string) {
			fs, err := Open(img)
			if err != nil {
				t.Fatal(err)
			}
			root, _ := fs.readInode(RootIno)
			root.Nlinks = 1
			fs.writeInode(RootIno, root)
			fs.Close()
		}},
	}
	for _, c := range corruptions {
		t.Run(c.name, func(t *testing.T) {
			img := filepath.Join(t.TempDir(), c.name+".img")
			if err := Mkfs(img, MkfsOptions{Inodes: 352, Zones: 1024}); err != nil {
				t.Fatal(err)
			}
			fs, _ := Open(img)
			if err := fs.WriteFile("/a", []byte("aaa"), 0o644); err != nil {
				t.Fatal(err)
			}
			if err := fs.WriteFile("/b", []byte("bbb"), 0o644); err != nil {
				t.Fatal(err)
			}
			fs.Close()
			if rc, out := fsckMinix(t, img); rc != 0 {
				t.Fatalf("baseline image already dirty: rc=%d\n%s", rc, out)
			}
			c.do(t, img)

			fs2, err := Open(img)
			if err != nil {
				// bad-magic corruption legitimately prevents Open; treat as detected.
				if c.name != "bad-magic" {
					t.Fatalf("Open after %s: %v", c.name, err)
				}
			} else {
				if ferr := fs2.Fsck(); ferr == nil {
					t.Errorf("a2minix Fsck accepted %s corruption", c.name)
				}
				fs2.Close()
			}
			if rc, _ := fsckMinix(t, img); rc == 0 {
				t.Errorf("fsck.minix accepted %s corruption", c.name)
			}
		})
	}
}

func TestRoundTripMkdirRejectsDuplicatesAndBadNames(t *testing.T) {
	img := filepath.Join(t.TempDir(), "dupes.img")
	if err := Mkfs(img, MkfsOptions{Inodes: 64, Zones: 256}); err != nil {
		t.Fatal(err)
	}
	fs, _ := Open(img)
	defer fs.Close()
	if err := fs.Mkdir("/bin", 0o755); err != nil {
		t.Fatal(err)
	}
	if err := fs.Mkdir("/bin", 0o755); err == nil {
		t.Error("duplicate Mkdir should fail")
	}
	if err := fs.Mkdir("/"+strings.Repeat("z", 31), 0o755); err == nil {
		t.Error("31-char name should fail")
	}
	if err := fs.Mkdir("/a/../b", 0o755); err == nil {
		t.Error("traversal path should fail")
	}
	if err := fs.WriteFile("/bin/tool", []byte("x"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := fs.WriteFile("/bin/tool", []byte("y"), 0o644); err == nil {
		t.Error("duplicate WriteFile should fail")
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck after mkdir/write: %v", err)
	}
}

func TestImport(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "imp.img")
	if err := Mkfs(img, MkfsOptions{Inodes: 200, Zones: 512}); err != nil {
		t.Fatal(err)
	}
	host := filepath.Join(dir, "host.bin")
	os.WriteFile(host, []byte("payload"), 0o644)
	manifest := filepath.Join(dir, "manifest.txt")
	content := fmt.Sprintf("# comment\n%s /bin/prog 0755 0x2000\n\n%s /etc/empty 0644\n", host, host)
	os.WriteFile(manifest, []byte(content), 0o644)

	fs, _ := Open(img)
	var log bytes.Buffer
	if err := fs.Import(manifest, &log); err != nil {
		t.Fatalf("Import: %v", err)
	}
	// A2-590: the manifest aux_type lands verbatim in the inode gid.
	if !strings.Contains(log.String(), "aux $2000") {
		t.Errorf("verbose import did not log the stored aux:\n%s", log.String())
	}
	if st, err := fs.Stat("/bin/prog"); err != nil || st.Gid != 0x2000 {
		t.Errorf("Stat(/bin/prog).Gid = %#x, %v (want 0x2000)", st.Gid, err)
	}
	if st, err := fs.Stat("/etc/empty"); err != nil || st.Gid != 0 {
		t.Errorf("Stat(/etc/empty).Gid = %#x, %v (want 0)", st.Gid, err)
	}
	if got, err := fs.Cat("/bin/prog"); err != nil || string(got) != "payload" {
		t.Fatalf("Cat(/bin/prog) = %q, %v", got, err)
	}
	if st, err := fs.Stat("/bin/prog"); err != nil || st.Mode&S_IFMT != S_IFREG {
		t.Fatalf("Stat(/bin/prog): %v %+v", err, st)
	}
	fs.Close()
	if rc, out := fsckMinix(t, img); rc != 0 {
		t.Fatalf("fsck.minix after import rc=%d\n%s", rc, out)
	}
}

// malformed manifest must fail closed
func TestImportMalformed(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "bad.img")
	Mkfs(img, MkfsOptions{Inodes: 64, Zones: 256})
	manifest := filepath.Join(dir, "m.txt")
	os.WriteFile(manifest, []byte("only-two-fields 0644\n"), 0o644)
	fs, _ := Open(img)
	defer fs.Close()
	if err := fs.Import(manifest, nil); err == nil {
		t.Fatal("malformed manifest should fail")
	}
}

// TestImportExecWithoutAux (A2-593 4.1 / A2-595): a manifest line whose mode has
// an x-bit but no aux_type must fail and name the line; an x-bit line with an
// explicit aux, and a non-exec line without aux, both import.
func TestImportExecWithoutAux(t *testing.T) {
	dir := t.TempDir()
	host := filepath.Join(dir, "h")
	if err := os.WriteFile(host, []byte("x"), 0o644); err != nil {
		t.Fatal(err)
	}

	// line 1 comment, line 2 non-exec ok, line 3 the offender
	img := filepath.Join(dir, "a.img")
	if err := Mkfs(img, MkfsOptions{Inodes: 64, Zones: 128}); err != nil {
		t.Fatal(err)
	}
	man := filepath.Join(dir, "a.manifest")
	content := fmt.Sprintf("# c\n%s /ok 0644\n%s /bad 0755\n", host, host)
	if err := os.WriteFile(man, []byte(content), 0o644); err != nil {
		t.Fatal(err)
	}
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	err = fs.Import(man, nil)
	fs.Close()
	if err == nil {
		t.Fatal("an x-bit mode with no aux_type must fail")
	}
	if !strings.Contains(err.Error(), ":3:") {
		t.Errorf("the error must name line 3, got: %v", err)
	}
	if !strings.Contains(err.Error(), "x-bit but no aux_type") {
		t.Errorf("the error must explain the x-bit/aux rule, got: %v", err)
	}

	// the accepted forms
	img2 := filepath.Join(dir, "b.img")
	if err := Mkfs(img2, MkfsOptions{Inodes: 64, Zones: 128}); err != nil {
		t.Fatal(err)
	}
	man2 := filepath.Join(dir, "b.manifest")
	content2 := fmt.Sprintf("%s /run 0755 $2000\n%s /data 0644\n%s /txt 0644 $1234\n", host, host, host)
	if err := os.WriteFile(man2, []byte(content2), 0o644); err != nil {
		t.Fatal(err)
	}
	fs2, err := Open(img2)
	if err != nil {
		t.Fatal(err)
	}
	if err := fs2.Import(man2, nil); err != nil {
		t.Fatalf("Import: %v", err)
	}
	for p, want := range map[string]uint16{"/run": 0x2000, "/data": 0, "/txt": 0x1234} {
		st, err := fs2.Stat(p)
		if err != nil {
			t.Fatalf("Stat(%s): %v", p, err)
		}
		if st.Gid != want {
			t.Errorf("%s gid=$%04X, want $%04X", p, st.Gid, want)
		}
	}
	fs2.Close()
	if rc, out := fsckMinix(t, img2); rc != 0 {
		t.Fatalf("fsck.minix after the accepted imports rc=%d\n%s", rc, out)
	}
}
