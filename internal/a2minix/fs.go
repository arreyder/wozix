package a2minix

import (
	"encoding/binary"
	"errors"
	"fmt"
	"os"
	"sort"
	"strings"
)

// geometry is the derived on-disk layout for a given volume size.
type geometry struct {
	ninodes    uint32
	imapBlocks uint32
	zmapBlocks uint32
	inodeBlks  uint32
	firstdata  uint32
	zones      uint32
}

func computeGeometry(zones uint32, ninodes uint16) (geometry, error) {
	var g geometry
	if zones < 16 {
		return g, fmt.Errorf("a2minix: volume too small (%d zones)", zones)
	}
	if ninodes < 2 {
		return g, errors.New("a2minix: need at least 2 inodes")
	}
	g.zones = zones
	g.ninodes = uint32(ninodes)
	g.imapBlocks = (g.ninodes + 1 + BitsPerBlock - 1) / BitsPerBlock
	g.zmapBlocks = (zones + 1 + BitsPerBlock - 1) / BitsPerBlock
	g.inodeBlks = (g.ninodes*InodeSize + BlockSize - 1) / BlockSize
	g.firstdata = 2 + g.imapBlocks + g.zmapBlocks + g.inodeBlks
	if g.firstdata >= zones {
		return g, fmt.Errorf("a2minix: metadata (%d zones) does not fit in %d zones", g.firstdata, zones)
	}
	return g, nil
}

// MkfsOptions configures Mkfs. Zero fields take defaults (1024 zones / 352
// inodes, matching mkfs.minix -2 -n 30 on a 1 MiB image).
type MkfsOptions struct {
	Inodes uint16
	Zones  uint32
}

// FS is an open Minix v2 image.
type FS struct {
	f    *os.File
	sb   Superblock
	g    geometry
	imap []byte
	zmap []byte
	// state is the on-disk s_state loaded at Open (1 = clean, 0 = dirty);
	// Fsck reports it verbatim. readonly images are opened O_RDONLY and
	// never write (no flushMeta, no s_state rewrite, no atime/mtime).
	state    uint16
	readonly bool
}

func (g geometry) inodeOffset(ino uint32) int64 {
	return int64(2+g.imapBlocks+g.zmapBlocks)*BlockSize + int64(ino-1)*InodeSize
}

// Mkfs creates and formats a fresh Minix v2 image with a root directory.
func Mkfs(imagePath string, opts MkfsOptions) error {
	zones := opts.Zones
	if zones == 0 {
		zones = 1024
	}
	ninodes := opts.Inodes
	if ninodes == 0 {
		n := zones / 3
		if n < 16 {
			n = 16
		}
		if n > 0xffff {
			n = 0xffff
		}
		ninodes = uint16(n)
	}
	g, err := computeGeometry(zones, ninodes)
	if err != nil {
		return err
	}
	sb := Superblock{
		Ninodes:       uint16(g.ninodes),
		Nzones:        0,
		ImapBlocks:    uint16(g.imapBlocks),
		ZmapBlocks:    uint16(g.zmapBlocks),
		Firstdatazone: uint16(g.firstdata),
		LogZoneSize:   0,
		MaxSize:       0x7fffffff,
		Magic:         Magic,
		State:         1,
		Zones:         zones,
	}
	imap := make([]byte, g.imapBlocks*BlockSize)
	zmap := make([]byte, g.zmapBlocks*BlockSize)
	setBit(imap, 0)
	setBit(imap, 1) // root inode
	for b := g.ninodes + 1; b < uint32(len(imap))*8; b++ {
		setBit(imap, b)
	}
	setBit(zmap, 0)
	setBit(zmap, 1) // zone == firstdata -> bit 1
	for b := zones - g.firstdata + 1; b < uint32(len(zmap))*8; b++ {
		setBit(zmap, b)
	}

	f, err := os.OpenFile(imagePath, os.O_RDWR|os.O_CREATE|os.O_TRUNC, 0o644)
	if err != nil {
		return err
	}
	defer f.Close()
	if err := f.Truncate(int64(zones) * BlockSize); err != nil {
		return err
	}
	if _, err := f.WriteAt(sb.Marshal(), SuperblockOffset); err != nil {
		return err
	}
	if _, err := f.WriteAt(imap, int64(2)*BlockSize); err != nil {
		return err
	}
	if _, err := f.WriteAt(zmap, int64(2+g.imapBlocks)*BlockSize); err != nil {
		return err
	}
	// Root inode + root directory (`.`, `..` both point at root).
	// Gid 0 = "no ProDOS aux" (A2-590/A2-593): a fresh inode must not carry a
	// stale load address, and a 0 gid is refused by the loader for an
	// executable rather than substituted with $0800.
	root := inode{Mode: S_IFDIR | 0o755, Nlinks: 2, Gid: 0,
		Size: 2 * DirEntSize, Zone: [10]uint32{g.firstdata}}
	if _, err := f.WriteAt(root.marshal(), g.inodeOffset(RootIno)); err != nil {
		return err
	}
	var dir [2 * DirEntSize]byte
	binary.LittleEndian.PutUint16(dir[0:], RootIno)
	dir[2] = '.'
	binary.LittleEndian.PutUint16(dir[DirEntSize:], RootIno)
	copy(dir[DirEntSize+2:], "..")
	if _, err := f.WriteAt(dir[:], int64(g.firstdata)*BlockSize); err != nil {
		return err
	}
	return f.Sync()
}

