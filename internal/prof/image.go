package prof

import (
	"encoding/binary"
	"fmt"
	"os"
)

// LoadImage reads a program binary for coverage. AppleSingle files (cc65
// output) yield their data fork, loaded at $2000 for SYS ($FF) files or at
// the aux type otherwise; plain binaries load at base.
func LoadImage(path string, base uint16) (*Image, error) {
	b, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	if len(b) < 26 || binary.BigEndian.Uint32(b) != 0x00051600 {
		return &Image{Base: base, Data: b}, nil
	}
	n := int(binary.BigEndian.Uint16(b[24:]))
	var data []byte
	ftype, aux := -1, -1
	for i := 0; i < n; i++ {
		e := b[26+12*i:]
		if len(e) < 12 {
			return nil, fmt.Errorf("%s: truncated AppleSingle", path)
		}
		id := binary.BigEndian.Uint32(e)
		off, ln := binary.BigEndian.Uint32(e[4:]), binary.BigEndian.Uint32(e[8:])
		if int(off+ln) > len(b) {
			return nil, fmt.Errorf("%s: AppleSingle entry %d out of range", path, id)
		}
		switch id {
		case 1: // data fork
			data = b[off : off+ln]
		case 11: // ProDOS file info: access(2) type(2) auxtype(4)
			if ln >= 8 {
				ftype = int(binary.BigEndian.Uint16(b[off+2:]))
				aux = int(binary.BigEndian.Uint32(b[off+4:]))
			}
		}
	}
	if data == nil {
		return nil, fmt.Errorf("%s: AppleSingle without data fork", path)
	}
	switch {
	case ftype == 0xFF:
		base = 0x2000
	case aux >= 0:
		base = uint16(aux)
	}
	return &Image{Base: base, Data: data}, nil
}
