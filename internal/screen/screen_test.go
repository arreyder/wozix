package screen

import (
	"image"
	"image/color"
	"os"
	"testing"
)

// synthROM builds a fake 4K video ROM with distinct glyphs for $A0-$FF
// (stored inverted, bit 0 leftmost, like the real enhanced ROM).
func synthROM(t *testing.T) string {
	rom := make([]byte, 4096)
	for i := range rom {
		rom[i] = 0xFF
	}
	for code := 0xA0; code <= 0xFF; code++ {
		for r := 0; r < 8; r++ {
			rom[code*8+r] = ^byte((code * (r + 3)) & 0x7F) // arbitrary distinct pattern
		}
		rom[code*8+7] = ^byte(code & 0x7F) // make every glyph unique
	}
	for r := 0; r < 8; r++ {
		rom[0xA0*8+r] = 0xFF // space is blank, as in the real ROM
	}
	p := t.TempDir() + "/font.chr"
	os.WriteFile(p, rom, 0o644)
	return p
}

func render(rom []byte, text []string, cols int, inverse bool) image.Image {
	img := image.NewRGBA(image.Rect(0, 0, 560, 192))
	cw := 560 / cols
	for row, line := range text {
		for col := 0; col < cols; col++ {
			ch := byte(' ')
			if col < len(line) {
				ch = line[col]
			}
			code := int(ch) | 0x80
			for r := 0; r < 8; r++ {
				bits := ^rom[code*8+r] & 0x7F
				if inverse {
					bits = ^bits & 0x7F
				}
				for px := 0; px < 7; px++ {
					if bits&(1<<px) != 0 {
						for s := 0; s < cw/7; s++ {
							img.Set(col*cw+px*(cw/7)+s, row*8+r, color.White)
						}
					}
				}
			}
		}
	}
	return img
}

func TestDecode40And80(t *testing.T) {
	path := synthROM(t)
	rom, _ := os.ReadFile(path)
	f, err := LoadFont(path)
	if err != nil {
		t.Fatal(err)
	}
	for _, cols := range []int{40, 80} {
		img := render(rom, []string{"maux 1.0 (apple2e)", "$ ls /"}, cols, false)
		cells, err := f.Decode(img, cols)
		if err != nil {
			t.Fatal(err)
		}
		l := Lines(cells)
		if l[0] != "maux 1.0 (apple2e)" || l[1] != "$ ls /" || l[2] != "" {
			t.Errorf("cols %d: %q", cols, l[:3])
		}
	}
	cells, _ := f.Decode(render(rom, []string{"INV"}, 40, true), 40)
	if c := cells[0][0]; c.Ch != 'I' || !c.Inverse {
		t.Errorf("inverse not detected: %+v", c)
	}
}