// Open opens an existing Minix v2 image read/write. Per the Minix
// convention (docs/architecture/minix-v2-vfs.md s_state: 1 = clean set by
// fsck/shutdown, 0 = mounted-dirty; the kernel RW core writes clean on
// sync/flush in minix_rw.c), a read/write session leaves s_state=0 on
// disk while mounted and restores 1 on a clean Close. A crash mid-session
// therefore leaves an honestly dirty image for fsck to report.
func Open(imagePath string) (*FS, error) {
	return open(imagePath, false)
}

// OpenRO opens an existing Minix v2 image read-only: the file is opened
// O_RDONLY and no code path through this FS ever writes to it. Use it for
// every inspection command (fsck, ls, cat, stat, export, diff) so the
// checker never erases the evidence it is asked to check (A2-700).
func OpenRO(imagePath string) (*FS, error) {
	return open(imagePath, true)
}

func open(imagePath string, readonly bool) (*FS, error) {
	flag := os.O_RDWR
	if readonly {
		flag = os.O_RDONLY
	}
	f, err := os.OpenFile(imagePath, flag, 0)
	if err != nil {
		return nil, err
	}
	sbBuf := make([]byte, 28)
	if _, err := f.ReadAt(sbBuf, SuperblockOffset); err != nil {
		f.Close()
		return nil, err
	}
	sb := parseSuperblock(sbBuf)
	if sb.Magic != Magic {
		f.Close()
		return nil, fmt.Errorf("a2minix: bad magic 0x%04x (want 0x%04x)", sb.Magic, Magic)
	}
	if sb.LogZoneSize != 0 {
		f.Close()
		return nil, fmt.Errorf("a2minix: unsupported s_log_zone_size %d", sb.LogZoneSize)
	}
	fs := &FS{f: f, sb: sb, state: sb.State, readonly: readonly}
	g, err := computeGeometry(sb.Zones, sb.Ninodes)
	if err != nil {
		f.Close()
		return nil, err
	}
	if sb.Firstdatazone != uint16(g.firstdata) {
		// Trust the on-disk geometry but still sanity-check the magic fields.
		g.firstdata = uint32(sb.Firstdatazone)
		g.imapBlocks = uint32(sb.ImapBlocks)
		g.zmapBlocks = uint32(sb.ZmapBlocks)
	}
	fs.g = g
	fs.imap = make([]byte, g.imapBlocks*BlockSize)
	fs.zmap = make([]byte, g.zmapBlocks*BlockSize)
	if _, err := f.ReadAt(fs.imap, int64(2)*BlockSize); err != nil {
		f.Close()
		return nil, err
	}
	if _, err := f.ReadAt(fs.zmap, int64(2+g.imapBlocks)*BlockSize); err != nil {
		f.Close()
		return nil, err
	}
	return fs, nil
}

// Close flushes metadata and closes the image. A read-only FS closes
// without writing anything. A read/write FS marks the image clean
// (s_state=1) as part of the clean-close flush, matching the kernel's
// sync/shutdown convention.
func (fs *FS) Close() error {
	if fs.f == nil {
		return nil
	}
	if fs.readonly {
		err := fs.f.Close()
		fs.f = nil
		return err
	}
	if err := fs.flushMetaState(1); err != nil {
		fs.f.Close()
		fs.f = nil
		return err
	}
	err := fs.f.Close()
	fs.f = nil
	return err
}

// Readonly reports whether this FS was opened read-only.
func (fs *FS) Readonly() bool { return fs.readonly }

