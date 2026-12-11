package a2minix

import (
	"bytes"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// A2-630: export / diff / write-op coverage. Every mutation is checked with
// Fsck, and (when the host has it) with fsck.minix.

func mkfsT(t *testing.T, path string, inodes uint16, zones uint32) {
	t.Helper()
	if err := Mkfs(path, MkfsOptions{Inodes: inodes, Zones: zones}); err != nil {
		t.Fatalf("Mkfs: %v", err)
	}
}

func fsckT(t *testing.T, path string) {
	t.Helper()
	fs, err := Open(path)
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer fs.Close()
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck: %v", err)
	}
	if tool := findTool(t, "fsck.minix"); tool != "" {
		cmd := exec.Command(tool, "-f", "-l", path)
		out, err := cmd.CombinedOutput()
		if err != nil && !strings.Contains(string(out), "clean") {
			t.Fatalf("fsck.minix: %v: %s", err, out)
		}
	}
}

// TestWriteOpsLifecycle exercises every write op and requires fsck to stay
// clean, with the free counts returning to their start after rm.
func TestWriteOpsLifecycle(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "t.img")
	mkfsT(t, img, 64, 128)
	host := filepath.Join(dir, "src.bin")
	if err := os.WriteFile(host, bytes.Repeat([]byte("A"), 3000), 0o644); err != nil {
		t.Fatal(err)
	}

	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	z0, i0 := usedCounts(t, fs)
	fs.Close()

	steps := []func(*FS) error{
		func(fs *FS) error { return fs.Put("/a.bin", []byte("hello"), 0o644, 7, 0x2000) },
		func(fs *FS) error { return fs.Mkdir("/d", 0o755) },
		func(fs *FS) error { return fs.Mkdir("/d/sub", 0o755) },
		func(fs *FS) error {
			data, err := os.ReadFile(host)
			if err != nil {
				return err
			}
			return fs.Put("/d/big.bin", data, 0o644, 0, 0)
		},
		func(fs *FS) error { return fs.Chmod("/a.bin", 0o600) },
		func(fs *FS) error { return fs.Chown("/a.bin", 3, 0x1234) },
		func(fs *FS) error { return fs.Symlink("/l", "/a.bin") },
		func(fs *FS) error { return fs.Truncate("/d/big.bin", 512) },
		func(fs *FS) error { return fs.Truncate("/d/big.bin", 4096) },
	}
	for i, step := range steps {
		fs, err := Open(img)
		if err != nil {
			t.Fatal(err)
		}
		if err := step(fs); err != nil {
			fs.Close()
			t.Fatalf("step %d: %v", i, err)
		}
		fs.Close()
		fsckT(t, img)
	}

	// The x-bit must be readable back, and the aux (gid) verbatim.
	fs, err = Open(img)
	if err != nil {
		t.Fatal(err)
	}
	info, err := fs.Stat("/a.bin")
	if err != nil {
		t.Fatal(err)
	}
	if info.Mode&0o7777 != 0o600 || info.Uid != 3 || info.Gid != 0x1234 {
		t.Fatalf("stat after chmod/chown: mode %04o uid %d gid %d", info.Mode, info.Uid, info.Gid)
	}
	z1, i1 := usedCounts(t, fs)
	if err := fs.Remove("/l"); err != nil {
		t.Fatal(err)
	}
	if err := fs.Remove("/d/big.bin"); err != nil {
		t.Fatal(err)
	}
	if err := fs.Remove("/a.bin"); err != nil {
		t.Fatal(err)
	}
	if err := fs.Rmdir("/d/sub"); err != nil {
		t.Fatal(err)
	}
	if err := fs.Rmdir("/d"); err != nil {
		t.Fatal(err)
	}
	z2, i2 := usedCounts(t, fs)
	fs.Close()
	fsckT(t, img)

	if z0 != z2 || i0 != i2 {
		t.Fatalf("free-map accounting after rm: zones %d -> %d (mid %d), inodes %d -> %d (mid %d)",
			z0, z2, z1, i0, i2, i1)
	}
	if z1 == z0 || i1 == i0 {
		t.Fatalf("allocation did not grow: zones %d -> %d, inodes %d -> %d", z0, z1, i0, i1)
	}
}

