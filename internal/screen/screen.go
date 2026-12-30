// Package screen extracts Apple IIe text from emulator screenshots by exact
// glyph matching against the machine's own character generator ROM.
//
// This is not OCR: MAME renders each text cell from the same 7x8 glyph
// bitmaps stored in the video ROM (342-0265-a.chr), so a cell either
// matches a glyph bit-for-bit or it does not. It works for 40- and
// 80-column text regardless of which aux/RAMWorks bank holds the text,
// which is why the harness does not read 80-column text from memory.
//
// Verified layout (enhanced IIe video ROM): 8 bytes per glyph, one per
// scanline; the stored bits are inverted (displayed pixel = NOT bit) and
// bit 0 is the leftmost of the 7 displayed pixels.
package screen

import (
	"errors"
	"fmt"
	"image"
	"image/png"
	"os"
	"strings"
)

// Font maps 7x8 cell bitmaps to characters.
type Font struct {
	glyphs map[[8]byte]byte // bitmap -> ASCII ($20-$7F)
}

// LoadFont reads a 4 KiB IIe video ROM.
func LoadFont(path string) (*Font, error) {
	rom, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	if len(rom) != 4096 {
		return nil, fmt.Errorf("%s: %d bytes, want 4096", path, len(rom))
	}
	f := &Font{glyphs: map[[8]byte]byte{}}
	// Normal-video printable range $A0-$FF -> ASCII $20-$7F.
	for code := 0xA0; code <= 0xFF; code++ {
		var g [8]byte
		for r := 0; r < 8; r++ {
			g[r] = ^rom[code*8+r] & 0x7F
		}
		if _, dup := f.glyphs[g]; !dup {
			f.glyphs[g] = byte(code & 0x7F)
		}
	}
	return f, nil
}

// Cell is one decoded character.
type Cell struct {
	Ch      byte // ASCII, or '?' if unrecognized
	Inverse bool
}

// Decode reads 24 text rows of 40 or 80 cells from a 560x192 (or integer
// multiple) MAME snapshot. Unrecognized cells (graphics, MouseText) are '?'.
func (f *Font) Decode(img image.Image, cols int) ([][]Cell, error) {
	if cols != 40 && cols != 80 {
		return nil, errors.New("cols must be 40 or 80")
	}
	b := img.Bounds()
	sx, sy := b.Dx()/560, b.Dy()/192
	if sx < 1 || sy < 1 || b.Dx()%560 != 0 || b.Dy()%192 != 0 {
		return nil, fmt.Errorf("unexpected snapshot size %dx%d (want multiples of 560x192)", b.Dx(), b.Dy())
	}
	cw := 560 / cols // 7 (80-col) or 14 (40-col, pixels doubled)
	step := cw / 7
	out := make([][]Cell, 24)
	for row := 0; row < 24; row++ {
		out[row] = make([]Cell, cols)
		for col := 0; col < cols; col++ {
			var g [8]byte
			for r := 0; r < 8; r++ {
				var v byte
				for px := 0; px < 7; px++ {
					x := b.Min.X + (col*cw+px*step)*sx
					y := b.Min.Y + (row*8+r)*sy
					cr, cg, cb, _ := img.At(x, y).RGBA()
					if (cr>>8)+(cg>>8)+(cb>>8) > 384 {
						v |= 1 << px
					}
				}
				g[r] = v
			}
			c := Cell{Ch: '?'}
			if ch, ok := f.glyphs[g]; ok {
				c.Ch = ch
			} else {
				var inv [8]byte
				for r := range g {
					inv[r] = ^g[r] & 0x7F
				}
				if ch, ok := f.glyphs[inv]; ok {
					c.Ch, c.Inverse = ch, true
				}
			}
			out[row][col] = c
		}
	}
	return out, nil
}

// Lines renders decoded cells as plain strings (trailing spaces trimmed).
func Lines(cells [][]Cell) []string {
	out := make([]string, len(cells))
	for i, row := range cells {
		var sb strings.Builder
		for _, c := range row {
			sb.WriteByte(c.Ch)
		}
		out[i] = strings.TrimRight(sb.String(), " ")
	}
	return out
}

// DecodeFile is a convenience wrapper for a PNG on disk.
func (f *Font) DecodeFile(path string, cols int) ([]string, error) {
	fh, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer fh.Close()
	img, err := png.Decode(fh)
	if err != nil {
		return nil, err
	}
	cells, err := f.Decode(img, cols)
	if err != nil {
		return nil, err
	}
	return Lines(cells), nil
}