// Geometry returns (zones, inodes, firstdatazone) for reporting/tests.
func (fs *FS) Geometry() (zones, inodes, firstdata uint32) {
	return fs.g.zones, fs.g.ninodes, fs.g.firstdata
}

// Usage returns the allocated and free counts read from the on-disk bitmaps
// (A2-577). Used inodes exclude the reserved bit 0 and include the root inode;
// used zones count data zones only -- the metadata zones in [0, firstdata) are
// always allocated and are not tracked by the zone bitmap. freeZones is
// therefore the number of allocatable data zones still available.
func (fs *FS) Usage() (usedZones, freeZones, usedInodes, freeInodes uint32) {
	for b := uint32(1); b <= fs.g.ninodes; b++ {
		if testBit(fs.imap, b) {
			usedInodes++
		}
	}
	if fs.g.zones > fs.g.firstdata {
		data := fs.g.zones - fs.g.firstdata
		for b := uint32(1); b <= data; b++ {
			if testBit(fs.zmap, b) {
				usedZones++
			}
		}
		freeZones = data - usedZones
	}
	freeInodes = fs.g.ninodes - usedInodes
	return
}

// flushMeta persists metadata after a write operation, leaving the
// on-disk s_state dirty (0 = mounted RW) until Close marks it clean.
func (fs *FS) flushMeta() error {
	return fs.flushMetaState(0)
}

func (fs *FS) flushMetaState(state uint16) error {
	if fs.readonly {
		return errors.New("a2minix: image opened read-only")
	}
	sb := fs.sb
	sb.Magic = Magic
	sb.State = state
	fs.sb.State = state
	if _, err := fs.f.WriteAt(sb.Marshal(), SuperblockOffset); err != nil {
		return err
	}
	if _, err := fs.f.WriteAt(fs.imap, int64(2)*BlockSize); err != nil {
		return err
	}
	if _, err := fs.f.WriteAt(fs.zmap, int64(2+fs.g.imapBlocks)*BlockSize); err != nil {
		return err
	}
	return nil
}

func setBit(b []byte, n uint32)   { b[n/8] |= 1 << (n % 8) }
func clearBit(b []byte, n uint32) { b[n/8] &^= 1 << (n % 8) }
func testBit(b []byte, n uint32) bool {
	return b[n/8]&(1<<(n%8)) != 0
}

// allocInode returns a free inode number (>0), or 0 when full.
func (fs *FS) allocInode() uint32 {
	for n := uint32(1); n <= fs.g.ninodes; n++ {
		if !testBit(fs.imap, n) {
			setBit(fs.imap, n)
			return n
		}
	}
	return 0
}

// allocZone returns a free absolute data zone, or 0 when full.
func (fs *FS) allocZone() uint32 {
	maxBit := fs.g.zones - fs.g.firstdata // data zones -> bits 1..maxBit
	for bit := uint32(1); bit <= maxBit; bit++ {
		if !testBit(fs.zmap, bit) {
			setBit(fs.zmap, bit)
			return fs.g.firstdata + bit - 1
		}
	}
	return 0
}

func (fs *FS) freeZone(z uint32) {
	if z >= fs.g.firstdata {
		clearBit(fs.zmap, z-fs.g.firstdata+1)
	}
}

func (fs *FS) readZone(z uint32) ([]byte, error) {
	b := make([]byte, BlockSize)
	if z == 0 {
		return b, nil
	}
	_, err := fs.f.ReadAt(b, int64(z)*BlockSize)
	return b, err
}

func (fs *FS) writeZone(z uint32, b []byte) error {
	if fs.readonly {
		return errors.New("a2minix: image opened read-only")
	}
	blk := make([]byte, BlockSize)
	copy(blk, b)
	_, err := fs.f.WriteAt(blk, int64(z)*BlockSize)
	return err
}

func (fs *FS) readInode(ino uint32) (inode, error) {
	if ino < 1 || ino > fs.g.ninodes {
		return inode{}, fmt.Errorf("a2minix: inode %d out of range", ino)
	}
	b := make([]byte, InodeSize)
	if _, err := fs.f.ReadAt(b, fs.g.inodeOffset(ino)); err != nil {
		return inode{}, err
	}
	return parseInode(b), nil
}

func (fs *FS) writeInode(ino uint32, in inode) error {
	if fs.readonly {
		return errors.New("a2minix: image opened read-only")
	}
	_, err := fs.f.WriteAt(in.marshal(), fs.g.inodeOffset(ino))
	return err
}