// TestHardLink: one inode, two names. The link count must be honest (fsck
// counts it), removing one name must keep the other readable, and a
// directory or a taken name must be refused (A2-894).
func TestHardLink(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "t.img")
	mkfsT(t, img, 64, 128)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()

	z0, i0 := usedCounts(t, fs)
	if err := fs.Put("/bye", []byte("bye payload"), 0o755, 0, 0x0800); err != nil {
		t.Fatal(err)
	}
	if err := fs.Mkdir("/d", 0o755); err != nil {
		t.Fatal(err)
	}
	z1a, i1a := usedCounts(t, fs)
	if err := fs.Link("/bye", "/reboot"); err != nil {
		t.Fatalf("Link: %v", err)
	}
	z1, i1 := usedCounts(t, fs)
	if z1 != z1a || i1 != i1a {
		t.Fatalf("a hard link must not allocate: zones %d -> %d, inodes %d -> %d", z0, z1, i0, i1)
	}
	inoA, inA, err := fs.resolve("/bye")
	if err != nil {
		t.Fatal(err)
	}
	inoB, inB, err := fs.resolve("/reboot")
	if err != nil {
		t.Fatal(err)
	}
	if inoA != inoB || inA.Nlinks != 2 || inB.Nlinks != 2 {
		t.Fatalf("link: inodes %d/%d nlinks %d/%d", inoA, inoB, inA.Nlinks, inB.Nlinks)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("fsck with a hard link: %v", err)
	}
	if err := fs.Remove("/reboot"); err != nil {
		t.Fatal(err)
	}
	if _, in, err := fs.resolve("/bye"); err != nil || in.Nlinks != 1 {
		t.Fatalf("after removing one name: %v (nlinks %d)", err, in.Nlinks)
	}
	if err := fs.Link("/bye", "/bye"); err == nil {
		t.Fatal("expected a taken-name error")
	}
	if err := fs.Link("/d", "/d2"); err == nil {
		t.Fatal("expected a directory error")
	}
	if err := fs.Link("/nope", "/n2"); err == nil {
		t.Fatal("expected a missing-target error")
	}
	if err := fs.Remove("/bye"); err != nil {
		t.Fatal(err)
	}
	if err := fs.Rmdir("/d"); err != nil {
		t.Fatal(err)
	}
	if z2, i2 := usedCounts(t, fs); z2 != z0 || i2 != i0 {
		t.Fatalf("free-map accounting after hard links: zones %d -> %d, inodes %d -> %d", z0, z2, i0, i2)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("fsck after removal: %v", err)
	}
}

func usedCounts(t *testing.T, fs *FS) (uint32, uint32) {
	t.Helper()
	uz, _, ui, _ := fs.Usage()
	return uz, ui
}

// TestWriteOpsRefuseOnFull requires a clear error when the image runs out.
func TestWriteOpsRefuseOnFull(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "small.img")
	mkfsT(t, img, 16, 32)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	err = fs.Put("/big", make([]byte, 64*1024), 0o644, 0, 0)
	if err == nil {
		t.Fatal("expected out-of-zones error")
	}
	if !strings.Contains(err.Error(), "out of zones") {
		t.Fatalf("unexpected error: %v", err)
	}
	if e := fs.Fsck(); e != nil {
		t.Fatalf("fsck after a refused write: %v", e)
	}
}

