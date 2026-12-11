package a2minix

import (
	"errors"
	"fmt"
	"strings"
)

// S_IFLNK is the Minix/POSIX symlink mode bit (the target is the inode's data).
const S_IFLNK = 0o120000

// parentOf resolves path's parent directory, requiring the entry to exist.
// (resolveParent rejects existing names, so it cannot be reused here.)
func (fs *FS) parentOf(path string) (uint32, inode, string, error) {
	parts, err := splitPath(path)
	if err != nil {
		return 0, inode{}, "", err
	}
	if len(parts) == 0 {
		return 0, inode{}, "", errors.New("a2minix: cannot operate on root")
	}
	name := parts[len(parts)-1]
	parentPath := "/" + strings.Join(parts[:len(parts)-1], "/")
	pino, pin, err := fs.resolve(parentPath)
	if err != nil {
		return 0, inode{}, "", err
	}
	if !pin.isDir() {
		return 0, inode{}, "", fmt.Errorf("a2minix: parent of %q is not a directory", path)
	}
	if _, err := fs.lookup(&pin, name); err != nil {
		return 0, inode{}, "", fmt.Errorf("a2minix: %q: no such file or directory", path)
	}
	return pino, pin, name, nil
}

// delDirent clears the directory entry name in dir (ino = 0 keeps the slot).
func (fs *FS) delDirent(dir *inode, name string) error {
	data, err := fs.readInodeData(dir)
	if err != nil {
		return err
	}
	for off := 0; off+DirEntSize <= len(data); off += DirEntSize {
		if direntName(data[off+2:off+DirEntSize]) != name {
			continue
		}
		var raw [DirEntSize]byte
		copy(data[off:off+DirEntSize], raw[:])
		return fs.writeInodeData(dir, data)
	}
	return fmt.Errorf("a2minix: %q: no such entry", name)
}

// freeInodeData frees every data zone the inode holds, then the indirect
// blocks themselves (single, double and the double-indirect children).
func (fs *FS) freeInodeData(in *inode) error {
	nblocks := (in.Size + BlockSize - 1) / BlockSize
	for i := uint32(0); i < nblocks; i++ {
		if z := fs.zoneAt(in, i); z != 0 {
			fs.freeZone(z)
			if err := fs.setZoneAt(in, i, 0); err != nil {
				return err
			}
		}
	}
	if in.Zone[7] != 0 {
		fs.freeZone(in.Zone[7])
		in.Zone[7] = 0
	}
	if in.Zone[8] != 0 {
		b, err := fs.readZone(in.Zone[8])
		if err == nil {
			for d := 0; d < 256; d++ {
				if sub := uint32(binaryLE.Uint32(b[d*4:])); sub != 0 {
					fs.freeZone(sub)
				}
			}
		}
		fs.freeZone(in.Zone[8])
		in.Zone[8] = 0
	}
	for k := 0; k < 7; k++ {
		in.Zone[k] = 0
	}
	in.Size = 0
	return nil
}

// freeIndirectIfUnused returns the single- and double-indirect blocks (and the
// double's children) to the free map when the file no longer needs them.
// keep is the number of data blocks that remain.
func (fs *FS) freeIndirectIfUnused(in *inode, keep uint32) error {
	if in.Zone[8] != 0 && keep <= 7+256 {
		if b, err := fs.readZone(in.Zone[8]); err == nil {
			for d := 0; d < 256; d++ {
				if sub := binaryLE.Uint32(b[d*4:]); sub != 0 {
					fs.freeZone(sub)
				}
			}
		}
		fs.freeZone(in.Zone[8])
		in.Zone[8] = 0
	}
	if in.Zone[7] != 0 && keep <= 7 {
		fs.freeZone(in.Zone[7])
		in.Zone[7] = 0
	}
	return nil
}

