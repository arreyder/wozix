package a2mon

import (
	"bufio"
	"bytes"
	"io"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"
)

// hsFake extends Fake with the HIGHSPEED command: INFO, REDRAW and the
// multi-frame READ that firmware/a2mon/hs.inc streams back to back.
type hsFake struct {
	*Fake
	dropFrame func(n int) bool // drop the n-th streamed frame (0-based, global)
	sent      int
	requests  [][]byte
}

func (f *hsFake) serve(rw io.ReadWriter) error {
	var d Decoder
	buf := make([]byte, 256)
	for {
		n, err := rw.Read(buf)
		for _, b := range buf[:n] {
			fr := d.Feed(b)
			if fr == nil {
				continue
			}
			var out []byte
			if fr.Cmd == CmdHS {
				f.requests = append(f.requests, append([]byte(nil), fr.Payload...))
				out = f.hs(fr)
			} else {
				out = Encode(fr.Seq, fr.Cmd|0x80, f.exec(fr))
			}
			if _, err := rw.Write(out); err != nil {
				return err
			}
		}
		if err != nil {
			return err
		}
	}
}

func (f *hsFake) hs(fr *Frame) []byte {
	p := fr.Payload
	reply := func(b ...byte) []byte { return Encode(fr.Seq, CmdHS|0x80, b) }
	if len(p) == 0 {
		return reply(StBadLen)
	}
	switch p[0] {
	case HSInfo:
		return reply(StOK, 1, 1, HSEngine, Ctrl115200, Ctrl115200, 0, 0, 0, 0, 0x00, 0x1B)
	case HSRedraw:
		return reply(StOK)
	case HSRead:
		if len(p) != 6 {
			return reply(StBadLen)
		}
		addr := int(p[1]) | int(p[2])<<8
		n := int(p[3]) | int(p[4])<<8
		if n == 0 || addr+n-1 > 0xFFFF {
			return reply(StBadLen)
		}
		if st, bad := f.ioBlocked(uint16(addr), n, p[5]); bad {
			return reply(st)
		}
		var out []byte
		for off := 0; off < n; off += HSChunk {
			k := min(HSChunk, n-off)
			frame := Encode(fr.Seq, CmdHS|0x80, append([]byte{StOK, byte(off), byte(off >> 8)}, f.Mem[addr+off:addr+off+k]...))
			if f.dropFrame != nil && f.dropFrame(f.sent) {
				frame[len(frame)-1] ^= 0x55 // corrupt the CRC: the host drops it
			}
			f.sent++
			out = append(out, frame...)
		}
		return out
	}
	return reply(StBadLen)
}

func hsPair(t *testing.T, f *hsFake) *Client {
	t.Helper()
	a, b := net.Pipe()
	go f.serve(b)
	t.Cleanup(func() { a.Close(); b.Close() })
	c := NewClient(a)
	c.Timeout = 300 * time.Millisecond
	return c
}

func TestReadStreamSpansFrames(t *testing.T) {
	f := &hsFake{Fake: NewFake()}
	for i := range f.Mem {
		f.Mem[i] = byte(i*7 + i>>8)
	}
	f.Mem[0x4001], f.Mem[0x4002] = 0x7E, 0x7D // escapes inside a frame
	c := hsPair(t, f)
	for _, n := range []int{1, HSChunk - 1, HSChunk, HSChunk + 1, 4096, 10000} {
		got, err := c.ReadStream(0x4000, n, false)
		if err != nil {
			t.Fatalf("%d bytes: %v", n, err)
		}
		if !bytes.Equal(got, f.Mem[0x4000:0x4000+n]) {
			t.Fatalf("%d bytes: data mismatch", n)
		}
	}
	if len(f.requests) != 6 {
		t.Fatalf("one request per read expected, got %d", len(f.requests))
	}
}

func TestReadStreamResumesAfterDamagedFrame(t *testing.T) {
	f := &hsFake{Fake: NewFake(), dropFrame: func(n int) bool { return n == 3 }}
	for i := range f.Mem {
		f.Mem[i] = byte(i)
	}
	c := hsPair(t, f)
	got, err := c.ReadStream(0x1000, 2000, false)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, f.Mem[0x1000:0x1000+2000]) {
		t.Fatal("data mismatch after resume")
	}
	if len(f.requests) != 2 {
		t.Fatalf("expected a second request for the remainder, got %d", len(f.requests))
	}
	r := f.requests[1]
	if off := int(r[1]) | int(r[2])<<8; off != 0x1000+3*HSChunk {
		t.Fatalf("resume address $%04X, want $%04X", off, 0x1000+3*HSChunk)
	}
}