// TestExportRoundTrip: export a tree (with a single- and a double-indirect
// file), then mkfs a fresh image and import the manifest. The file set must
// come back byte-identical.
func TestExportRoundTrip(t *testing.T) {
	dir := t.TempDir()
	src := filepath.Join(dir, "src.img")
	mkfsT(t, src, 256, 512)

	big := make([]byte, 70000) // double-indirect (7 direct + 256 + more)
	for i := range big {
		big[i] = byte(i * 7)
	}
	mid := make([]byte, 3000) // single-indirect
	for i := range mid {
		mid[i] = byte(i * 3)
	}
	fs, err := Open(src)
	if err != nil {
		t.Fatal(err)
	}
	if err := fs.Mkdir("/bin", 0o755); err != nil {
		t.Fatal(err)
	}
	if err := fs.Put("/hello", []byte("hi there\n"), 0o644, 0, 0); err != nil {
		t.Fatal(err)
	}
	if err := fs.Put("/bin/mid.bin", mid, 0o644, 0, 0); err != nil {
		t.Fatal(err)
	}
	if err := fs.Put("/bin/big.bin", big, 0o644, 0, 0); err != nil {
		t.Fatal(err)
	}
	if err := fs.Symlink("/lnk", "/hello"); err != nil {
		t.Fatal(err)
	}
	treeA, err := fs.Tree()
	if err != nil {
		t.Fatal(err)
	}
	out := filepath.Join(dir, "out")
	manifest := filepath.Join(dir, "manifest.txt")
	f, err := os.Create(manifest)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := fs.Export(out, f); err != nil {
		t.Fatal(err)
	}
	f.Close()
	if err := fs.Fsck(); err != nil {
		t.Fatal(err)
	}
	fs.Close()

	dst := filepath.Join(dir, "dst.img")
	mkfsT(t, dst, 256, 512)
	fs2, err := Open(dst)
	if err != nil {
		t.Fatal(err)
	}
	if err := fs2.Import(manifest, nil); err != nil {
		t.Fatalf("import: %v", err)
	}
	treeB, err := fs2.Tree()
	if err != nil {
		t.Fatal(err)
	}
	fs2.Close()
	fsckT(t, dst)

	files := func(es []Entry) []Entry {
		var out []Entry
		for _, e := range es {
			if e.Type == "file" {
				out = append(out, e)
			}
		}
		return out
	}
	if d := Diff(files(treeA), files(treeB)); len(d) != 0 {
		t.Fatalf("round trip differs:\n%s", strings.Join(d, "\n"))
	}
	// The symlink and directory are recorded as comments, so the manifest is
	// complete even though the import format cannot carry them.
	raw, err := os.ReadFile(manifest)
	if err != nil {
		t.Fatal(err)
	}
	for _, want := range []string{"# dir /bin 0755", "# symlink /lnk -> /hello"} {
		if !strings.Contains(string(raw), want) {
			t.Fatalf("manifest missing %q:\n%s", want, raw)
		}
	}
}

// TestDiffDetects differences in content, mode and presence.
func TestDiffDetects(t *testing.T) {
	dir := t.TempDir()
	a := filepath.Join(dir, "a.img")
	b := filepath.Join(dir, "b.img")
	for n, img := range []string{a, b} {
		mkfsT(t, img, 64, 128)
		fs, err := Open(img)
		if err != nil {
			t.Fatal(err)
		}
		if err := fs.Put("/x", []byte("same"), 0o644, 0, 0); err != nil {
			t.Fatal(err)
		}
		if n == 0 {
			if err := fs.Put("/only-a", []byte("a"), 0o644, 0, 0); err != nil {
				t.Fatal(err)
			}
		}
		if err := fs.Close(); err != nil {
			t.Fatal(err)
		}
	}
	ea, err := ImageEntries(a)
	if err != nil {
		t.Fatal(err)
	}
	eb, err := ImageEntries(b)
	if err != nil {
		t.Fatal(err)
	}
	if d := Diff(ea, eb); len(d) == 0 {
		t.Fatal("expected a difference (only-a vs only-b)")
	}
	// identical trees compare equal when the same image is read twice
	ea2, err := ImageEntries(a)
	if err != nil {
		t.Fatal(err)
	}
	if d := Diff(ea, ea2); len(d) != 0 {
		t.Fatalf("same image differs: %v", d)
	}
	// a mode change is a difference
	fs, err := Open(a)
	if err != nil {
		t.Fatal(err)
	}
	if err := fs.Chmod("/x", 0o600); err != nil {
		t.Fatal(err)
	}
	fs.Close()
	ea3, err := ImageEntries(a)
	if err != nil {
		t.Fatal(err)
	}
	if d := Diff(ea, ea3); len(d) == 0 {
		t.Fatal("expected a difference after chmod")
	}
	if tool := findTool(t, "fsck.minix"); tool == "" {
		t.Log("fsck.minix not installed on this host; the Go Fsck was used")
	}
}

