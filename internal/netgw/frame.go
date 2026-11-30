package netgw

import (
	"encoding/binary"
	"errors"
)

// Wire format, protocol version 3 (docs/architecture/networking.md).
//
//	$7E  escaped(body)  $7E
//	body = ver<<4|svc, pid, seq (LE16), cmd, conn, epoch (LE32), payload..., crc hi, crc lo
//
// Escape $7E, $7D, $11 (XON), $13 (XOFF), and $16 (one-byte reply credit)
// as $7D, b^$20. Raw $11/$13/$16 are out-of-band controls.
// CRC-16/CCITT-FALSE runs over the unescaped
// body before the CRC. A reply carries cmd|$80, the request's pid, seq and
// conn, and the gateway's epoch; its payload starts with a status byte.
const (
	Version    = 3
	SvcNet     = 1
	HdrLen     = 10
	MaxPayload = 192 // bytes of payload in one frame
	FlagByte   = 0x7E
	EscByte    = 0x7D
	XON        = 0x11
	XOFF       = 0x13
	Credit     = 0x16
)

// Frame is one decoded protocol unit.
type Frame struct {
	Svc     byte
	Pid     byte
	Seq     uint16
	Cmd     byte
	Conn    byte
	Epoch   uint32
	Payload []byte
}

// CRC16 is CRC-16/CCITT-FALSE (poly $1021, init $FFFF, no reflection).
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
	return b == FlagByte || b == EscByte || b == XON || b == XOFF || b == Credit
}

// Encode returns the framed, escaped bytes for f.
func Encode(f Frame) []byte {
	body := make([]byte, HdrLen, HdrLen+len(f.Payload)+2)
	body[0], body[1] = Version<<4|f.Svc&0x0F, f.Pid
	binary.LittleEndian.PutUint16(body[2:4], f.Seq)
	body[4], body[5] = f.Cmd, f.Conn
	binary.LittleEndian.PutUint32(body[6:10], f.Epoch)
	body = append(body, f.Payload...)
	c := CRC16(body)
	body = append(body, byte(c>>8), byte(c))
	out := make([]byte, 0, len(body)*2+2)
	out = append(out, FlagByte)
	for _, b := range body {
		if needsEsc(b) {
			out = append(out, EscByte, b^0x20)
		} else {
			out = append(out, b)
		}
	}
	return append(out, FlagByte)
}

// ErrBadFrame reports a frame that failed its length, version or CRC check.
var ErrBadFrame = errors.New("netgw: bad frame")

// Decoder turns a byte stream into frames. Raw XON/XOFF are reported to
// Flow (if set) and otherwise ignored.
type Decoder struct {
	buf  []byte
	in   bool
	esc  bool
	Flow func(xon bool)
}

// Feed consumes one byte. It returns a frame when one completes, or
// ErrBadFrame when a frame-sized run failed its checks.
func (d *Decoder) Feed(b byte) (*Frame, error) {
	switch {
	case b == Credit:
		return nil, nil
	case b == XON || b == XOFF:
		if d.Flow != nil {
			d.Flow(b == XON)
		}
		return nil, nil
	case b == FlagByte:
		body := d.buf
		esc := d.esc
		d.buf, d.esc, d.in = d.buf[:0:0], false, true
		if len(body) == 0 {
			return nil, nil
		}
		if esc {
			return nil, ErrBadFrame
		}
		return parse(body)
	case !d.in:
		return nil, nil
	case len(d.buf) > HdrLen+MaxPayload+2:
		d.in = false // overlong: resynchronise on the next flag
		d.buf = d.buf[:0:0]
		return nil, ErrBadFrame
	case b == EscByte:
		d.esc = true
		return nil, nil
	}
	if d.esc {
		b ^= 0x20
		d.esc = false
	}
	d.buf = append(d.buf, b)
	return nil, nil
}

func parse(body []byte) (*Frame, error) {
	if len(body) < HdrLen+2 || len(body) > HdrLen+MaxPayload+2 || body[0]>>4 != Version {
		return nil, ErrBadFrame
	}
	n := len(body) - 2
	if CRC16(body[:n]) != uint16(body[n])<<8|uint16(body[n+1]) {
		return nil, ErrBadFrame
	}
	return &Frame{
		Svc: body[0] & 0x0F, Pid: body[1], Seq: binary.LittleEndian.Uint16(body[2:4]),
		Cmd: body[4], Conn: body[5], Epoch: binary.LittleEndian.Uint32(body[6:10]),
		Payload: append([]byte(nil), body[HdrLen:n]...),
	}, nil
}