// freeInode returns the inode to the bitmap and blanks it.
func (fs *FS) freeInode(ino uint32, in *inode) error {
	if ino < 1 || ino >= uint32(fs.g.ninodes) {
		return fmt.Errorf("a2minix: inode %d out of range", ino)
	}
	if err := fs.freeInodeData(in); err != nil {
		return err
	}
	clearBit(fs.imap, ino)
	return fs.writeInode(ino, inode{})
}

// Remove unlinks a regular file or symlink. A directory is refused: use
// Rmdir, which fails unless the directory is empty.
func (fs *FS) Remove(path string) error {
	ino, in, err := fs.resolve(path)
	if err != nil {
		return err
	}
	if in.isDir() {
		return fmt.Errorf("a2minix: %q is a directory (use rmdir)", path)
	}
	pino, pin, name, err := fs.parentOf(path)
	if err != nil {
		return err
	}
	if err := fs.delDirent(&pin, name); err != nil {
		return err
	}
	if err := fs.writeInode(pino, pin); err != nil {
		return err
	}
	// A hard link (A2-894) only drops one name: the inode and its data go away
	// when the last name does, which is what fsck counts.
	if in.Nlinks > 1 {
		in.Nlinks--
		if err := fs.writeInode(ino, in); err != nil {
			return err
		}
		return fs.flushMeta()
	}
	if err := fs.freeInode(ino, &in); err != nil {
		return err
	}
	return fs.flushMeta()
}

// Rmdir removes an empty directory and its "." / ".." zone.
func (fs *FS) Rmdir(path string) error {
	ino, in, err := fs.resolve(path)
	if err != nil {
		return err
	}
	if !in.isDir() {
		return fmt.Errorf("a2minix: %q is not a directory", path)
	}
	if ino == RootIno {
		return errors.New("a2minix: cannot remove the root directory")
	}
	entries, err := fs.Ls(path)
	if err != nil {
		return err
	}
	if len(entries) != 0 {
		return fmt.Errorf("a2minix: %q is not empty (%d entries)", path, len(entries))
	}
	pino, pin, name, err := fs.parentOf(path)
	if err != nil {
		return err
	}
	if err := fs.delDirent(&pin, name); err != nil {
		return err
	}
	if pin.Nlinks > 0 {
		pin.Nlinks--
	}
	if err := fs.writeInode(pino, pin); err != nil {
		return err
	}
	if err := fs.freeInode(ino, &in); err != nil {
		return err
	}
	return fs.flushMeta()
}

// Chmod replaces the permission bits, keeping the inode type.
func (fs *FS) Chmod(path string, mode uint16) error {
	ino, in, err := fs.resolve(path)
	if err != nil {
		return err
	}
	in.Mode = (in.Mode & S_IFMT) | (mode & 0o7777)
	if err := fs.writeInode(ino, in); err != nil {
		return err
	}
	return fs.flushMeta()
}

// Chown sets uid and gid. On this filesystem gid doubles as the ProDOS aux
// type / load address (A2-590), stored verbatim -- no 0 -> $0800 rule.
func (fs *FS) Chown(path string, uid, gid uint16) error {
	ino, in, err := fs.resolve(path)
	if err != nil {
		return err
	}
	in.Uid, in.Gid = uid, gid
	if err := fs.writeInode(ino, in); err != nil {
		return err
	}
	return fs.flushMeta()
}

// Link creates a hard link at path naming the existing file target: one inode
// with two names (nlinks + 1), which is what the workstation image wants for
// halt/shutdown and reboot/bye (A2-894). Directories are refused (Minix v2 has
// no directory hard links) and so is an existing name, like every other op.
func (fs *FS) Link(target, path string) error {
	tino, tin, err := fs.resolve(target)
	if err != nil {
		return err
	}
	if tin.isDir() {
		return fmt.Errorf("a2minix: cannot hard-link a directory (%q)", target)
	}
	pino, pin, name, err := fs.resolveParent(path)
	if err != nil {
		return err
	}
	// No new inode, but the directory may need one more zone for the name.
	if err := fs.room(1, 0); err != nil {
		return err
	}
	if err := fs.addDirent(&pin, tino, name); err != nil {
		return err
	}
	if err := fs.writeInode(pino, pin); err != nil {
		return err
	}
	tin.Nlinks++
	if err := fs.writeInode(tino, tin); err != nil {
		return err
	}
	return fs.flushMeta()
}