// TestRefuseAndNames: the -n 30 name limit and the non-empty rmdir rule.
func TestRefuseAndNames(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "n.img")
	mkfsT(t, img, 64, 128)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	long := "/" + strings.Repeat("z", NameLen+1)
	if err := fs.Mkdir(long, 0o755); err == nil {
		t.Fatal("expected a name-length refusal")
	}
	if err := fs.Mkdir("/d", 0o755); err != nil {
		t.Fatal(err)
	}
	if err := fs.Put("/d/f", []byte("x"), 0o644, 0, 0); err != nil {
		t.Fatal(err)
	}
	if err := fs.Rmdir("/d"); err == nil {
		t.Fatal("expected rmdir to refuse a non-empty directory")
	}
	if err := fs.Remove("/d"); err == nil {
		t.Fatal("expected rm to refuse a directory")
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("fsck: %v", err)
	}
}

// A2-641: a truncate that shrinks a file below the single-indirect needs to
// return both the freed data zones and the indirect block itself.
func TestTruncateFreesIndirect(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "t.img")
	mkfsT(t, img, 64, 512)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	uz0, _, _, _ := fs.Usage()
	if err := fs.Put("/big", make([]byte, 30000), 0o644, 0, 0); err != nil { // 30 blocks
		t.Fatal(err)
	}
	uz1, _, _, _ := fs.Usage()
	if err := fs.Truncate("/big", 1024); err != nil { // back to one block
		t.Fatal(err)
	}
	uz2, _, _, _ := fs.Usage()
	if err := fs.Fsck(); err != nil {
		t.Fatalf("fsck: %v", err)
	}
	if uz2 != uz0+1 {
		t.Fatalf("truncate leaked zones: %d -> %d -> %d (want the start + 1)", uz0, uz1, uz2)
	}
	if uz1 <= uz0+1 {
		t.Fatalf("the grow did not allocate: %d -> %d", uz0, uz1)
	}
	if info, err := fs.Stat("/big"); err != nil || info.Size != 1024 {
		t.Fatalf("stat after truncate: %v size %d", err, info.Size)
	}
}

// A2-641: refusing a truncate-grow before it allocates leaves fsck clean, and
// an equal image/manifest pair compares equal even though the manifest cannot
// record a directory's size.
func TestTruncateGrowRefusedAndDirDiff(t *testing.T) {
	dir := t.TempDir()
	img := filepath.Join(dir, "small.img")
	mkfsT(t, img, 16, 32)
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	if err := fs.Put("/f", []byte("x"), 0o644, 0, 0); err != nil {
		t.Fatal(err)
	}
	if err := fs.Truncate("/f", 64*1024); err == nil {
		t.Fatal("expected the truncate-grow to be refused")
	} else if !strings.Contains(err.Error(), "out of zones") {
		t.Fatalf("unexpected error: %v", err)
	}
	if err := fs.Fsck(); err != nil {
		t.Fatalf("fsck after a refused grow: %v", err)
	}
	if err := fs.Mkdir("/d", 0o755); err != nil {
		t.Fatal(err)
	}
	tree, err := fs.Tree()
	if err != nil {
		t.Fatal(err)
	}
	out := filepath.Join(dir, "out")
	manifest := filepath.Join(dir, "m.txt")
	f, err := os.Create(manifest)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := fs.Export(out, f); err != nil {
		t.Fatal(err)
	}
	f.Close()
	ment, err := ManifestEntries(manifest)
	if err != nil {
		t.Fatal(err)
	}
	if d := Diff(tree, ment); len(d) != 0 {
		t.Fatalf("image vs its manifest should be equal, got:\n%s", strings.Join(d, "\n"))
	}
}
