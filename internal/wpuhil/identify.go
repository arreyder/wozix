package wpuhil

import (
	"fmt"
	"time"
)

// Identity is what the device reported at start-up.
type Identity struct {
	BoardID uint16
	ABI     uint16
	Caps    uint32
	Slot    byte
	CapsRaw []byte
}

// Identify sends PING then CAPS and refuses any device that does not answer
// as a known WPU board. Nothing else is sent before it passes.
func Identify(be Backend, timeout time.Duration) (Identity, error) {
	f, err := be.Transact(Frame{Type: TPing, Seq: 0xA1}.Encode(), timeout)
	if err != nil {
		return Identity{}, fmt.Errorf("wpuhil: PING: %w", err)
	}
	if f.Type != TPing|RspBit || f.Status != StOK {
		return Identity{}, fmt.Errorf("wpuhil: PING answered type %02x status %02x", f.Type, f.Status)
	}
	f, err = be.Transact(Frame{Type: TCaps, Seq: 0xA2}.Encode(), timeout)
	if err != nil {
		return Identity{}, fmt.Errorf("wpuhil: CAPS: %w", err)
	}
	if f.Type != TCaps|RspBit || f.Status != StOK || len(f.Payload) < 20 {
		return Identity{}, fmt.Errorf("wpuhil: CAPS answered type %02x status %02x len %d", f.Type, f.Status, len(f.Payload))
	}
	p := f.Payload
	id := Identity{
		BoardID: uint16(p[0]) | uint16(p[1])<<8,
		ABI:     uint16(p[2]) | uint16(p[3])<<8,
		Caps:    uint32(p[4]) | uint32(p[5])<<8 | uint32(p[6])<<16 | uint32(p[7])<<24,
		Slot:    p[14],
		CapsRaw: p,
	}
	switch id.BoardID {
	case BoardA2Pico2, BoardCogsCarr, BoardCogsOpen:
	default:
		return id, fmt.Errorf("wpuhil: unknown board id %04x: refusing to bridge", id.BoardID)
	}
	return id, nil
}
