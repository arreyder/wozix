// Package wpuhil is the host side of the MAME <-> RP2350 hardware-in-the-loop
// bridge (A2-2002 plan, A2-2008 P0/P1). It emulates the WPU v0.1 16-byte slot
// register file (firmware/wpu-rp2350/include/wpu_abi.h) and forwards each
// complete guest TX frame, in lockstep, to a USB-CDC backend that speaks the
// WPU framed protocol (a real Pico 2 WH or the host_cdc_daemon PTY twin).
package wpuhil

import "fmt"

// Wire constants mirrored from wpu_abi.h / wpu_rp2350_bridge.h.
const (
	Magic0     = 0x57 // 'W'
	Magic1     = 0x50 // 'P'
	WireVer    = 0x01
	HdrLen     = 8
	PayloadMax = 256
	CRCLen     = 2
	FrameMax   = HdrLen + PayloadMax + CRCLen // 266

	TPing  = 0x01
	TCaps  = 0x02
	TEcho  = 0x03
	TReset = 0x04
	RspBit = 0x80
	TFault = 0xF0

	StOK         = 0x00
	StBadMagic   = 0x01
	StBadVersion = 0x02
	StBadType    = 0x03
	StBadLen     = 0x04
	StBadCRC     = 0x05
	StReset      = 0x08 // ACK status of a completed soft reset

	// Bridge-local statuses (never produced by firmware).
	StBridgeRefused = 0xE0 // frame type not on the allowlist: not forwarded
	StBridgeTimeout = 0xE1 // backend produced no response in time
	StBridgeIO      = 0xE2 // backend I/O error

	BoardA2Pico2  = 0x0001
	BoardCogsCarr = 0x0002
	BoardCogsOpen = 0x0003
)

// DefaultAllow is the frame-type allowlist: the core protocol plus the
// wpu-runtime bridge hook range 0x20-0x2A (WPU_BR_HOOK_MASK). Nothing on it
// can flash, reboot to BOOTSEL or touch storage; RESET is a soft protocol reset.
var DefaultAllow = func() [256]bool {
	var a [256]bool
	for _, t := range []byte{TPing, TCaps, TEcho, TReset} {
		a[t] = true
	}
	for t := 0x20; t <= 0x2A; t++ {
		a[t] = true
	}
	return a
}()

// CRC16 is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF), as wpu_crc.c.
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

// Frame is a decoded WPU frame.
type Frame struct {
	Type, Seq, Status byte
	Payload           []byte
}

// Encode builds the wire bytes of f.
func (f Frame) Encode() []byte {
	n := len(f.Payload)
	b := make([]byte, 0, HdrLen+n+CRCLen)
	b = append(b, Magic0, Magic1, WireVer, f.Type, f.Seq, f.Status, byte(n), byte(n>>8))
	b = append(b, f.Payload...)
	c := CRC16(b)
	return append(b, byte(c), byte(c>>8))
}

// FrameLen reports the total length of the frame starting at b[0], or 0 if the
// header is not complete yet. It does not validate magic or CRC.
func FrameLen(b []byte) int {
	if len(b) < HdrLen {
		return 0
	}
	return HdrLen + (int(b[6]) | int(b[7])<<8) + CRCLen
}

// Parse decodes one complete frame; err reports bad magic, version, length or CRC.
func Parse(b []byte) (Frame, int, error) {
	if len(b) < HdrLen+CRCLen {
		return Frame{}, 0, fmt.Errorf("short frame (%d bytes)", len(b))
	}
	if b[0] != Magic0 || b[1] != Magic1 {
		return Frame{}, 0, fmt.Errorf("bad magic %02x%02x", b[0], b[1])
	}
	if b[2] != WireVer {
		return Frame{}, 0, fmt.Errorf("bad version %02x", b[2])
	}
	n := int(b[6]) | int(b[7])<<8
	if n > PayloadMax {
		return Frame{}, 0, fmt.Errorf("bad length %d", n)
	}
	total := HdrLen + n + CRCLen
	if len(b) < total {
		return Frame{}, 0, fmt.Errorf("short frame (%d of %d bytes)", len(b), total)
	}
	got := uint16(b[HdrLen+n]) | uint16(b[HdrLen+n+1])<<8
	if CRC16(b[:HdrLen+n]) != got {
		return Frame{}, 0, fmt.Errorf("bad crc")
	}
	return Frame{Type: b[3], Seq: b[4], Status: b[5],
		Payload: append([]byte(nil), b[HdrLen:HdrLen+n]...)}, total, nil
}
