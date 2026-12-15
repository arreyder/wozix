package a2minix

import (
	"crypto/sha256"
	"encoding/hex"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"
)

// A2-1191: populate stages a host tree deterministically. These tests pin the
// contract the image builders rely on: sorted single-pass allocation, host
// mode/exec-aux mapping, fixed meta, symlinks, fail-closed preflight.

func imageSHA(t *testing.T, path string) string {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

// chmodRaw sets POSIX bits including setuid/setgid/sticky, which os.FileMode
// spells with high bits rather than 0o4000/0o2000/0o1000.
func chmodRaw(t *testing.T, path string, mode uint32) {
	t.Helper()
	m := os.FileMode(mode & 0o777)
	if mode&0o4000 != 0 {
		m |= os.ModeSetuid
	}
	if mode&0o2000 != 0 {
		m |= os.ModeSetgid
	}
	if mode&0o1000 != 0 {
		m |= os.ModeSticky
	}
	if err := os.Chmod(path, m); err != nil {
		t.Fatal(err)
	}
}

func writeTreeFile(t *testing.T, root, rel string, data []byte, mode uint32) string {
	t.Helper()
	p := filepath.Join(root, rel)
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(p, data, 0o644); err != nil {
		t.Fatal(err)
	}
	chmodRaw(t, p, mode)
	return p
}

func statT(t *testing.T, fs *FS, path string) InodeInfo {
	t.Helper()
	info, err := fs.Stat(path)
	if err != nil {
		t.Fatalf("Stat(%s): %v", path, err)
	}
	return info
}

// TestPopulateDeterministic builds the same tree twice with a different host
// creation order and mtimes; the images must be byte-identical, so the walk
// is the only source of ordering.
func TestPopulateDeterministic(t *testing.T) {
	spec := []struct {
		rel  string
		data string
		mode uint32
	}{
		{"bin/awk", "awk", 0o755},
		{"bin/tool", "tool", 0o755},
		{"etc/rc", "rc\n", 0o644},
		{"usr/share/a.txt", "a", 0o644},
		{"usr/share/b.txt", "b", 0o644},
	}
	imgA := filepath.Join(t.TempDir(), "a.img")
	imgB := filepath.Join(t.TempDir(), "b.img")
	mkfsT(t, imgA, 64, 256)
	mkfsT(t, imgB, 64, 256)

	build := func(img string, order []int, base int64) {
		root := t.TempDir()
		for _, i := range order {
			s := spec[i]
			p := writeTreeFile(t, root, s.rel, []byte(s.data), s.mode)
			ts := time.Unix(base+int64(i), 0)
			if err := os.Chtimes(p, ts, ts); err != nil {
				t.Fatal(err)
			}
		}
		if err := os.MkdirAll(filepath.Join(root, "emptydir/nested"), 0o755); err != nil {
			t.Fatal(err)
		}
		fs, err := Open(img)
		if err != nil {
			t.Fatal(err)
		}
		defer fs.Close()
		n, err := fs.Populate(root, PopulateOptions{ExecAux: 0x2000, ExecAuxSet: true, UID: 3, Mtime: 77})
		if err != nil {
			t.Fatalf("Populate: %v", err)
		}
		if want := 11; n != want { // 5 files + 6 dirs (emptydir/nested included)
			t.Fatalf("populated %d nodes, want %d", n, want)
		}
		if err := fs.Fsck(); err != nil {
			t.Fatalf("Fsck: %v", err)
		}
	}
	forward := []int{0, 1, 2, 3, 4}
	reverse := []int{4, 3, 2, 1, 0}
	build(imgA, forward, 1_000_000)
	build(imgB, reverse, 2_000_000)
	if a, b := imageSHA(t, imgA), imageSHA(t, imgB); a != b {
		t.Fatalf("populate is not deterministic: %s != %s", a, b)
	}
	fsckT(t, imgA)
}

// TestPopulateModesAuxAndMeta pins the mode/exec-aux mapping and the fixed
// uid/mtime every node gets.
func TestPopulateModesAuxAndMeta(t *testing.T) {
	root := t.TempDir()
	writeTreeFile(t, root, "bin/tool", []byte("T"), 0o755)
	writeTreeFile(t, root, "bin/su", []byte("S"), 0o4755)
	writeTreeFile(t, root, "etc/rc", []byte("R"), 0o644)
	chmodRaw(t, filepath.Join(root, "bin"), 0o700)
	img := filepath.Join(t.TempDir(), "m.img")
	mkfsT(t, img, 64, 256)

	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	_, err = fs.Populate(root, PopulateOptions{ExecAux: 0x0800, ExecAuxSet: true, UID: 7, Mtime: 99})
	if err != nil {
		t.Fatalf("Populate: %v", err)
	}
	for _, tc := range []struct {
		path string
		mode uint16
		gid  uint16
	}{
		{"/bin/tool", 0o755, 0x0800},
		{"/bin/su", 0o4755, 0x0800}, // the setuid bit still counts as executable
		{"/etc/rc", 0o644, 0},       // no x-bit: Aux, which defaulted to 0
	} {
		in := statT(t, fs, tc.path)
		if in.Mode&0o7777 != tc.mode || in.Gid != tc.gid || in.Uid != 7 || in.Mtime != 99 {
			t.Errorf("%s: mode %04o gid $%04X uid %d mtime %d, want %04o $%04X 7 99",
				tc.path, in.Mode&0o7777, in.Gid, in.Uid, in.Mtime, tc.mode, tc.gid)
		}
	}
	if in := statT(t, fs, "/bin"); !in.IsDir || in.Mode&0o7777 != 0o700 || in.Uid != 7 || in.Mtime != 99 {
		t.Errorf("/bin: %+v, want dir mode 0700 uid 7 mtime 99", in)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck: %v", err)
	}
}

// TestPopulateOverrideAndReplace covers --mode on every file, --replace on a
// collision, and directory reuse.
func TestPopulateOverrideAndReplace(t *testing.T) {
	root := t.TempDir()
	writeTreeFile(t, root, "a", []byte("new"), 0o600)
	writeTreeFile(t, root, "sub/x", []byte("x"), 0o644)
	if err := os.Symlink("../a", filepath.Join(root, "lnk")); err != nil {
		t.Fatal(err)
	}
	img := filepath.Join(t.TempDir(), "r.img")
	mkfsT(t, img, 64, 256)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	if err := fs.Put("/a", []byte("old"), 0o644, 0, 0); err != nil {
		t.Fatal(err)
	}
	if err := fs.Mkdir("/sub", 0o755); err != nil {
		t.Fatal(err)
	}
	before := imageSHA(t, img)

	if _, err := fs.Populate(root, PopulateOptions{AuxSet: true}); err == nil ||
		!strings.Contains(err.Error(), "already exists") {
		t.Fatalf("populate over an existing file: err = %v, want an already-exists refusal", err)
	}
	if after := imageSHA(t, img); after != before {
		t.Fatalf("refused populate mutated the image (%s -> %s)", before, after)
	}
	n, err := fs.Populate(root, PopulateOptions{AuxSet: true, Replace: true, Mode: 0o600, ModeSet: true})
	if err != nil {
		t.Fatalf("Populate --replace: %v", err)
	}
	if n != 4 { // a, lnk, sub, sub/x
		t.Fatalf("populated %d nodes, want 4", n)
	}
	if data, err := fs.Cat("/a"); err != nil || string(data) != "new" {
		t.Fatalf("replaced /a = %q, %v", data, err)
	}
	if in := statT(t, fs, "/a"); in.Mode&0o7777 != 0o600 {
		t.Errorf("--mode override not applied: %04o", in.Mode&0o7777)
	}
	if in := statT(t, fs, "/sub"); !in.IsDir || in.Mode&0o7777 != 0o755 {
		t.Errorf("reused /sub changed: %+v", in)
	}
	if data, err := fs.Cat("/sub/x"); err != nil || string(data) != "x" {
		t.Fatalf("/sub/x = %q, %v", data, err)
	}
	entry := ""
	for _, e := range mustTree(t, fs) {
		if e.Path == "/lnk" {
			entry = e.Type + "->" + e.Link
		}
	}
	if entry != "link->../a" {
		t.Fatalf("/lnk = %q, want link->../a", entry)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck: %v", err)
	}
}

func mustTree(t *testing.T, fs *FS) []Entry {
	t.Helper()
	tree, err := fs.Tree()
	if err != nil {
		t.Fatal(err)
	}
	return tree
}

// TestPopulateRefusesSpecial refuses anything that is not a file, directory
// or symlink, before writing.
func TestPopulateRefusesSpecial(t *testing.T) {
	root := t.TempDir()
	writeTreeFile(t, root, "ok", []byte("k"), 0o644)
	if err := syscall.Mkfifo(filepath.Join(root, "pipe"), 0o644); err != nil {
		t.Fatal(err)
	}
	img := filepath.Join(t.TempDir(), "s.img")
	mkfsT(t, img, 64, 256)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	before := imageSHA(t, img)
	if _, err := fs.Populate(root, PopulateOptions{AuxSet: true}); err == nil ||
		!strings.Contains(err.Error(), "unsupported file type") {
		t.Fatalf("populate with a FIFO: err = %v, want an unsupported-type refusal", err)
	}
	if after := imageSHA(t, img); after != before {
		t.Fatalf("refused populate mutated the image (%s -> %s)", before, after)
	}
}

// TestPopulateExecNeedsAux is the A2-593 rule for trees: an executable needs
// an explicit load address (or an explicit 0); --mode that clears the x-bit
// removes the requirement.
func TestPopulateExecNeedsAux(t *testing.T) {
	root := t.TempDir()
	writeTreeFile(t, root, "tool", []byte("T"), 0o755)
	img := filepath.Join(t.TempDir(), "e.img")
	mkfsT(t, img, 64, 256)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	before := imageSHA(t, img)
	if _, err := fs.Populate(root, PopulateOptions{}); err == nil ||
		!strings.Contains(err.Error(), "x-bit but no aux") {
		t.Fatalf("executable without aux: err = %v, want the no-aux refusal", err)
	}
	if after := imageSHA(t, img); after != before {
		t.Fatalf("refused populate mutated the image (%s -> %s)", before, after)
	}
	if _, err := fs.Populate(root, PopulateOptions{AuxSet: true}); err != nil {
		t.Fatalf("--aux 0 should allow an executable: %v", err)
	}
	if in := statT(t, fs, "/tool"); in.Gid != 0 || in.Mode&0o7777 != 0o755 {
		t.Fatalf("/tool = mode %04o gid $%04X, want 0755 $0000", in.Mode&0o7777, in.Gid)
	}
	// A second image: --mode clears the x-bit, so no aux is needed.
	img2 := filepath.Join(t.TempDir(), "e2.img")
	mkfsT(t, img2, 64, 256)
	fs2, err := Open(img2)
	if err != nil {
		t.Fatal(err)
	}
	defer fs2.Close()
	if _, err := fs2.Populate(root, PopulateOptions{Mode: 0o644, ModeSet: true}); err != nil {
		t.Fatalf("--mode 0644 should not need aux: %v", err)
	}
	if in := statT(t, fs2, "/tool"); in.Mode&0o7777 != 0o644 || in.Gid != 0 {
		t.Fatalf("/tool = mode %04o gid $%04X, want 0644 $0000", in.Mode&0o7777, in.Gid)
	}
}

// TestPopulateDestAndNames validates --dest and refuses an image name the
// filesystem cannot hold.
func TestPopulateDestAndNames(t *testing.T) {
	root := t.TempDir()
	writeTreeFile(t, root, "one/two.txt", []byte("2"), 0o644)
	img := filepath.Join(t.TempDir(), "d.img")
	mkfsT(t, img, 64, 256)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	for _, dest := range []string{"relative", "/a/../b", "/a//b"} {
		if _, err := fs.Populate(root, PopulateOptions{Dest: dest}); err == nil {
			t.Errorf("dest %q should fail", dest)
		}
	}
	if _, err := fs.Populate(root, PopulateOptions{Dest: "/opt/app"}); err != nil {
		t.Fatalf("populate /opt/app: %v", err)
	}
	if data, err := fs.Cat("/opt/app/one/two.txt"); err != nil || string(data) != "2" {
		t.Fatalf("/opt/app/one/two.txt = %q, %v", data, err)
	}
	long := strings.Repeat("x", 31)
	writeTreeFile(t, root, long, []byte("L"), 0o644)
	if _, err := fs.Populate(root, PopulateOptions{Dest: "/long"}); err == nil ||
		!strings.Contains(err.Error(), "not valid") {
		t.Fatalf("31-character name: err = %v, want a name refusal", err)
	}
}
