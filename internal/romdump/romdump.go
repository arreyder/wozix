// Package romdump parses the line protocol emitted by firmware/romdump and
// stitches the captured regions into chip-level images.
package romdump

import (
	"bufio"
	"encoding/hex"
	"fmt"
	"io"
	"strconv"
	"strings"
)

// Region is one dumped address range.
type Region struct {
	Tag     string `json:"tag"`
	Addr    int    `json:"addr"`
	Len     int    `json:"len"`
	Data    []byte `json:"-"`
	Have    []bool `json:"-"`
	BadLine []int  `json:"bad_lines,omitempty"` // addresses of rejected lines
}

// Complete reports whether every byte arrived with a valid checksum.
func (r *Region) Complete() bool {
	for _, h := range r.Have {
		if !h {
			return false
		}
	}
	return true
}

// Dump is a parsed capture.
type Dump struct {
	SerialSlot int                `json:"serial_slot"`
	Regions    map[string]*Region `json:"regions"`
	Order      []string           `json:"order"`
	Ended      bool               `json:"ended"`
	Junk       int                `json:"junk_lines"`
}

// Parse reads a capture. Lines that fail their checksum are recorded as bad
// (not fatal) so a partial capture still yields a precise retry list.
func Parse(r io.Reader) (*Dump, error) {
	d := &Dump{Regions: map[string]*Region{}}
	var cur *Region
	sc := bufio.NewScanner(r)
	sc.Buffer(make([]byte, 4096), 1<<20)
	for sc.Scan() {
		line := strings.TrimSpace(sc.Text())
		f := strings.Fields(line)
		switch {
		case len(f) == 0:
		case strings.HasPrefix(line, "A2ROMDUMP") && len(f) >= 3 && strings.HasPrefix(f[2], "S"):
			d.SerialSlot, _ = strconv.Atoi(f[2][1:])
		case f[0] == "R" && len(f) == 4:
			addr, e1 := strconv.ParseUint(f[2], 16, 16)
			n, e2 := strconv.ParseUint(f[3], 16, 16)
			if e1 != nil || e2 != nil {
				d.Junk++
				continue
			}
			cur = &Region{Tag: f[1], Addr: int(addr), Len: int(n), Data: make([]byte, n), Have: make([]bool, n)}
			d.Regions[cur.Tag] = cur
			d.Order = append(d.Order, cur.Tag)
		case f[0] == "D" && len(f) == 4 && cur != nil:
			addr, e1 := strconv.ParseUint(f[1], 16, 16)
			data, e2 := hex.DecodeString(f[2])
			sum, e3 := strconv.ParseUint(f[3], 16, 8)
			if e1 != nil || e2 != nil || e3 != nil {
				d.Junk++
				continue
			}
			s := byte(addr>>8) + byte(addr)
			for _, b := range data {
				s += b
			}
			off := int(addr) - cur.Addr
			if s != byte(sum) || off < 0 || off+len(data) > cur.Len {
				cur.BadLine = append(cur.BadLine, int(addr))
				continue
			}
			copy(cur.Data[off:], data)
			for i := range data {
				cur.Have[off+i] = true
			}
		case f[0] == "E":
			d.Ended = true
		default:
			d.Junk++ // monitor echo, prompts, line noise
		}
	}
	return d, sc.Err()
}

// Image is a stitched chip image.
type Image struct {
	Name    string `json:"name"` // generic role, e.g. "iie-cd"
	Data    []byte `json:"-"`
	Partial string `json:"partial,omitempty"` // which bytes are synthesized
}

// Stitch builds chip images from a complete-enough dump.
//
//	iie-cd  8 KiB: $C000-$C0FF is never CPU-visible and is filled with
//	        zeros (both vendor images examined carry zeros there); $C100-
//	        $CFFF from IC; $D000-$DFFF from LC.
//	iie-ef  8 KiB: $E000-$FFFF from LC.
//	slotN   256-byte $Cn00 page (e.g. Disk II P5 boot PROM in slot 6).
//	sscN    2 KiB Super Serial Card ROM: offsets $000-$6FF from XN
//	        ($C800-$CEFF), $700-$7FF from SN ($Cn00 page).
func Stitch(d *Dump) ([]Image, []string) {
	var out []Image
	var warn []string
	ic, lc := d.Regions["IC"], d.Regions["LC"]
	if ic != nil && lc != nil && ic.Complete() && lc.Complete() && ic.Addr == 0xC100 && lc.Addr == 0xD000 && lc.Len == 0x3000 {
		cd := make([]byte, 0x2000)
		copy(cd[0x100:], ic.Data)
		copy(cd[0x1000:], lc.Data[:0x1000])
		out = append(out, Image{Name: "iie-cd", Data: cd, Partial: "$C000-$C0FF zero-filled (not CPU-visible)"})
		out = append(out, Image{Name: "iie-ef", Data: append([]byte(nil), lc.Data[0x1000:]...)})
	} else {
		warn = append(warn, "system ROM regions IC/LC missing or incomplete")
	}
	for n := 1; n <= 7; n++ {
		s := d.Regions[fmt.Sprintf("S%d", n)]
		if s == nil || !s.Complete() {
			continue
		}
		out = append(out, Image{Name: fmt.Sprintf("slot%d", n), Data: append([]byte(nil), s.Data...)})
		if n == d.SerialSlot {
			x := d.Regions[fmt.Sprintf("X%d", n)]
			if x == nil || !x.Complete() || x.Len < 0x700 {
				warn = append(warn, fmt.Sprintf("X%d (SSC expansion ROM) missing or incomplete", n))
				continue
			}
			rom := make([]byte, 0x800)
			copy(rom, x.Data[:0x700])
			copy(rom[0x700:], s.Data)
			// Consistency: $CF00-$CFFE should mirror the $Cn00 page.
			if x.Len >= 0x7FF && string(x.Data[0x700:0x7FF]) != string(s.Data[:0xFF]) {
				warn = append(warn, fmt.Sprintf("ssc%d: $CF00 page does not mirror $C%d00; mapping assumption wrong?", n, n))
			}
			out = append(out, Image{Name: fmt.Sprintf("ssc%d", n), Data: rom})
		}
	}
	for _, t := range d.Order {
		if r := d.Regions[t]; !r.Complete() {
			warn = append(warn, fmt.Sprintf("%s: %d bad lines, retry needed (first at $%04X)", t, len(r.BadLine), firstOr(r.BadLine)))
		}
	}
	if !d.Ended {
		warn = append(warn, "no end marker: capture truncated")
	}
	return out, warn
}

func firstOr(a []int) int {
	if len(a) == 0 {
		return 0
	}
	return a[0]
}

// MonitorScript renders a binary as Apple II monitor input ("AAAA: XX XX..."),
// 16 bytes per line, ending with "AAAAG" to run it. Feed it to the monitor
// (CALL -151) over IN#2, pacing each line until the '*' prompt returns.
func MonitorScript(code []byte, org int, run bool) []string {
	var lines []string
	for i := 0; i < len(code); i += 16 {
		end := i + 16
		if end > len(code) {
			end = len(code)
		}
		var sb strings.Builder
		fmt.Fprintf(&sb, "%04X:", org+i)
		for _, b := range code[i:end] {
			fmt.Fprintf(&sb, " %02X", b)
		}
		lines = append(lines, sb.String())
	}
	if run {
		lines = append(lines, fmt.Sprintf("%04XG", org))
	}
	return lines
}
