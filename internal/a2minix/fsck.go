package a2minix

import (
	"encoding/binary"
	"fmt"
	"strings"
)

// Fsck validates the image against the same checklist as fsck.minix: superblock
// magic/geometry, bitmap-vs-reachability (orphan + missing bits, double-allocated
// zones), `.`/`..` entries, nlinks counts and dirent hygiene. It returns nil for
// a clean filesystem, or an error describing every fault found.
func (fs *FS) Fsck() error {
	var faults []string
	fault := func(format string, a ...any) { faults = append(faults, fmt.Sprintf(format, a...)) }

	sb := fs.sb
	if sb.Magic != Magic {
		return fmt.Errorf("a2minix: bad magic 0x%04x (want 0x%04x)", sb.Magic, Magic)
	}
	// s_state distinct class (A2-700): unclean shutdown is not structural
	// damage. fs.state is the on-disk value loaded at Open; a read-only
	// fsck observes it without rewriting it (the old RW Open+Close used to
	// reset it to clean before anyone could look).
	if fs.state != 1 {
		fault("s_state=%d unclean shutdown (want s_state=1 clean)", fs.state)
	}
	if sb.LogZoneSize != 0 {
		fault("s_log_zone_size %d != 0", sb.LogZoneSize)
	}
	if sb.Zones == 0 {
		fault("s_zones == 0")
	}
	minFirst := uint32(2) + uint32(sb.ImapBlocks) + uint32(sb.ZmapBlocks)
	if uint32(sb.Firstdatazone) < minFirst {
		fault("s_firstdatazone %d < metadata end %d", sb.Firstdatazone, minFirst)
	}
	if uint32(sb.Firstdatazone) >= sb.Zones {
		fault("s_firstdatazone %d >= s_zones %d", sb.Firstdatazone, sb.Zones)
	}
	if uint32(sb.Ninodes) != fs.g.ninodes {
		fault("bitmap geometry mismatch: superblock ninodes %d, computed %d", sb.Ninodes, fs.g.ninodes)
	}
	if uint32(len(fs.imap))*8 < fs.g.ninodes+1 {
		fault("inode bitmap too small")
	}
	if uint32(len(fs.zmap))*8 < sb.Zones+1 {
		fault("zone bitmap too small")
	}
	if !testBit(fs.imap, 0) {
		fault("reserved imap bit 0 not set")
	}
	if !testBit(fs.zmap, 0) {
		fault("reserved zmap bit 0 not set")
	}

	refs := map[uint32]int{} // inode -> number of directory entries pointing at it
	zref := map[uint32]int{} // absolute zone -> reference count
	seen := map[uint32]bool{}

	var walk func(ino uint32)
	walk = func(ino uint32) {
		if ino < 1 || ino > fs.g.ninodes {
			fault("inode %d out of range", ino)
			return
		}
		if seen[ino] {
			fault("inode %d referenced more than once", ino)
			return
		}
		seen[ino] = true
		in, err := fs.readInode(ino)
		if err != nil {
			fault("inode %d unreadable: %v", ino, err)
			return
		}
		if in.Size > sb.Zones*BlockSize {
			fault("inode %d size %d exceeds volume", ino, in.Size)
			return
		}
		fs.countInodeZones(&in, zref, fault, ino)
		switch in.Mode & S_IFMT {
		case S_IFDIR:
			if in.Size%DirEntSize != 0 {
				fault("directory inode %d size %d not a multiple of %d", ino, in.Size, DirEntSize)
			}
			data, err := fs.readInodeData(&in)
			if err != nil {
				fault("directory inode %d unreadable: %v", ino, err)
				return
			}
			if len(data) < 2*DirEntSize {
				fault("directory inode %d shorter than . and ..", ino)
				return
			}
			dot := uint32(binary.LittleEndian.Uint16(data[0:]))
			dotdot := uint32(binary.LittleEndian.Uint16(data[DirEntSize:]))
			if dot != ino {
				fault("directory %d '.' points at %d", ino, dot)
			}
			if ino == RootIno && dotdot != RootIno {
				fault("root '..' points at %d", dotdot)
			}
			refs[dot]++
			refs[dotdot]++
			for off := 2 * DirEntSize; off+DirEntSize <= len(data); off += DirEntSize {
				c := uint32(binary.LittleEndian.Uint16(data[off:]))
				if c == 0 {
					continue
				}
				name := direntName(data[off+2 : off+DirEntSize])
				if name == "" || strings.ContainsAny(name, "/\x00") || len(name) > NameLen {
					fault("directory %d has bad dirent name %q", ino, name)
				}
				refs[c]++
				if seen[c] {
					continue // duplicate reference (hard link); nlinks check covers it
				}
				child, err := fs.readInode(c)
				if err != nil {
					fault("directory %d entry %q -> bad inode %d", ino, name, c)
					continue
				}
				if child.isDir() {
					walk(c)
				} else {
					seen[c] = true
					fs.countInodeZones(&child, zref, fault, c)
					if child.Mode&S_IFMT != S_IFREG && child.Mode&S_IFMT != S_IFLNK {
						fault("inode %d has unsupported mode %o", c, child.Mode)
					}
				}
			}
		case S_IFREG, S_IFLNK:
			// nlinks/data checked via refs/zref below
		default:
			fault("inode %d has unsupported mode %o", ino, in.Mode)
		}
	}
	walk(RootIno)

	// imap vs reachable inodes.
	for ino := uint32(1); ino <= fs.g.ninodes; ino++ {
		marked := testBit(fs.imap, ino)
		if seen[ino] && !marked {
			fault("inode %d used but marked unused in the bitmap", ino)
		}
		if marked && !seen[ino] {
			fault("inode %d marked used but not referenced", ino)
		}
	}

	// nlinks vs counted references.
	for ino, n := range refs {
		in, err := fs.readInode(ino)
		if err != nil {
			continue
		}
		if int(in.Nlinks) != n {
			fault("inode %d (mode %o) nlinks=%d counted=%d", ino, in.Mode, in.Nlinks, n)
		}
	}

	// zmap vs reachable zones (bits 1..zones-firstdata map to absolute zones).
	maxBit := sb.Zones - uint32(sb.Firstdatazone)
	for bit := uint32(1); bit <= maxBit; bit++ {
		abs := uint32(sb.Firstdatazone) + bit - 1
		marked := testBit(fs.zmap, bit)
		n := zref[abs]
		if n > 1 {
			fault("zone %d in use, counted=%d", abs, n)
		}
		if n == 1 && !marked {
			fault("zone %d used but marked free in the bitmap", abs)
		}
		if marked && n == 0 {
			fault("zone %d marked in use but no file uses it", abs)
		}
	}

	if len(faults) > 0 {
		return fmt.Errorf("a2minix: fsck found %d problem(s): %s", len(faults), strings.Join(faults, "; "))
	}
	return nil
}

// countInodeZones tallies every zone an inode references (data blocks plus the
// single/double-indirect blocks themselves).
func (fs *FS) countInodeZones(in *inode, zref map[uint32]int, fault func(string, ...any), ino uint32) {
	nblocks := (int(in.Size) + BlockSize - 1) / BlockSize
	for i := 0; i < nblocks; i++ {
		z := fs.zoneAt(in, uint32(i))
		if z == 0 {
			continue // hole / sparse block
		}
		if z >= fs.g.zones {
			fault("inode %d references zone %d out of range", ino, z)
			continue
		}
		zref[z]++
	}
	if in.Zone[7] != 0 {
		zref[in.Zone[7]]++
	}
	if in.Zone[8] != 0 {
		zref[in.Zone[8]]++
		// count the double-indirect child (single-indirect) blocks too:
		// each is a live zone referenced from the zone[8] master.
		if mb, err := fs.readZone(in.Zone[8]); err == nil {
			for k := 0; k < 256; k++ {
				sub := binary.LittleEndian.Uint32(mb[k*4:])
				if sub != 0 {
					zref[sub]++
				}
			}
		}
	}
}
