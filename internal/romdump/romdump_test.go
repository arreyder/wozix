package romdump

import (
	"bytes"
	"fmt"
	"strings"
	"testing"
)

// emit renders a region exactly like firmware/romdump.s.
func emit(sb *strings.Builder, tag string, addr int, data []byte, corrupt int) {
	fmt.Fprintf(sb, "R %s %04X %04X\r\n", tag, addr, len(data))
	for i := 0; i < len(data); i += 32 {
		end := min(i+32, len(data))
		a := addr + i
		s := byte(a>>8) + byte(a)
		var hx strings.Builder
		for j, b := range data[i:end] {
			if a+j == corrupt {
				b ^= 0xFF // line noise after the checksum was computed
				s -= 0xFF ^ data[i+j]
				s += data[i+j]
			}
			s += b
			fmt.Fprintf(&hx, "%02X", b)
		}
		if a <= corrupt && corrupt < a+(end-i) {
			s ^= 0x55 // make the checksum disagree
		}
		fmt.Fprintf(sb, "D %04X %s %02X\r\n", a, hx.String(), s)
	}
}

func pattern(n, seed int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(i*seed + 7)
	}
	return b
}

func TestParseAndStitch(t *testing.T) {
	ic, lc := pattern(0x0F00, 3), pattern(0x3000, 5)
	s2, x2 := pattern(0x100, 11), pattern(0x7FF, 13)
	copy(x2[0x700:], s2[:0xFF]) // SSC $CF00 page mirrors $C200
	var sb strings.Builder
	sb.WriteString("*800G\r\nA2ROMDUMP 1 S2\r\n")
	emit(&sb, "IC", 0xC100, ic, -1)
	emit(&sb, "LC", 0xD000, lc, -1)
	emit(&sb, "S2", 0xC200, s2, -1)
	emit(&sb, "X2", 0xC800, x2, -1)
	sb.WriteString("E\r\n")

	d, err := Parse(strings.NewReader(sb.String()))
	if err != nil {
		t.Fatal(err)
	}
	if d.SerialSlot != 2 || !d.Ended || d.Junk != 1 {
		t.Fatalf("header/end/junk: %+v", d)
	}
	imgs, warn := Stitch(d)
	if len(warn) != 0 {
		t.Fatalf("warnings: %v", warn)
	}
	got := map[string][]byte{}
	for _, im := range imgs {
		got[im.Name] = im.Data
	}
	cd := got["iie-cd"]
	if len(cd) != 0x2000 || !bytes.Equal(cd[0x100:0x1000], ic) || !bytes.Equal(cd[0x1000:], lc[:0x1000]) || cd[0] != 0 {
		t.Error("CD image wrong")
	}
	if !bytes.Equal(got["iie-ef"], lc[0x1000:]) {
		t.Error("EF image wrong")
	}
	ssc := got["ssc2"]
	if len(ssc) != 0x800 || !bytes.Equal(ssc[:0x700], x2[:0x700]) || !bytes.Equal(ssc[0x700:], s2) {
		t.Error("SSC image wrong")
	}
}

func TestBadChecksumIsReportedNotFatal(t *testing.T) {
	data := pattern(0x100, 3)
	var sb strings.Builder
	sb.WriteString("A2ROMDUMP 1 S2\r\n")
	emit(&sb, "S6", 0xC600, data, 0xC645)
	d, err := Parse(strings.NewReader(sb.String()))
	if err != nil {
		t.Fatal(err)
	}
	r := d.Regions["S6"]
	if r.Complete() || len(r.BadLine) != 1 || r.BadLine[0] != 0xC640 {
		t.Fatalf("bad line not isolated: %+v", r.BadLine)
	}
	_, warn := Stitch(d)
	if len(warn) < 2 { // incomplete region + no end marker
		t.Fatalf("warnings: %v", warn)
	}
}

func TestMonitorScript(t *testing.T) {
	l := MonitorScript([]byte{0x78, 0xD8, 0xA9, 0x0B}, 0x800, true)
	if l[0] != "0800: 78 D8 A9 0B" || l[1] != "0800G" {
		t.Fatalf("%q", l)
	}
}
