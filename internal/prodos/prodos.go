// Package prodos reads and minimally edits ProDOS 8 block images (.po/.hdv,
// blocks in ProDOS order). It deliberately supports only what apple2-lab
// needs natively: directory walking (for inspection and tests) and
// timestamp normalization (for reproducible images). File creation and
// import are delegated to AppleCommander.
//
// Reference: ProDOS 8 Technical Reference Manual, chapter B.2 (directory
// file format) and B.4.2.2 (date/time format).
package prodos

import (
	"encoding/binary"
	"errors"
	"fmt"
	"strings"
	"time"
)

const BlockSize = 512

// Storage types (high nibble of the first entry byte).
const (
	StorageDeleted  = 0x0
	StorageSeedling = 0x1
	StorageSapling  = 0x2
	StorageTree     = 0x3
	StoragePascal   = 0x4
	StorageExtended = 0x5
	StorageSubdir   = 0xD
	StorageSubHdr   = 0xE
	StorageVolHdr   = 0xF
)

// Entry is a parsed directory entry.
type Entry struct {
	Path        string    `json:"path"`
	Name        string    `json:"name"`
	StorageType int       `json:"storage_type"`
	FileType    byte      `json:"file_type"`
	AuxType     uint16    `json:"aux_type"`
	KeyBlock    uint16    `json:"key_block"`
	BlocksUsed  uint16    `json:"blocks_used"`
	EOF         uint32    `json:"eof"`
	Access      byte      `json:"access"`
	Created     time.Time `json:"created"`
	Modified    time.Time `json:"modified"`
}

// Image is a ProDOS block image held in memory.
type Image struct {
	Data []byte
}

// VolumeName returns the volume directory name.
func (im *Image) VolumeName() (string, error) {
	b, err := im.block(2)
	if err != nil {
		return "", err
	}
	if b[4]>>4 != StorageVolHdr {
		return "", errors.New("block 2 is not a ProDOS volume directory")
	}
	return string(b[5 : 5+int(b[4]&0x0F)]), nil
}

// TotalBlocks returns the volume header's block count.
func (im *Image) TotalBlocks() (int, error) {
	b, err := im.block(2)
	if err != nil {
		return 0, err
	}
	return int(binary.LittleEndian.Uint16(b[4+0x25:])), nil
}

func (im *Image) block(n int) ([]byte, error) {
	off := n * BlockSize
	if n < 0 || off+BlockSize > len(im.Data) {
		return nil, fmt.Errorf("block %d out of range", n)
	}
	return im.Data[off : off+BlockSize], nil
}

// visit calls fn for every entry slot (including headers) of the directory
// whose key block is key. fn receives the raw entry bytes.
func (im *Image) visit(key uint16, fn func(entry []byte, isHeader bool) error) error {
	blk := key
	seen := map[uint16]bool{}
	first := true
	var entLen, perBlock int
	for blk != 0 {
		if seen[blk] {
			return fmt.Errorf("directory block loop at %d", blk)
		}
		seen[blk] = true
		b, err := im.block(int(blk))
		if err != nil {
			return err
		}
		if first {
			entLen, perBlock = int(b[4+0x1F]), int(b[4+0x20])
			if entLen < 0x27 || perBlock == 0 || 4+entLen*perBlock > BlockSize {
				return fmt.Errorf("implausible directory header in block %d", blk)
			}
		}
		for i := 0; i < perBlock; i++ {
			e := b[4+i*entLen : 4+(i+1)*entLen]
			if err := fn(e, first && i == 0); err != nil {
				return err
			}
		}
		first = false
		blk = binary.LittleEndian.Uint16(b[2:])
	}
	return nil
}