// zoneAt returns the absolute zone backing logical block idx (0 = hole).
func (fs *FS) zoneAt(in *inode, idx uint32) uint32 {
	if idx < 7 {
		return in.Zone[idx]
	}
	if idx < 7+256 {
		if in.Zone[7] == 0 {
			return 0
		}
		b, err := fs.readZone(in.Zone[7])
		if err != nil {
			return 0
		}
		return binary.LittleEndian.Uint32(b[(idx-7)*4:])
	}
	if idx < 7+256+256*256 {
		if in.Zone[8] == 0 {
			return 0
		}
		b, err := fs.readZone(in.Zone[8])
		if err != nil {
			return 0
		}
		d := (idx - 7 - 256) / 256
		sub := binary.LittleEndian.Uint32(b[d*4:])
		if sub == 0 {
			return 0
		}
		b2, err := fs.readZone(sub)
		if err != nil {
			return 0
		}
		return binary.LittleEndian.Uint32(b2[((idx-7-256)%256)*4:])
	}
	return 0
}

// setZoneAt maps logical block idx to zone z, allocating indirect blocks.
func (fs *FS) setZoneAt(in *inode, idx, z uint32) error {
	if idx < 7 {
		in.Zone[idx] = z
		return nil
	}
	if idx < 7+256 {
		if in.Zone[7] == 0 {
			ind := fs.allocZone()
			if ind == 0 {
				return errors.New("a2minix: out of zones (single-indirect)")
			}
			in.Zone[7] = ind
		}
		b, err := fs.readZone(in.Zone[7])
		if err != nil {
			return err
		}
		binary.LittleEndian.PutUint32(b[(idx-7)*4:], z)
		return fs.writeZone(in.Zone[7], b)
	}
	if idx < 7+256+256*256 {
		if in.Zone[8] == 0 {
			dbl := fs.allocZone()
			if dbl == 0 {
				return errors.New("a2minix: out of zones (double-indirect)")
			}
			in.Zone[8] = dbl
		}
		b, err := fs.readZone(in.Zone[8])
		if err != nil {
			return err
		}
		d := (idx - 7 - 256) / 256
		sub := binary.LittleEndian.Uint32(b[d*4:])
		if sub == 0 {
			sub = fs.allocZone()
			if sub == 0 {
				return errors.New("a2minix: out of zones (double-indirect child)")
			}
			binary.LittleEndian.PutUint32(b[d*4:], sub)
			if err := fs.writeZone(in.Zone[8], b); err != nil {
				return err
			}
		}
		b2, err := fs.readZone(sub)
		if err != nil {
			return err
		}
		binary.LittleEndian.PutUint32(b2[((idx-7-256)%256)*4:], z)
		return fs.writeZone(sub, b2)
	}
	return errors.New("a2minix: file too large (triple-indirect unsupported)")
}

// readInodeData returns the full contents of a regular file or directory.
func (fs *FS) readInodeData(in *inode) ([]byte, error) {
	out := make([]byte, in.Size)
	nblocks := (int(in.Size) + BlockSize - 1) / BlockSize
	for i := 0; i < nblocks; i++ {
		z := fs.zoneAt(in, uint32(i))
		if z == 0 {
			continue
		}
		b, err := fs.readZone(z)
		if err != nil {
			return nil, err
		}
		n := BlockSize
		if (i+1)*BlockSize > len(out) {
			n = len(out) - i*BlockSize
		}
		copy(out[i*BlockSize:], b[:n])
	}
	return out, nil
}

// writeInodeData writes data, reusing existing zones and allocating new ones.
func (fs *FS) writeInodeData(in *inode, data []byte) error {
	nblocks := (len(data) + BlockSize - 1) / BlockSize
	for i := 0; i < nblocks; i++ {
		z := fs.zoneAt(in, uint32(i))
		if z == 0 {
			z = fs.allocZone()
			if z == 0 {
				return errors.New("a2minix: out of zones")
			}
			if err := fs.setZoneAt(in, uint32(i), z); err != nil {
				return err
			}
		}
		end := (i + 1) * BlockSize
		if end > len(data) {
			end = len(data)
		}
		if err := fs.writeZone(z, data[i*BlockSize:end]); err != nil {
			return err
		}
	}
	in.Size = uint32(len(data))
	return nil
}

func direntName(raw []byte) string {
	for i, c := range raw {
		if c == 0 {
			return string(raw[:i])
		}
	}
	return string(raw[:NameLen])
}