func TestReadStreamRefusesIOAndRange(t *testing.T) {
	c := hsPair(t, &hsFake{Fake: NewFake()})
	if _, err := c.ReadStream(0xBF00, 0x200, false); !isStatus(err, StIOProt) {
		t.Fatalf("I/O range: %v", err)
	}
	if _, err := c.ReadStream(0xFFF0, 0x20, true); err == nil {
		t.Fatal("wrap accepted")
	}
}

func isStatus(err error, st byte) bool {
	se, ok := err.(*StatusError)
	return ok && se.Status == st
}

func TestPrepareV2Encoding(t *testing.T) {
	f := &hsFake{Fake: NewFake()}
	c := hsPair(t, f)
	// The plain Fake does not implement $0E; the request bytes are what
	// matter here, so capture them with a decoder on a second pipe.
	a, b := net.Pipe()
	defer a.Close()
	defer b.Close()
	c2 := NewClient(a)
	c2.Timeout = 50 * time.Millisecond
	got := make(chan *Frame, 1)
	go func() {
		var d Decoder
		r := bufio.NewReader(b)
		for {
			x, err := r.ReadByte()
			if err != nil {
				return
			}
			if fr := d.Feed(x); fr != nil {
				got <- fr
				return
			}
		}
	}()
	c2.BaudPrepareV2([4]byte{1, 2, 3, 4}, Ctrl115200, HSEngine|HSRTSGate)
	fr := <-got
	want := []byte{BaudPrepare, 1, 2, 3, 4, Ctrl115200, HSEngine | HSRTSGate}
	if fr.Cmd != CmdBaud || !bytes.Equal(fr.Payload, want) {
		t.Fatalf("prepare v2 = cmd %02X % X", fr.Cmd, fr.Payload)
	}
	if _, err := c.HSInfo(); err != nil {
		t.Fatal(err)
	}
}

func TestRateForControl(t *testing.T) {
	for ctrl, want := range map[byte]int{Ctrl9600: 9600, Ctrl19200: 19200, Ctrl115200: 115200} {
		if got, ok := RateForControl(ctrl); !ok || got != want {
			t.Fatalf("control %02X: %d", ctrl, got)
		}
	}
	if _, ok := RateForControl(0x17); ok {
		t.Fatal("unsupported control accepted")
	}
}

// TestFirmwareCRCTables checks the assembler-generated table in the built
// HIGHSPEED image against the reference CRC, and that the tables are page
// aligned (indexed loads must not take the page-crossing cycle).
func TestFirmwareCRCTables(t *testing.T) {
	root := filepath.Join("..", "..", "build", "bin", "firmware")
	image, err := os.ReadFile(filepath.Join(root, "a2mon-top-hs-s3.bin"))
	if err != nil {
		t.Skip("build/bin/firmware/a2mon-top-hs-s3.bin missing (make firmware)")
	}
	lbl, err := os.ReadFile(filepath.Join(root, "a2mon-top-hs-s3.lbl"))
	if err != nil {
		t.Fatal(err)
	}
	sym := map[string]int{}
	for _, line := range strings.Split(string(lbl), "\n") {
		f := strings.Fields(line)
		if len(f) == 3 {
			v, _ := strconv.ParseUint(f[1], 16, 32)
			sym[strings.TrimPrefix(f[2], ".")] = int(v)
		}
	}
	base := sym["__MONBASE__"]
	hi, lo := sym["hs_crchi"], sym["hs_crclo"]
	if hi&0xFF != 0 || lo&0xFF != 0 {
		t.Fatalf("CRC tables not page aligned: $%04X $%04X", hi, lo)
	}
	for i := 0; i < 256; i++ {
		c := uint16(i) << 8
		for k := 0; k < 8; k++ {
			if c&0x8000 != 0 {
				c = c<<1 ^ 0x1021
			} else {
				c <<= 1
			}
		}
		if image[hi-base+i] != byte(c>>8) || image[lo-base+i] != byte(c) {
			t.Fatalf("table entry %d = %02X%02X, want %04X", i, image[hi-base+i], image[lo-base+i], c)
		}
	}
	// Byte-wise table CRC must equal the bitwise reference.
	msg := []byte("A2MON high-speed \x7e\x7d\x00\xff")
	crc := uint16(0xFFFF)
	for _, b := range msg {
		i := byte(crc>>8) ^ b
		crc = uint16(byte(crc)^image[hi-base+int(i)])<<8 | uint16(image[lo-base+int(i)])
	}
	if crc != CRC16(msg) {
		t.Fatalf("table CRC %04X, bitwise %04X", crc, CRC16(msg))
	}
}