// Walk returns every live file entry, recursing into subdirectories.
func (im *Image) Walk() ([]Entry, error) {
	var out []Entry
	var walk func(key uint16, prefix string, depth int) error
	walk = func(key uint16, prefix string, depth int) error {
		if depth > 16 {
			return errors.New("directory nesting too deep")
		}
		var subdirs []Entry
		err := im.visit(key, func(e []byte, hdr bool) error {
			st := int(e[0] >> 4)
			if hdr || st == StorageDeleted {
				return nil
			}
			n := int(e[0] & 0x0F)
			ent := Entry{
				Name:        string(e[1 : 1+n]),
				StorageType: st,
				FileType:    e[0x10],
				KeyBlock:    binary.LittleEndian.Uint16(e[0x11:]),
				BlocksUsed:  binary.LittleEndian.Uint16(e[0x13:]),
				EOF:         uint32(e[0x15]) | uint32(e[0x16])<<8 | uint32(e[0x17])<<16,
				Created:     DecodeDateTime(e[0x18:0x1C]),
				Access:      e[0x1E],
				AuxType:     binary.LittleEndian.Uint16(e[0x1F:]),
				Modified:    DecodeDateTime(e[0x21:0x25]),
			}
			ent.Path = prefix + ent.Name
			out = append(out, ent)
			if st == StorageSubdir {
				subdirs = append(subdirs, ent)
			}
			return nil
		})
		if err != nil {
			return err
		}
		for _, d := range subdirs {
			if err := walk(d.KeyBlock, d.Path+"/", depth+1); err != nil {
				return err
			}
		}
		return nil
	}
	if _, err := im.VolumeName(); err != nil {
		return nil, err
	}
	return out, walk(2, "", 0)
}

// Normalize sets every creation/modification timestamp in the volume
// header, subdirectory headers and file entries to t (minute resolution).
// It returns the number of timestamp fields rewritten.
func (im *Image) Normalize(t time.Time) (int, error) {
	stamp := EncodeDateTime(t)
	n := 0
	var walk func(key uint16, depth int) error
	walk = func(key uint16, depth int) error {
		if depth > 16 {
			return errors.New("directory nesting too deep")
		}
		var subs []uint16
		err := im.visit(key, func(e []byte, hdr bool) error {
			st := int(e[0] >> 4)
			switch {
			case hdr && (st == StorageVolHdr || st == StorageSubHdr):
				copy(e[0x18:0x1C], stamp[:])
				n++
			case !hdr && st != StorageDeleted:
				copy(e[0x18:0x1C], stamp[:])
				copy(e[0x21:0x25], stamp[:])
				n += 2
				if st == StorageSubdir {
					subs = append(subs, binary.LittleEndian.Uint16(e[0x11:]))
				}
			}
			return nil
		})
		if err != nil {
			return err
		}
		for _, s := range subs {
			if err := walk(s, depth+1); err != nil {
				return err
			}
		}
		return nil
	}
	if _, err := im.VolumeName(); err != nil {
		return 0, err
	}
	return n, walk(2, 0)
}

// EncodeDateTime packs t into ProDOS date (yyyyyyym mmmddddd) and time
// (000hhhhh 00mmmmmm) words, little-endian. Years are stored mod 100,
// following the ProDOS 2.4 convention (40-99 = 1940-1999, 0-39 = 2000-2039).
func EncodeDateTime(t time.Time) [4]byte {
	y := t.Year() % 100
	d := uint16(y)<<9 | uint16(t.Month())<<5 | uint16(t.Day())
	tm := uint16(t.Hour())<<8 | uint16(t.Minute())
	var b [4]byte
	binary.LittleEndian.PutUint16(b[0:], d)
	binary.LittleEndian.PutUint16(b[2:], tm)
	return b
}

// DecodeDateTime is the inverse of EncodeDateTime (zero time if unset).
func DecodeDateTime(b []byte) time.Time {
	d := binary.LittleEndian.Uint16(b[0:])
	tm := binary.LittleEndian.Uint16(b[2:])
	if d == 0 {
		return time.Time{}
	}
	y := int(d >> 9)
	if y < 40 {
		y += 2000
	} else {
		y += 1900
	}
	return time.Date(y, time.Month((d>>5)&0x0F), int(d&0x1F), int(tm>>8&0x1F), int(tm&0x3F), 0, 0, time.UTC)
}

// FileTypeName returns the conventional ProDOS mnemonic for common types.
func FileTypeName(t byte) string {
	switch t {
	case 0x04:
		return "TXT"
	case 0x06:
		return "BIN"
	case 0x0F:
		return "DIR"
	case 0xFC:
		return "BAS"
	case 0xFF:
		return "SYS"
	case 0xF0:
		return "CMD"
	}
	return fmt.Sprintf("$%02X", t)
}

// Format renders a directory listing similar to CATALOG.
func Format(vol string, es []Entry) string {
	var sb strings.Builder
	fmt.Fprintf(&sb, "/%s/\n", vol)
	for _, e := range es {
		fmt.Fprintf(&sb, "  %-30s %-4s %6d blk %8d bytes aux=$%04X\n", e.Path, FileTypeName(e.FileType), e.BlocksUsed, e.EOF, e.AuxType)
	}
	return sb.String()
}
