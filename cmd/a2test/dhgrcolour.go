package main

import (
	"fmt"
	"image"
	"image/png"
	"os"
	"strings"

	"apple2-lab/internal/emu"
)

// DHGR colours in canonical order (Apple IIe Technical Reference; tohgr /
// bmp2dhr numbering), with RGB from ii-pix's OpenEmulatorPalette
// (toolchains/.src/ii-pix palette.py): an independent reference tuned to
// an NTSC-decoding emulator. (ii-pix's tohgr palette puts brown too close
// to MAME's olive-coloured brown's dark-green neighbour to classify.)
var dhgrCanon = []struct {
	name    string
	r, g, b int
}{
	{"black", 0, 0, 0}, {"magenta", 203, 0, 121}, {"brown", 99, 103, 0}, {"orange", 244, 78, 0},
	{"dark green", 0, 150, 0}, {"grey", 130, 130, 130}, {"green", 0, 235, 0}, {"yellow", 214, 218, 0},
	{"dark blue", 20, 0, 246}, {"violet", 230, 0, 244}, {"grey", 130, 130, 130}, {"pink", 244, 105, 235},
	{"med blue", 0, 174, 243}, {"light blue", 160, 156, 244}, {"aqua", 25, 243, 136}, {"white", 244, 247, 244},
}

// checkDHGRColours samples the DHGR bar test (apps/video/dhgr.s: 20 groups
// of 28 pixels, group g shows colour 4g/5) and checks each bar's nearest
// ii-pix palette colour is the canonical one for its index.
func checkDHGRColours(r *emu.Result) []string {
	f, err := os.Open(r.Screenshot)
	if err != nil {
		return []string{"no screenshot: " + err.Error()}
	}
	defer f.Close()
	img, err := png.Decode(f)
	if err != nil {
		return []string{"screenshot: " + err.Error()}
	}
	b := img.Bounds()
	if b.Dx() != 560 {
		return []string{fmt.Sprintf("screenshot is %dx%d, want 560 wide", b.Dx(), b.Dy())}
	}
	var bad, got []string
	seen := map[int]bool{}
	for g := 0; g < 20; g++ {
		c := 4 * g / 5
		if seen[c] {
			continue
		}
		seen[c] = true
		name := nearestDHGR(img, b.Min.X+28*g+14, b.Min.Y+b.Dy()/2)
		got = append(got, name)
		if name != dhgrCanon[c].name {
			bad = append(bad, fmt.Sprintf("colour %d is %s, want %s", c, name, dhgrCanon[c].name))
		}
	}
	if len(bad) > 0 {
		bad = append(bad, "bars: "+strings.Join(got, ", "))
	}
	return bad
}

func nearestDHGR(img image.Image, x, y int) string {
	r16, g16, b16, _ := img.At(x, y).RGBA()
	r, g, b := int(r16>>8), int(g16>>8), int(b16>>8)
	best, bestD := "", 1<<30
	for _, c := range dhgrCanon {
		d := (r-c.r)*(r-c.r) + (g-c.g)*(g-c.g) + (b-c.b)*(b-c.b)
		if d < bestD {
			best, bestD = c.name, d
		}
	}
	return best
}
