// Package slipbridge is the host side of Native IP-over-Serial (A2-664): it
// speaks exactly the framing the Apple II's netd speaks (os/maux/netd/slip_crc.c)
// and the RFC 1144 compression in internal/vjhc.
//
// Wire format (SLIP-like, matching the repository's serial discipline):
//
//	FLAG  escaped(type, body, crc hi, crc lo)  FLAG
//	FLAG=$7E ESC=$7D; $7E $7D $11 $13 $16 are escaped as ESC, b^$20
//	CRC-16/CCITT-FALSE (poly $1021, init $FFFF) over type+body, high byte first
//
// The packet-type tags are the VJHC ones plus the link credit, so a frame body
// is what internal/vjhc and the C ipv4_core already work with.
package slipbridge

import (
	"errors"
)

const (
	Flag   = 0x7E // END
	Esc    = 0x7D
	EscXor = 0x20
	XON    = 0x11
	XOFF   = 0x13
	Credit = 0x16

	MaxFrame = 576 // includes the type byte and the two CRC bytes
	hdrLen   = 3

	TypeCredit = 0x01
	TypeIPv4   = 0x40
	TypeUncompTCP = 0x70
	TypeCompTCP   = 0x80
)

// ErrBadFrame is returned when a FLAG closes a frame that fails CRC, is too
// short, or was too long. The caller drops it and calls LinkError on the VJHC
// decompressor, exactly like the C receiver.
var ErrBadFrame = errors.New("slipbridge: dropped a bad frame")

// CRC16 is CRC-16/CCITT-FALSE over b.
func CRC16(b []byte) uint16 {
	crc := uint16(0xFFFF)
	for _, v := range b {
		crc ^= uint16(v) << 8
		for i := 0; i < 8; i++ {
			if crc&0x8000 != 0 {
				crc = crc<<1 ^ 0x1021
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

func needsEsc(b byte) bool {
	return b == Flag || b == Esc || b == XON || b == XOFF || b == Credit
}

// Encode frames one type+body: FLAG, escaped body, FLAG.
func Encode(typ byte, body []byte) []byte {
	raw := make([]byte, 0, len(body)+hdrLen)
	raw = append(raw, typ)
	raw = append(raw, body...)
	c := CRC16(raw)
	raw = append(raw, byte(c>>8), byte(c))
	out := make([]byte, 0, len(raw)+2)
	out = append(out, Flag)
	for _, b := range raw {
		if needsEsc(b) {
			out = append(out, Esc, b^EscXor)
		} else {
			out = append(out, b)
		}
	}
	return append(out, Flag)
}

// Decoder reassembles frames from a byte stream and counts what it dropped.
type Decoder struct {
	buf      []byte
	esc      bool
	overflow bool
	Frames   uint64
	CRCErr   uint64
	Oversize uint64
	Resyncs  uint64
	// Flow counts raw XON/XOFF/credit bytes seen outside a frame (A2-682).
	Flow uint64
	// FlowCB, when set, reports each raw XON/XOFF byte the kernel sends
	// across the wire (true = XON/resume, false = XOFF/pause). A2-713: the
	// kernel's ser.s paces the host at its receive ring's water marks; a
	// sender that ignores the pause overruns the ring and a long reply
	// (the 73-byte DNS frame) dies in CRC while short ones sometimes slip
	// through. Credit stays out of band with no callback.
	FlowCB func(xon bool)
	seenFlow bool
}

// Feed consumes one byte. It returns (typ, body, true) for a good frame, or
// (0, nil, false) when more bytes are needed. A bad frame is reported as
// ErrBadFrame so the caller can resynchronise.
func (d *Decoder) Feed(b byte) (byte, []byte, error) {
	if b == Flag {
		var typ byte
		var body []byte
		var err error
		switch {
		case d.overflow:
			d.Oversize++
			d.Resyncs++
			err = ErrBadFrame
		case len(d.buf) >= hdrLen:
			n := len(d.buf)
			want := uint16(d.buf[n-2])<<8 | uint16(d.buf[n-1])
			if CRC16(d.buf[:n-2]) == want {
				typ = d.buf[0]
				body = append([]byte(nil), d.buf[1:n-2]...)
				d.Frames++
			} else {
				d.CRCErr++
				err = ErrBadFrame
			}
		case len(d.buf) > 0:
			d.Resyncs++
			err = ErrBadFrame
		}
		d.buf = d.buf[:0]
		d.esc = false
		d.overflow = false
		if err != nil {
			return 0, nil, err
		}
		if body == nil {
			body = []byte{} // a valid empty body must not look like "need more"
		}
		return typ, body, nil
	}
	if d.esc {
		d.esc = false
		b ^= EscXor
	} else if b == Esc {
		d.esc = true
		return 0, nil, nil
	} else if b == XON || b == XOFF {
		// A2-682: the wire discipline reserves these as out-of-band controls
		// (the C header says so) and the encoder always escapes them inside a
		// frame, so a raw one is the kernel's XON/XOFF flow byte (ser.s) or a
		// link credit -- never data. Appending it corrupts the frame's CRC,
		// which is exactly what the Apple's SLIP frames were failing on.
		// A2-713: report it too, so the writer can honour the pause.
		d.Flow++
		if d.FlowCB != nil {
			d.FlowCB(b == XON)
		}
		return 0, nil, nil
	} else if b == Credit {
		d.Flow++
		return 0, nil, nil
	}
	if d.overflow {
		return 0, nil, nil
	}
	if len(d.buf) < MaxFrame {
		d.buf = append(d.buf, b)
	} else {
		d.overflow = true
	}
	return 0, nil, nil
}
