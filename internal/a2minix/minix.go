// Package a2minix implements an unprivileged, pure-Go reader/writer for the
// Minix v2 (magic 0x2478, mkfs.minix -2 -n 30) filesystem that backs the M7+
// maux native VFS (see docs/architecture/minix-v2-vfs.md §2).
//
// Layout (all little-endian, 1 KiB "zones"):
//
//	zone 0            boot block (reserved)
//	zone 1            superblock (byte offset 1024)
//	zones 2..        inode bitmap, zone bitmap, inode table
//	s_firstdatazone  first data zone
//
// Bitmaps follow the util-linux mkfs.minix convention, verified byte-for-byte
// against /sbin/mkfs.minix -2 -n 30: bit 0 is reserved; imap bit n maps to
// inode n; zmap bit (zone-firstdatazone+1) maps to an absolute data zone. Bits
// beyond the last valid entry are set to 1 ("padding"), matching fsck.minix.
package a2minix

import "encoding/binary"

const (
	// BlockSize is the Minix v2 zone size (1 KiB; s_log_zone_size == 0).
	BlockSize = 1024
	// InodeSize is the v2 on-disk inode size.
	InodeSize = 64
	// DirEntSize is the v2 directory entry size.
	DirEntSize = 32
	// NameLen is the max v2 filename length (-n 30).
	NameLen = 30
	// Magic is the Minix v2 superblock magic.
	Magic = 0x2478
	// SuperblockOffset is the byte offset of the superblock (zone 1).
	SuperblockOffset = 1024
	// RootIno is the root directory inode number.
	RootIno = 1
	// InodesPerBlock is how many 64 B inodes fit in one 1 KiB zone.
	InodesPerBlock = BlockSize / InodeSize
	// BitsPerBlock is how many bitmap bits fit in one 1 KiB zone.
	BitsPerBlock = BlockSize * 8

	// S_IFMT/S_IFREG/S_IFDIR are the Minix/POSIX mode type bits.
	S_IFMT  = 0o170000
	S_IFREG = 0o100000
	S_IFDIR = 0o040000
)

// Superblock is the 28-byte defined prefix of the Minix v2 superblock.
type Superblock struct {
	Ninodes       uint16
	Nzones        uint16 // 0 for v2 (see Zones)
	ImapBlocks    uint16
	ZmapBlocks    uint16
	Firstdatazone uint16
	LogZoneSize   uint16 // 0 = 1 KiB zones
	MaxSize       uint32
	Magic         uint16
	State         uint16 // 1 = clean
	Zones         uint32 // total 1 KiB zones (v2 twin of Nzones)
}

// Marshal encodes the 28-byte prefix.
func (s *Superblock) Marshal() []byte {
	b := make([]byte, 28)
	le := binary.LittleEndian
	le.PutUint16(b[0:], s.Ninodes)
	le.PutUint16(b[2:], s.Nzones)
	le.PutUint16(b[4:], s.ImapBlocks)
	le.PutUint16(b[6:], s.ZmapBlocks)
	le.PutUint16(b[8:], s.Firstdatazone)
	le.PutUint16(b[10:], s.LogZoneSize)
	le.PutUint32(b[12:], s.MaxSize)
	le.PutUint16(b[16:], s.Magic)
	le.PutUint16(b[18:], s.State)
	le.PutUint32(b[20:], s.Zones)
	return b
}

func parseSuperblock(b []byte) Superblock {
	le := binary.LittleEndian
	return Superblock{
		Ninodes:       le.Uint16(b[0:]),
		Nzones:        le.Uint16(b[2:]),
		ImapBlocks:    le.Uint16(b[4:]),
		ZmapBlocks:    le.Uint16(b[6:]),
		Firstdatazone: le.Uint16(b[8:]),
		LogZoneSize:   le.Uint16(b[10:]),
		MaxSize:       le.Uint32(b[12:]),
		Magic:         le.Uint16(b[16:]),
		State:         le.Uint16(b[18:]),
		Zones:         le.Uint32(b[20:]),
	}
}

// inode is a 64-byte Minix v2 inode.
type inode struct {
	Mode   uint16
	Nlinks uint16
	Uid    uint16
	Gid    uint16
	Size   uint32
	Atime  uint32
	Mtime  uint32
	Ctime  uint32
	Zone   [10]uint32 // 7 direct, 1 single-, 1 double-, 1 triple-indirect
}

func (i *inode) marshal() []byte {
	b := make([]byte, InodeSize)
	le := binary.LittleEndian
	le.PutUint16(b[0:], i.Mode)
	le.PutUint16(b[2:], i.Nlinks)
	le.PutUint16(b[4:], i.Uid)
	le.PutUint16(b[6:], i.Gid)
	le.PutUint32(b[8:], i.Size)
	le.PutUint32(b[12:], i.Atime)
	le.PutUint32(b[16:], i.Mtime)
	le.PutUint32(b[20:], i.Ctime)
	for k := 0; k < 10; k++ {
		le.PutUint32(b[24+4*k:], i.Zone[k])
	}
	return b
}

func parseInode(b []byte) inode {
	le := binary.LittleEndian
	var i inode
	i.Mode = le.Uint16(b[0:])
	i.Nlinks = le.Uint16(b[2:])
	i.Uid = le.Uint16(b[4:])
	i.Gid = le.Uint16(b[6:])
	i.Size = le.Uint32(b[8:])
	i.Atime = le.Uint32(b[12:])
	i.Mtime = le.Uint32(b[16:])
	i.Ctime = le.Uint32(b[20:])
	for k := 0; k < 10; k++ {
		i.Zone[k] = le.Uint32(b[24+4*k:])
	}
	return i
}

func (i *inode) isDir() bool { return i.Mode&S_IFMT == S_IFDIR }
func (i *inode) isReg() bool { return i.Mode&S_IFMT == S_IFREG }

// InodeInfo is the public view of an inode returned by Stat.
type InodeInfo struct {
	Ino    uint32
	Mode   uint16
	Nlinks uint16
	Uid    uint16
	Gid    uint16
	Size   uint32
	Atime  uint32
	Mtime  uint32
	Ctime  uint32
	IsDir  bool
}

// DirEntryInfo is one populated directory entry returned by Ls.
type DirEntryInfo struct {
	Ino   uint32
	Name  string
	IsDir bool
}
