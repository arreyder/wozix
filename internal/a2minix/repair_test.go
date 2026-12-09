package a2minix

// Safe-repair tests (A2-710): mirror the C fsck -p classes — dirty
// s_state, imap/zmap mismatch, nlinks skew, orphan release, combined
// faults, idempotency, and fail-closed refusal (duplicate zone claim)
// with zero writes.

import (
	"os"
	"strings"
	"testing"
)

func reopenRepair(t *testing.T, img string) (bool, error) {
	t.Helper()
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	return fs.Repair()
}

func fsckCleanAfter(t *testing.T, img string) {
	t.Helper()
	fs, err := OpenRO(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	if err := fs.Fsck(); err != nil {
		t.Fatalf("Fsck after repair: %v", err)
	}
}

func withCorruptInode(t *testing.T, img, path string, fn func(in *inode)) {
	t.Helper()
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	ino, _, err := fs.resolve(path)
	if err != nil {
		t.Fatal(err)
	}
	in, err := fs.readInode(ino)
	if err != nil {
		t.Fatal(err)
	}
	fn(&in)
	if err := fs.writeInode(ino, in); err != nil {
		t.Fatal(err)
	}
	if err := fs.Close(); err != nil {
		t.Fatal(err)
	}
}

func TestRepairDirtyStateOnly(t *testing.T) {
	img := roTestImage(t)
	f, err := os.OpenFile(img, os.O_RDWR, 0)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := f.WriteAt([]byte{0, 0}, SuperblockOffset+18); err != nil {
		t.Fatal(err)
	}
	f.Close()

	repaired, err := reopenRepair(t, img)
	if err != nil || !repaired {
		t.Fatalf("Repair dirty state: repaired=%v err=%v", repaired, err)
	}
	fsckCleanAfter(t, img)

	repaired, err = reopenRepair(t, img)
	if err != nil || repaired {
		t.Fatalf("second Repair: repaired=%v err=%v (want idempotent no-op)", repaired, err)
	}
}

func TestRepairCleanIsNoop(t *testing.T) {
	img := roTestImage(t)
	before := fileSHA256(t, img)
	repaired, err := reopenRepair(t, img)
	if err != nil || repaired {
		t.Fatalf("Repair clean: repaired=%v err=%v", repaired, err)
	}
	if got := fileSHA256(t, img); got != before {
		t.Fatal("Repair on a clean image rewrote it")
	}
}

func TestRepairNlinksAndBitmaps(t *testing.T) {
	img := roTestImage(t)
	withCorruptInode(t, img, "/HELLO", func(in *inode) { in.Nlinks = 7 })

	// Clear HELLO's imap bit and set a stale zmap bit on a free zone.
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	ino, _, err := fs.resolve("/HELLO")
	if err != nil {
		t.Fatal(err)
	}
	clearBit(fs.imap, ino)
	// find a free data zone and mark it used (stale)
	for z := fs.g.firstdata; z < fs.g.zones; z++ {
		if !testBit(fs.zmap, z-fs.g.firstdata+1) {
			setBit(fs.zmap, z-fs.g.firstdata+1)
			break
		}
	}
	if err := fs.flushMeta(); err != nil {
		t.Fatal(err)
	}
	fs.Close()

	repaired, err := reopenRepair(t, img)
	if err != nil || !repaired {
		t.Fatalf("Repair combined: repaired=%v err=%v", repaired, err)
	}
	fsckCleanAfter(t, img)

	// Live content preserved.
	fs2, err := OpenRO(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs2.Close()
	data, err := fs2.Cat("/HELLO")
	if err != nil || string(data) != "hello minix\n" {
		t.Fatalf("HELLO after repair: %q err=%v", data, err)
	}
	in, err := fs2.readInode(ino)
	if err != nil || in.Nlinks != 1 {
		t.Fatalf("nlinks after repair = %d err=%v (want 1)", in.Nlinks, err)
	}
}

func TestRepairOrphanReleased(t *testing.T) {
	img := roTestImage(t)
	// Fabricate an allocated orphan inode 5 with a zone claim, no dirent.
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	var freeZone uint32
	for z := fs.g.firstdata; z < fs.g.zones; z++ {
		if !testBit(fs.zmap, z-fs.g.firstdata+1) {
			freeZone = z
			break
		}
	}
	orphan := inode{Mode: 0o100644, Nlinks: 1, Size: 4}
	orphan.Zone[0] = freeZone
	if err := fs.writeInode(5, orphan); err != nil {
		t.Fatal(err)
	}
	setBit(fs.imap, 5)
	setBit(fs.zmap, freeZone-fs.g.firstdata+1)
	if err := fs.flushMeta(); err != nil {
		t.Fatal(err)
	}
	fs.Close()

	repaired, err := reopenRepair(t, img)
	if err != nil || !repaired {
		t.Fatalf("Repair orphan: repaired=%v err=%v", repaired, err)
	}
	fsckCleanAfter(t, img)

	fs2, err := OpenRO(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs2.Close()
	if testBit(fs2.imap, 5) {
		t.Fatal("orphan imap bit still set after repair")
	}
	in, err := fs2.readInode(5)
	if err != nil {
		t.Fatal(err)
	}
	if in.Mode != 0 || in.Size != 0 || in.Nlinks != 0 {
		t.Fatalf("orphan inode not zeroed: %+v", in)
	}
	if testBit(fs2.zmap, freeZone-fs2.g.firstdata+1) {
		t.Fatal("orphan zone bit still set after repair")
	}
}

func TestRepairRefusesDuplicateZone(t *testing.T) {
	img := roTestImage(t)
	// Point /SUB/NESTED's first zone at HELLO's first zone (duplicate claim).
	fs, err := Open(img)
	if err != nil {
		t.Fatal(err)
	}
	hIno, _, _ := fs.resolve("/HELLO")
	nIno, _, _ := fs.resolve("/SUB/NESTED")
	h, _ := fs.readInode(hIno)
	n, _ := fs.readInode(nIno)
	n.Zone[0] = h.Zone[0]
	if err := fs.writeInode(nIno, n); err != nil {
		t.Fatal(err)
	}
	fs.Close()

	before := fileSHA256(t, img)
	_, err = reopenRepair(t, img)
	if err == nil || !strings.Contains(err.Error(), "refused") {
		t.Fatalf("Repair duplicate zone: err=%v (want refused)", err)
	}
	if got := fileSHA256(t, img); got != before {
		t.Fatal("refused repair still wrote to the image")
	}
}

func TestRepairRefusesReadonlyHandle(t *testing.T) {
	img := roTestImage(t)
	fs, err := OpenRO(img)
	if err != nil {
		t.Fatal(err)
	}
	defer fs.Close()
	if _, err := fs.Repair(); err == nil {
		t.Fatal("Repair on OpenRO handle unexpectedly succeeded")
	}
}