func nameOK(name string) bool {
	if len(name) < 1 || len(name) > NameLen {
		return false
	}
	if name == "." || name == ".." {
		return false
	}
	if strings.ContainsAny(name, "/\x00") {
		return false
	}
	return true
}

func splitPath(p string) ([]string, error) {
	p = strings.Trim(p, "/")
	if p == "" {
		return nil, nil
	}
	parts := strings.Split(p, "/")
	for _, s := range parts {
		if s == "" || s == "." || s == ".." {
			return nil, fmt.Errorf("a2minix: invalid path component %q", s)
		}
	}
	return parts, nil
}

// resolve walks a path to its inode.
func (fs *FS) resolve(path string) (uint32, inode, error) {
	parts, err := splitPath(path)
	if err != nil {
		return 0, inode{}, err
	}
	ino := uint32(RootIno)
	in, err := fs.readInode(ino)
	if err != nil {
		return 0, inode{}, err
	}
	for _, name := range parts {
		if !in.isDir() {
			return 0, inode{}, fmt.Errorf("a2minix: %q is not a directory", name)
		}
		child, err := fs.lookup(&in, name)
		if err != nil {
			return 0, inode{}, err
		}
		in, err = fs.readInode(child)
		if err != nil {
			return 0, inode{}, err
		}
		ino = child
	}
	return ino, in, nil
}

func (fs *FS) lookup(dir *inode, name string) (uint32, error) {
	data, err := fs.readInodeData(dir)
	if err != nil {
		return 0, err
	}
	for off := 0; off+DirEntSize <= len(data); off += DirEntSize {
		ino := binary.LittleEndian.Uint16(data[off:])
		if ino == 0 {
			continue
		}
		if direntName(data[off+2:off+DirEntSize]) == name {
			return uint32(ino), nil
		}
	}
	return 0, fmt.Errorf("a2minix: %q: not found", name)
}

// resolveParent returns the parent directory inode and the final component.
func (fs *FS) resolveParent(path string) (uint32, inode, string, error) {
	parts, err := splitPath(path)
	if err != nil {
		return 0, inode{}, "", err
	}
	if len(parts) == 0 {
		return 0, inode{}, "", errors.New("a2minix: cannot operate on root")
	}
	name := parts[len(parts)-1]
	if !nameOK(name) {
		return 0, inode{}, "", fmt.Errorf("a2minix: invalid name %q", name)
	}
	parentPath := "/" + strings.Join(parts[:len(parts)-1], "/")
	pino, pin, err := fs.resolve(parentPath)
	if err != nil {
		return 0, inode{}, "", err
	}
	if !pin.isDir() {
		return 0, inode{}, "", fmt.Errorf("a2minix: parent of %q is not a directory", path)
	}
	if _, err := fs.lookup(&pin, name); err == nil {
		return 0, inode{}, "", fmt.Errorf("a2minix: %q: already exists", name)
	}
	return pino, pin, name, nil
}

// addDirent inserts (childIno, name) into directory in.
func (fs *FS) addDirent(in *inode, childIno uint32, name string) error {
	data, err := fs.readInodeData(in)
	if err != nil {
		return err
	}
	slot := -1
	for off := 0; off+DirEntSize <= len(data); off += DirEntSize {
		if binary.LittleEndian.Uint16(data[off:]) == 0 {
			slot = off
			break
		}
	}
	if slot < 0 {
		slot = len(data)
		data = append(data, make([]byte, DirEntSize)...)
	}
	var raw [DirEntSize]byte
	binary.LittleEndian.PutUint16(raw[0:], uint16(childIno))
	copy(raw[2:], name)
	copy(data[slot:], raw[:])
	return fs.writeInodeData(in, data)
}

// Mkdir creates a directory at path with the given permission bits.
func (fs *FS) Mkdir(path string, mode uint16) error {
	// A2-641: one inode and at least one zone; refuse before mutating.
	if err := fs.room(2, 1); err != nil {
		return err
	}
	return fs.MkdirAt(path, mode, 0, 0)
}