// Symlink creates a symlink at path whose data is target.
func (fs *FS) Symlink(path, target string) error {
	if len(target) > BlockSize {
		return errors.New("a2minix: symlink target too long")
	}
	pino, pin, name, err := fs.resolveParent(path)
	if err != nil {
		return err
	}
	if err := fs.room(2, 1); err != nil {
		return err
	}
	ino := fs.allocInode()
	if ino == 0 {
		return errors.New("a2minix: out of inodes")
	}
	link := inode{Mode: S_IFLNK | 0o777, Nlinks: 1}
	if err := fs.writeInodeData(&link, []byte(target)); err != nil {
		clearBit(fs.imap, ino)
		return err
	}
	if err := fs.writeInode(ino, link); err != nil {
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

// room refuses a write up front when the image cannot hold it, so a failed
// write cannot leave allocated zones or inodes behind.
func (fs *FS) room(blocks uint32, inodes uint32) error {
	_, freeZ, _, freeI := fs.Usage()
	if freeZ < blocks+1 {
		return fmt.Errorf("a2minix: out of zones (need %d, %d free)", blocks+1, freeZ)
	}
	if freeI < inodes {
		return fmt.Errorf("a2minix: out of inodes (need %d, %d free)", inodes, freeI)
	}
	return nil
}

// Put writes a regular file with an explicit mode/uid/gid.
func (fs *FS) Put(path string, data []byte, mode uint16, uid, gid uint16) error {
	if err := fs.room(uint32((len(data)+BlockSize-1)/BlockSize)+2, 1); err != nil {
		return err
	}
	if err := fs.WriteFileAt(path, data, mode&0o7777, 0, gid); err != nil {
		return err
	}
	ino, in, err := fs.resolve(path)
	if err != nil {
		return err
	}
	in.Uid, in.Mode = uid, (in.Mode&S_IFMT)|(mode&0o7777)
	if err := fs.writeInode(ino, in); err != nil {
		return err
	}
	return fs.flushMeta()
}

// Truncate sets a file's size, zero-filling an extension and freeing the
// zones a shrink drops (writeInodeData alone never frees).
func (fs *FS) Truncate(path string, size uint32) error {
	ino, in, err := fs.resolve(path)
	if err != nil {
		return err
	}
	if in.isDir() {
		return fmt.Errorf("a2minix: %q is a directory", path)
	}
	data, err := fs.readInodeData(&in)
	if err != nil {
		return err
	}
	if uint32(len(data)) > size {
		data = data[:size]
	} else {
		data = append(data, make([]byte, size-uint32(len(data)))...)
	}
	keep := (size + BlockSize - 1) / BlockSize
	old := (in.Size + BlockSize - 1) / BlockSize
	// A2-641: refuse before allocating, so a failed grow leaves fsck clean.
	if keep > old {
		if err := fs.room(keep-old+1, 1); err != nil {
			return err
		}
	}
	if err := fs.writeInodeData(&in, data); err != nil {
		return err
	}
	for i := keep; i < old; i++ {
		if z := fs.zoneAt(&in, i); z != 0 {
			fs.freeZone(z)
			if err := fs.setZoneAt(&in, i, 0); err != nil {
				return err
			}
		}
	}
	// A2-641: the indirect blocks the smaller file no longer needs must go back
	// to the free map too, or a truncate-shrank file leaks them.
	if err := fs.freeIndirectIfUnused(&in, keep); err != nil {
		return err
	}
	if err := fs.writeInode(ino, in); err != nil {
		return err
	}
	return fs.flushMeta()
}
