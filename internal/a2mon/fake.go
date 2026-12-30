package a2mon

import (
	"io"
)

// Fake implements the monitor's protocol semantics against a 64K array.
// It mirrors firmware/a2mon/a2mon.s (replay cache, I/O and self
// protection, length limits) so the client can be tested without MAME.
type Fake struct {
	Mem        [65536]byte
	Aux        map[byte]*[65536]byte // RamWorks banks, created on first use
	FaultOnBRK bool                  // CALL to a $00 byte reports a fault (else: immediate RTS)
	MonStart   uint16
	MonEnd     uint16 // exclusive
	Executions int    // commands actually executed (not replayed)
	DropReply  func(seq byte) bool
	// Resident fault model: Park records a BRK as the resident monitor's
	// hook does; RESUME (mode, addr) is kept in Resumed.
	FaultCount byte
	Parked     bool
	FaultRec   [16]byte
	Resumed    []byte
	lastSeq    byte
	haveLast   bool
	cached     []byte
	ok, bad    int
}

// Park records a fault at pc (BRK address + 2) with registers a, x, y and
// parks, as the resident monitor's BRK hook does.
func (f *Fake) Park(pc uint16, a, x, y byte) {
	f.FaultCount++
	f.Parked = true
	f.FaultRec = [16]byte{byte(pc), byte(pc >> 8), a, x, y, 0x34, 0xF2, 0x48}
}

// NewFake returns a fake enhanced IIe with the monitor at $2000-$2400.
func NewFake() *Fake {
	f := &Fake{MonStart: 0x2000, MonEnd: 0x2400}
	f.Mem[0xFBB3], f.Mem[0xFBC0] = 0x06, 0xE0
	return f
}

// Serve processes requests from rw until it fails.
func (f *Fake) Serve(rw io.ReadWriter) error {
	var d Decoder
	buf := make([]byte, 256)
	for {
		n, err := rw.Read(buf)
		for _, b := range buf[:n] {
			fr := d.Feed(b)
			if fr == nil {
				continue
			}
			f.ok++
			if !(f.haveLast && fr.Seq == f.lastSeq) {
				f.lastSeq, f.haveLast = fr.Seq, true
				f.Executions++
				f.cached = Encode(fr.Seq, fr.Cmd|0x80, f.exec(fr))
			}
			if f.DropReply != nil && f.DropReply(fr.Seq) {
				continue
			}
			if _, err := rw.Write(f.cached); err != nil {
				return err
			}
		}
		f.bad = d.Bad
		if err != nil {
			return err
		}
	}
}

func (f *Fake) ioBlocked(start uint16, n int, flags byte) (byte, bool) {
	end := int(start) + n - 1
	if end > 0xFFFF {
		return StBadLen, true
	}
	if flags&1 == 0 && int(start) <= 0xCFFF && end >= 0xC000 {
		return StIOProt, true
	}
	return 0, false
}

func (f *Fake) exec(fr *Frame) []byte {
	p := fr.Payload
	switch fr.Cmd {
	case CmdHello:
		return []byte{StOK, 1, f.Mem[0xFBB3], f.Mem[0xFBC0], 2, byte(f.MonStart), byte(f.MonStart >> 8),
			byte(f.MonEnd), byte(f.MonEnd >> 8), MaxPayload, 0}
	case CmdPeek:
		if len(p) != 4 || p[2] == 0 || int(p[2]) >= MaxPayload {
			return []byte{StBadLen}
		}
		a := uint16(p[0]) | uint16(p[1])<<8
		if st, bad := f.ioBlocked(a, int(p[2]), p[3]); bad {
			return []byte{st}
		}
		return append([]byte{StOK}, f.Mem[a:int(a)+int(p[2])]...)
	case CmdPoke:
		if len(p) < 4 {
			return []byte{StBadLen}
		}
		a := uint16(p[0]) | uint16(p[1])<<8
		data := p[3:]
		if st, bad := f.ioBlocked(a, len(data), p[2]); bad {
			return []byte{st}
		}
		end := int(a) + len(data) - 1
		if (int(a) < int(f.MonEnd) && end >= int(f.MonStart)) || (int(a) < 0x20 && end >= 0x06) {
			return []byte{StSelf}
		}
		copy(f.Mem[a:], data)
		return []byte{StOK}
	case CmdCall: // BRK at the target faults; otherwise RTS at once
		if len(p) != 6 {
			return []byte{StBadLen}
		}
		if addr := uint16(p[0]) | uint16(p[1])<<8; f.FaultOnBRK && f.Mem[addr] == 0x00 {
			pc := addr + 2 // the ROM's BREAK reports BRK + 2
			return []byte{StFault, byte(pc), byte(pc >> 8), p[2], p[3], p[4], p[5] | 0x10, 0xF5}
		}
		return []byte{StOK, p[2], p[3], p[4], (p[5] &^ 0x08) | 0x04, 0xF0}
	case CmdMLI: // GET_PREFIX ($C7) writes "/FAKE/"; everything else: MLI error $01
		if len(p) < 2 || len(p) > 65 {
			return []byte{StBadLen}
		}
		parm := append([]byte(nil), p[1:]...)
		if p[0] == 0xC7 && len(parm) >= 3 && parm[0] == 1 {
			buf := uint16(parm[1]) | uint16(parm[2])<<8
			copy(f.Mem[buf:], append([]byte{6}, "/FAKE/"...))
			return append([]byte{StOK, 0}, parm...)
		}
		return append([]byte{StOK, 0x01}, parm...)
	case CmdBoot:
		if len(p) != 1 || p[0] < 1 || p[0] > 7 {
			return []byte{StBadLen}
		}
		return []byte{StOK}
	case CmdStatus:
		return []byte{StOK, byte(f.ok), byte(f.ok >> 8), byte(f.bad), byte(f.bad >> 8), 0xF0, f.lastSeq}
	case CmdEcho:
		return append([]byte{StOK}, p...)
	case CmdFault:
		r := []byte{StOK, f.FaultCount, 0}
		if f.Parked {
			r[2] = 1
		}
		return append(r, f.FaultRec[:]...)
	case CmdResume:
		if !f.Parked {
			return []byte{StUnavail}
		}
		if len(p) < 1 || (p[0] == ResumeWarm && len(p) != 1) || (p[0] == ResumeJump && len(p) != 3) || p[0] < 1 || p[0] > 2 {
			return []byte{StBadLen}
		}
		f.Parked = false
		f.Resumed = append([]byte(nil), p...)
		return []byte{StOK}
	case CmdAux: // op bank addr(2) len [data]
		if len(p) < 5 || p[4] == 0 || int(p[4]) >= MaxPayload || p[0] > 1 {
			return []byte{StBadLen}
		}
		addr, n := int(p[2])|int(p[3])<<8, int(p[4])
		if (p[0] == 0 && len(p) != 5) || (p[0] == 1 && len(p) != 5+n) || addr < AuxLo || addr+n-1 > AuxHi {
			return []byte{StBadLen}
		}
		if f.Aux == nil {
			f.Aux = map[byte]*[65536]byte{}
		}
		b := f.Aux[p[1]]
		if b == nil {
			b = new([65536]byte)
			f.Aux[p[1]] = b
		}
		if p[0] == 1 {
			copy(b[addr:], p[5:])
			return []byte{StOK}
		}
		return append([]byte{StOK}, b[addr:addr+n]...)
	}
	return []byte{StBadCmd}
}
