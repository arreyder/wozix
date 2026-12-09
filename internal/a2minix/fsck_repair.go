package a2minix

import (
	"fmt"
)

// Repair applies the fail-closed safe repairs (A2-710), mirroring the
// 65C02 fsck -p/-y semantics in apps/maux/fsck_core.h:
//
//   - refuses (zero writes) when the analysis contains any fault class
//     outside {s_state, reserved bits, imap, zmap, nlinks} — that covers
//     bad magic/geometry, duplicate zone claims, corrupt directories,
//     bad zone pointers and unreadable inodes;
//   - rewrites skewed i_nlinks to the counted directory references,
//     zeroes orphan allocated inodes (allocated but unreachable),
//     reconciles imap/zmap to reachability (orphan zones released),
//   - re-analyzes and only then marks s_state clean (VALID) on disk.
//
// The FS must be opened read/write (Open, not OpenRO). Returns
// (repaired, err): repaired=false with err=nil means the image was
// already clean (nothing written except... nothing at all).
func (fs *FS) Repair() (bool, error) {
	if fs.readonly {
		return false, fmt.Errorf("a2minix: fsck -repair needs a read/write open")
	}
	a := fs.analyzeFsck()
	if a.magicErr != nil {
		return false, fmt.Errorf("a2minix: fsck -repair refused: %v", a.magicErr)
	}
	if len(a.faults) == 0 {
		return false, nil
	}
	if !a.repairable() {
		return false, fmt.Errorf("a2minix: fsck -repair refused (unrepairable faults): %s", joinFaults(a.faults))
	}

	// i_nlinks reconciliation for every reachable inode.
	for ino, in := range a.inodes {
		want := a.refs[ino]
		if want > 0 && int(in.Nlinks) != want {
			in.Nlinks = uint16(want)
			if err := fs.writeInode(ino, in); err != nil {
				return false, err
			}
		}
	}
	// Orphan release: allocated but unreachable inodes are zeroed.
	for ino := uint32(1); ino <= fs.g.ninodes; ino++ {
		if testBit(fs.imap, ino) && !a.seen[ino] {
			if err := fs.writeInode(ino, inode{}); err != nil {
				return false, err
			}
		}
	}
	// Bitmap reconciliation (desired state built from reachability;
	// padding bits beyond the valid range keep their loaded values).
	imap := append([]byte(nil), fs.imap...)
	setBit(imap, 0)
	for ino := uint32(1); ino <= fs.g.ninodes; ino++ {
		if a.seen[ino] {
			setBit(imap, ino)
		} else {
			clearBit(imap, ino)
		}
	}
	zmap := append([]byte(nil), fs.zmap...)
	setBit(zmap, 0)
	maxBit := fs.sb.Zones - uint32(fs.sb.Firstdatazone)
	for bit := uint32(1); bit <= maxBit; bit++ {
		abs := uint32(fs.sb.Firstdatazone) + bit - 1
		if a.zref[abs] == 1 {
			setBit(zmap, bit)
		} else {
			clearBit(zmap, bit)
		}
	}
	fs.imap = imap
	fs.zmap = zmap
	if err := fs.flushMeta(); err != nil {
		return false, err
	}

	// Re-check: only the (still dirty) s_state class may remain.
	a2 := fs.analyzeFsck()
	for c := range a2.classes {
		if c != classState {
			return false, fmt.Errorf("a2minix: fsck -repair incomplete, remaining faults: %s", joinFaults(a2.faults))
		}
	}
	fs.sb.State = 1
	fs.state = 1
	if err := fs.flushMetaState(1); err != nil {
		return false, err
	}
	return true, nil
}

func joinFaults(faults []string) string {
	s := ""
	for i, f := range faults {
		if i > 0 {
			s += "; "
		}
		s += f
	}
	return s
}
