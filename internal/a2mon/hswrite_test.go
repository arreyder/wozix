package a2mon

import (
	"bytes"
	"io"
	"net"
	"testing"
	"time"
)

// wFake models the streamed WRITE semantics of hs.inc: WBEGIN range rules,
// direct stores of data frames (even ones whose CRC then fails), WACK
// reporting and clearing, WEND and VERIFY.
type wFake struct {
	mem          [65536]byte
	monLo, monHi int // monitor image [monLo, monHi)
	active       bool
	base, n      int
	good         []int
	bad, refused int
	corrupt      func(k int) bool // damage the k-th data frame on the wire
	dataFrames   int
	afterAck     func() // called after each WACK reply is built
	lastSeq      byte
	cached       []byte
	have         bool
}

func (f *wFake) serve(rw io.ReadWriter) {
	var buf []byte
	in, esc := false, false
	tmp := make([]byte, 512)
	for {
		n, err := rw.Read(tmp)
		for _, b := range tmp[:n] {
			switch {
			case b == 0x7E:
				buf, in, esc = buf[:0], true, false
				continue
			case !in:
				continue
			case b == 0x7D:
				esc = true
				continue
			case esc:
				b ^= 0x20
				esc = false
			}
			buf = append(buf, b)
			if len(buf) >= 3 && len(buf) == int(buf[2])+5 {
				in = false
				if out := f.frame(append([]byte(nil), buf...)); out != nil {
					rw.Write(out)
				}
			}
		}
		if err != nil {
			return
		}
	}
}

func (f *wFake) frame(fr []byte) []byte {
	n := len(fr) - 2
	got := uint16(fr[n]) | uint16(fr[n+1])<<8
	if fr[1] == CmdHSData {
		k := f.dataFrames
		f.dataFrames++
		if !f.active || fr[2] < 4 {
			return nil
		}
		off := int(fr[3]) | int(fr[4])<<8
		data := fr[6:n]
		if fr[5] != fr[2]+fr[3]+fr[4]+0x5A { // header check
			f.refused++
			return nil
		}
		if off+len(data) > f.n {
			f.refused++
			return nil
		}
		if f.corrupt != nil && f.corrupt(k) {
			data = append([]byte(nil), data...)
			data[0] ^= 0xFF // stored before the CRC is known, like the firmware
			copy(f.mem[f.base+off:], data)
			f.bad++
			return nil
		}
		hashed := append(append([]byte(nil), fr[:5]...), fr[6:n]...)
		copy(f.mem[f.base+off:], data)
		if CRC16(hashed) != got {
			f.bad++
			return nil
		}
		if len(f.good) < 16 {
			f.good = append(f.good, off)
		}
		return nil
	}
	if CRC16(fr[:n]) != got {
		return nil
	}
	if f.have && fr[0] == f.lastSeq {
		return f.cached
	}
	f.lastSeq, f.have = fr[0], true
	if p := fr[3:n]; fr[1] == CmdHS && len(p) == 6 && p[0] == HSRead {
		a, k := int(p[1])|int(p[2])<<8, int(p[3])|int(p[4])<<8
		var out []byte
		for off := 0; off < k; off += HSChunk {
			e := min(off+HSChunk, k)
			out = append(out, Encode(fr[0], CmdHS|0x80, append([]byte{StOK, byte(off), byte(off >> 8)}, f.mem[a+off:a+e]...))...)
		}
		f.cached = out
		return out
	}
	f.cached = Encode(fr[0], fr[1]|0x80, f.exec(fr[1], fr[3:n]))
	return f.cached
}

func (f *wFake) exec(cmd byte, p []byte) []byte {
	if cmd != CmdHS || len(p) == 0 {
		return []byte{StBadCmd}
	}
	switch p[0] {
	case HSWBegin:
		a, n := int(p[1])|int(p[2])<<8, int(p[3])|int(p[4])<<8
		end := a + n - 1
		switch {
		case n == 0 || end > 0xFFFF:
			return []byte{StBadLen}
		case a < 0x200 || (a < f.monHi && end >= f.monLo):
			return []byte{StSelf}
		case end >= 0xC000:
			return []byte{StIOProt}
		}
		f.active, f.base, f.n, f.good, f.bad, f.refused = true, a, n, nil, 0, 0
		return []byte{StOK, 16, HSChunk, 1}
	case HSWAck:
		r := []byte{StOK, byte(len(f.good)), byte(f.bad), byte(f.refused)}
		for _, off := range f.good {
			r = append(r, byte(off), byte(off>>8))
		}
		f.good, f.bad, f.refused = nil, 0, 0
		if f.afterAck != nil {
			f.afterAck()
		}
		return r
	case HSWEnd:
		f.active = false
		return []byte{StOK, 0, 0, 0, 0}
	case HSVerify:
		a, n := int(p[1])|int(p[2])<<8, int(p[3])|int(p[4])<<8
		c := CRC16(f.mem[a : a+n])
		return []byte{StOK, byte(c), byte(c >> 8)}
	}
	return []byte{StBadLen}
}