// MkdirAt is Mkdir with an explicit mtime/ctime (A2-575 ProDOS import) and
// gid (A2-590/A2-593: the ProDOS aux type / load address, stored verbatim --
// no 0 -> $0800 substitution; the loader refuses gid 0 for an executable
// exactly as today's kernel refuses aux 0).
func (fs *FS) MkdirAt(path string, mode uint16, mtime uint32, gid uint16) error {
	pino, pin, name, err := fs.resolveParent(path)
	if err != nil {
		return err
	}
	ino := fs.allocInode()
	if ino == 0 {
		return errors.New("a2minix: out of inodes")
	}
	z := fs.allocZone()
	if z == 0 {
		clearBit(fs.imap, ino)
		return errors.New("a2minix: out of zones")
	}
	dir := inode{Mode: S_IFDIR | (mode & 0o7777), Nlinks: 2, Mtime: mtime, Ctime: mtime, Gid: gid,
		Size: 2 * DirEntSize, Zone: [10]uint32{z}}
	if err := fs.writeInode(ino, dir); err != nil {
		return err
	}
	var data [2 * DirEntSize]byte
	binary.LittleEndian.PutUint16(data[0:], uint16(ino))
	data[2] = '.'
	binary.LittleEndian.PutUint16(data[DirEntSize:], uint16(pino))
	copy(data[DirEntSize+2:], "..")
	if err := fs.writeZone(z, data[:]); err != nil {
		return err
	}
	if err := fs.addDirent(&pin, ino, name); err != nil {
		return err
	}
	pin.Nlinks++
	if err := fs.writeInode(pino, pin); err != nil {
		return err
	}
	return fs.flushMeta()
}

// WriteFile creates a regular file at path with the given contents and mode.
func (fs *FS) WriteFile(path string, data []byte, mode uint16) error {
	return fs.WriteFileAt(path, data, mode, 0, 0)
}

// WriteFileAt is WriteFile with an explicit mtime/ctime (A2-575 ProDOS import)
// and gid (A2-590/A2-593: the ProDOS aux type / load address, stored
// verbatim, including 0).
func (fs *FS) WriteFileAt(path string, data []byte, mode uint16, mtime uint32, gid uint16) error {
	pino, pin, name, err := fs.resolveParent(path)
	if err != nil {
		return err
	}
	ino := fs.allocInode()
	if ino == 0 {
		return errors.New("a2minix: out of inodes")
	}
	f := inode{Mode: S_IFREG | (mode & 0o7777), Nlinks: 1, Gid: gid,
		Mtime: mtime, Ctime: mtime}
	if err := fs.writeInodeData(&f, data); err != nil {
		return err
	}
	if err := fs.writeInode(ino, f); err != nil {
		return err
	}
	if err := fs.addDirent(&pin, ino, name); err != nil {
		return err
	}
	if err := fs.writeInode(pino, pin); err != nil {
		return err
	}
	return fs.flushMeta()
}

// Ls lists the entries in the directory at path (excluding . and ..).
func (fs *FS) Ls(path string) ([]DirEntryInfo, error) {
	_, in, err := fs.resolve(path)
	if err != nil {
		return nil, err
	}
	if !in.isDir() {
		return nil, fmt.Errorf("a2minix: %q is not a directory", path)
	}
	data, err := fs.readInodeData(&in)
	if err != nil {
		return nil, err
	}
	var out []DirEntryInfo
	for off := 0; off+DirEntSize <= len(data); off += DirEntSize {
		ino := binary.LittleEndian.Uint16(data[off:])
		if ino == 0 {
			continue
		}
		name := direntName(data[off+2 : off+DirEntSize])
		if name == "." || name == ".." {
			continue
		}
		isDir := false
		if c, e := fs.readInode(uint32(ino)); e == nil {
			isDir = c.isDir()
		}
		out = append(out, DirEntryInfo{Ino: uint32(ino), Name: name, IsDir: isDir})
	}
	sort.Slice(out, func(a, b int) bool { return out[a].Name < out[b].Name })
	return out, nil
}

// Cat returns the full byte contents of the regular file at path.
func (fs *FS) Cat(path string) ([]byte, error) {
	_, in, err := fs.resolve(path)
	if err != nil {
		return nil, err
	}
	if in.isDir() {
		return nil, fmt.Errorf("a2minix: %q is a directory", path)
	}
	return fs.readInodeData(&in)
}

// Stat returns inode metadata for path.
func (fs *FS) Stat(path string) (InodeInfo, error) {
	ino, in, err := fs.resolve(path)
	if err != nil {
		return InodeInfo{}, err
	}
	return InodeInfo{
		Ino:    ino,
		Mode:   in.Mode,
		Nlinks: in.Nlinks,
		Uid:    in.Uid,
		Gid:    in.Gid,
		Size:   in.Size,
		Atime:  in.Atime,
		Mtime:  in.Mtime,
		Ctime:  in.Ctime,
		IsDir:  in.isDir(),
	}, nil
}
