package slipbridge

import (
	"bytes"
	"testing"
)

func TestCRC16KnownVectors(t *testing.T) {
	// CRC-16/CCITT-FALSE of "123456789" is 0x29B1.
	if got := CRC16([]byte("123456789")); got != 0x29B1 {
		t.Fatalf("CRC16(123456789) = %#04x, want 0x29b1", got)
	}
	if got := CRC16(nil); got != 0xFFFF {
		t.Fatalf("CRC16(empty) = %#04x, want 0xffff", got)
	}
}

func TestFramingRoundTripAndEscapes(t *testing.T) {
	body := make([]byte, 200)
	for i := range body {
		body[i] = byte(i)
	}
	// Exercise every escaped byte.
	body[0], body[1], body[2], body[3], body[4] = Flag, Esc, XON, XOFF, Credit
	fr := Encode(TypeIPv4, body)
	if fr[0] != Flag || fr[len(fr)-1] != Flag {
		t.Fatal("a frame must be FLAG-delimited")
	}
	for i := 1; i < len(fr)-1; i++ {
		if fr[i] == Flag {
			t.Fatal("a raw FLAG inside the body was not escaped")
		}
	}
	var d Decoder
	var got []byte
	var gotType byte
	for _, b := range fr {
		typ, out, err := d.Feed(b)
		if err != nil {
			t.Fatalf("unexpected drop: %v", err)
		}
		if out != nil {
			gotType, got = typ, out
		}
	}
	if gotType != TypeIPv4 || !bytes.Equal(got, body) {
		t.Fatalf("round trip mismatch: type %#02x, %d bytes", gotType, len(got))
	}
	if d.Frames != 1 || d.CRCErr != 0 || d.Oversize != 0 {
		t.Fatalf("counters: %+v", d)
	}
}

func TestFramingDropsAndResyncs(t *testing.T) {
	body := []byte{1, 2, 3, 4}
	fr := Encode(TypeIPv4, body)

	// Corrupt one body byte: the CRC must catch it.
	bad := append([]byte(nil), fr...)
	bad[len(bad)/2] ^= 0x01
	var d Decoder
	dropped := 0
	for _, b := range bad {
		if _, _, err := d.Feed(b); err == ErrBadFrame {
			dropped++
		}
	}
	if dropped != 1 || d.CRCErr != 1 {
		t.Fatalf("a corrupt frame must be dropped once: dropped=%d crc=%d", dropped, d.CRCErr)
	}

	// A runt and an oversize frame are dropped; a good frame still follows.
	d = Decoder{}
	_ = d
	dropped = 0
	check := func(bs ...byte) {
		for _, b := range bs {
			if _, _, err := d.Feed(b); err == ErrBadFrame {
				dropped++
			}
		}
	}
	check(Flag, 0x40, Flag) // a runt (no CRC)
	for _, b := range bytes.Repeat([]byte{0x30}, MaxFrame+10) {
		check(b)
	}
	check(Flag)
	if dropped != 2 {
		t.Fatalf("runt and oversize must be dropped: %d", dropped)
	}
	var got []byte
	for _, b := range fr {
		_, out, err := d.Feed(b)
		if err != nil {
			t.Fatalf("resync failed: %v", err)
		}
		if out != nil {
			got = out
		}
	}
	if !bytes.Equal(got, body) {
		t.Fatal("the receiver did not resynchronise after the bad frames")
	}
}

func TestEncodeEmptyBodyIsStillAFrame(t *testing.T) {
	var d Decoder
	var seen bool
	for _, b := range Encode(TypeCredit, nil) {
		_, out, err := d.Feed(b)
		if err != nil {
			t.Fatalf("drop: %v", err)
		}
		if out != nil {
			seen = true
			if len(out) != 0 {
				t.Fatalf("empty body carried %d bytes", len(out))
			}
		}
	}
	if !seen {
		t.Fatal("an empty-body frame was not delivered")
	}
}

// A2-682: the kernel's ser.s emits raw XON/XOFF when its receive ring crosses
// the high/low water marks, and the wire discipline reserves those bytes (and
// the credit byte) as out-of-band. The encoder always escapes them inside a
// frame, so a raw one must be skipped, not appended: appending it corrupted
// the frame's CRC, which is exactly how every Apple SLIP frame failed on a
// real MAME boot.
func TestRawFlowControlIsOutOfBand(t *testing.T) {
	frame := Encode(TypeIPv4, []byte{1, 2, 3, 4})
	mid := len(frame) / 2
	withFlow := append([]byte{}, frame[:mid]...)
	withFlow = append(withFlow, XOFF, XON, Credit)
	withFlow = append(withFlow, frame[mid:]...)

	dec := &Decoder{}
	var got []byte
	var typ byte
	for _, b := range withFlow {
		ty, body, err := dec.Feed(b)
		if err != nil {
			t.Fatalf("Feed(%02x): %v", b, err)
		}
		if body != nil {
			typ, got = ty, body
		}
	}
	if typ != TypeIPv4 || !bytes.Equal(got, []byte{1, 2, 3, 4}) {
		t.Fatalf("frame survived: typ=%02x body=%v", typ, got)
	}
	if dec.Flow != 3 {
		t.Fatalf("flow bytes counted: %d want 3", dec.Flow)
	}
	if dec.CRCErr != 0 {
		t.Fatalf("CRC errors: %d want 0", dec.CRCErr)
	}
}

// A2-713: raw XON/XOFF must also reach the Flow callback so the writer can
// honour the guest kernel's ring-water-mark pause.
func TestFlowCallbackFiresOnRawFlowBytes(t *testing.T) {
	dec := &Decoder{}
	var events []bool
	dec.FlowCB = func(xon bool) { events = append(events, xon) }
	for _, b := range []byte{XOFF, XON, Credit, XON, XOFF} {
		if _, _, err := dec.Feed(b); err != nil {
			t.Fatalf("Feed(%02x): %v", b, err)
		}
	}
	if len(events) != 4 || events[0] || !events[1] || !events[2] || events[3] {
		t.Fatalf("flow events: %v want [false true true false]", events)
	}
	if dec.Flow != 5 {
		t.Fatalf("flow count: %d want 5", dec.Flow)
	}
}