func wPair(t *testing.T, f *wFake) *Client {
	a, b := net.Pipe()
	go f.serve(b)
	t.Cleanup(func() { a.Close(); b.Close() })
	c := NewClient(a)
	c.Timeout = 500 * time.Millisecond
	return c
}

func TestWriteStreamSelectiveResend(t *testing.T) {
	f := &wFake{monLo: 0x9000, monHi: 0xAF00, corrupt: func(k int) bool { return k == 2 || k == 19 }}
	c := wPair(t, f)
	data := make([]byte, 16384)
	for i := range data {
		data[i] = byte(i*13 + i>>8)
	}
	data[100], data[101] = 0x7E, 0x7D
	r, err := c.WriteStream(0x2000, data, 115200, 0)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(f.mem[0x2000:0x2000+16384], data) {
		t.Fatal("memory differs")
	}
	if r.Resent != 2 || r.BadFrames != 2 || r.Acked != 67 || r.Bursts != 5 {
		t.Fatalf("unexpected result %+v", r)
	}
	if len(r.Possibly) != 1 || r.Possibly[0] != (Range{0x2000, 0x6000}) || len(r.Verified) != 1 || r.Repaired != 0 {
		t.Fatalf("ranges %+v %+v", r.Possibly, r.Verified)
	}
}

func TestWriteStreamRefusesProtectedRanges(t *testing.T) {
	c := wPair(t, &wFake{monLo: 0x9000, monHi: 0xAF00})
	for _, tc := range []struct {
		addr uint16
		n    int
		st   byte
	}{{0x0100, 16, StSelf}, {0x8F00, 0x200, StSelf}, {0xBF00, 0x200, StIOProt}, {0xAEFF, 2, StSelf}} {
		_, err := c.WriteStream(tc.addr, make([]byte, tc.n), 115200, 0)
		if !isStatus(err, tc.st) {
			t.Fatalf("$%04X+%d: %v", tc.addr, tc.n, err)
		}
	}
}

func TestEncodeDataPadOutsideCRC(t *testing.T) {
	a := EncodeData(1, 0x1234, []byte{1, 2, 3})
	var d []byte
	for i := 1; i < len(a); i++ {
		if a[i] == 0x7D {
			i++
			d = append(d, a[i]^0x20)
			continue
		}
		d = append(d, a[i])
	}
	if d[1] != CmdHSData || d[2] != 6 || d[5] != 6+0x34+0x12+0x5A {
		t.Fatalf("header % X", d)
	}
	hashed := append(append([]byte(nil), d[:5]...), d[6:len(d)-2]...)
	if CRC16(hashed) != uint16(d[len(d)-2])|uint16(d[len(d)-1])<<8 {
		t.Fatal("CRC must exclude the pad byte")
	}
}

// A frame whose header is damaged so that it stores at another offset
// (header check bypassed in the model) must be found by VERIFY and the
// overwritten frame repaired.
func TestWriteStreamRepairsScatteredFrame(t *testing.T) {
	f := &wFake{monLo: 0x9000, monHi: 0xAF00}
	scattered := false
	f.corrupt = func(k int) bool { return false }
	c := wPair(t, f)
	data := make([]byte, 4096)
	for i := range data {
		data[i] = byte(i * 7)
	}
	// After frame 5 is acked, scribble over it the way a misdirected
	// frame would (inside the declared range, before VERIFY).
	orig := f.exec
	_ = orig
	go func() {}()
	f.afterAck = func() {
		if !scattered {
			scattered = true
			copy(f.mem[0x2000+5*HSChunk:], bytes.Repeat([]byte{0xEE}, HSChunk))
		}
	}
	r, err := c.WriteStream(0x2000, data, 115200, 0)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(f.mem[0x2000:0x2000+4096], data) || r.Repaired != 1 || len(r.DiffRanges) != 1 {
		t.Fatalf("not repaired: %+v", r)
	}
	if r.Possibly[0] != (Range{0x2000, 0x3000}) {
		t.Fatalf("possibly modified must be the whole range: %+v", r.Possibly)
	}
}
