package vio65

import (
	"encoding/binary"
	"errors"
)

// Per-operation 6502 cycle costs used by Cost.Cycles. Sources:
//
//	measured  benchmarks/arch/vio65 (sim65, 65C02, registers as RAM)
//	measured  docs/research/ssc-115200.md (physical SY6551, polled engine)
//	estimate  derived from a source count; labelled in the docs
const (
	cycSubmitFIFO   = 175  // measured: 8-byte descriptor to the SQ register
	cycReapFIFO     = 121  // measured: 6-byte completion from the CQ register
	cycPerDataByte  = 15   // measured: data port, 7,715 cycles / 512 bytes
	cycPerWinByte   = 12   // measured: $C800 window, unrolled, 6,129 / 512
	cycStatusPoll   = 12   // estimate: BIT $C080,X + branch + loop
	cycIRQEntryExit = 482  // measured: maux timer IRQ median (benchmarks/arch/irq-trace.sh)
	cycSerialPolled = 64   // measured: received byte, 115200 polled engine
	cycSerialIRQ    = 200  // estimate: interrupt per received byte under maux (150-250)
	cycFrameFixed   = 400  // estimate: frame start/end, CRC check, dispatch
)

// ---- V2: memory-mapped FIFO -------------------------------------------

// FIFO models an A2Pico-class card: the driver touches only the slot
// registers and, with FeatWindow, the $C800 window. Data for a request is
// staged in the card's buffer and moved by the driver after the
// completion (reads) or before submission (writes).
type FIFO struct {
	c       *core
	cost    Cost
	window  bool
	pending map[byte][]byte // completion data the driver has not copied yet
}

func NewFIFO(depth int, devs ...Backend) *FIFO {
	f := &FIFO{c: newCore(depth, devs...), pending: map[byte][]byte{}}
	f.c.offered |= FeatWindow
	return f
}

func (f *FIFO) Negotiate(want uint32) (uint32, int, error) {
	// CTRL reset, SEL index 0, 4 feature bytes in, 4 out, depth byte.
	f.cost.RegWrites += 1 + 1 + 4
	f.cost.RegReads += 4 + 1
	got := f.c.negotiate(want)
	f.window = got&FeatWindow != 0
	return got, f.c.depth, nil
}

func (f *FIFO) Submit(d Descriptor, data []byte) error {
	f.cost.RegReads++ // STATUS: SQ full?
	f.cost.Cycles += cycStatusPoll
	if f.c.status()&0x40 != 0 && d.Flags&FlCancel == 0 {
		return ErrFull
	}
	if d.Flags&FlWrite != 0 {
		f.moveData(len(data))
	}
	f.cost.RegWrites += 8
	f.cost.Cycles += cycSubmitFIFO
	return f.c.submit(d, data)
}

func (f *FIFO) moveData(n int) {
	if f.window {
		f.cost.WindowBytes += n
		f.cost.RegWrites += (n + 2047) / 2048 // WIN page selects
		f.cost.Cycles += n * cycPerWinByte
	} else {
		f.cost.RegReads += n
		f.cost.Cycles += n * cycPerDataByte
	}
}

func (f *FIFO) Reap() (Completion, bool) {
	f.c.tick()
	f.cost.RegReads++
	f.cost.Cycles += cycStatusPoll
	comp, ok := f.c.reap()
	if !ok {
		return comp, false
	}
	f.cost.RegReads += 6
	f.cost.Cycles += cycReapFIFO
	f.moveData(len(comp.Data))
	return comp, true
}

func (f *FIFO) Notify() {} // the 8th SQ byte is the doorbell

// IRQ reports the /IRQ line level (driver-side interrupt handler would
// read STATUS, reap, and write CTRL ack).
func (f *FIFO) IRQ() bool { return f.c.irqLine }

func (f *FIFO) Reset() error {
	f.cost.RegWrites++
	f.c.reset()
	return nil
}

func (f *FIFO) Cost() Cost { return f.cost }

// ---- V1: framed serial --------------------------------------------------

// Serial carries the same descriptors and completions as frames:
// $7E, escaped body, CRC-16/CCITT-FALSE (high byte first), $7E. Body:
// type (1 = request batch, 2 = completion batch, 3 = negotiate, 4 = reset),
// then records. A request record is the 8-byte descriptor plus Len data
// bytes for writes; a completion record is the 6-byte header plus data.
// Batching several descriptors per frame is the serial form of "notify
// once per batch". The far end runs the device core (host gateway or a
// card's firmware); here it is in-process so tests can exercise it.
type Serial struct {
	c        *core
	cost     Cost
	polled   bool // polled burst engine (115200) vs interrupt per byte
	batch    []byte
	nbatch   int
	inflight int
	depth    int
	rx       []Completion
}

func NewSerial(depth int, polled bool, devs ...Backend) *Serial {
	return &Serial{c: newCore(depth, devs...), polled: polled}
}

func (s *Serial) wire(body []byte, toApple bool) []byte {
	frame := encodeFrame(body)
	s.cost.WireBytes += len(frame)
	s.cost.Frames++
	s.cost.Cycles += cycFrameFixed
	per := cycSerialIRQ
	if s.polled {
		per = cycSerialPolled
	}
	if toApple {
		s.cost.Cycles += len(frame) * per
	} else {
		s.cost.Cycles += len(frame) * 30 // estimate: transmit, poll TDRE + store
	}
	got, err := decodeFrame(frame)
	if err != nil {
		panic(err) // the in-process link does not corrupt
	}
	return got
}

func (s *Serial) Negotiate(want uint32) (uint32, int, error) {
	var b [5]byte
	b[0] = 3
	binary.LittleEndian.PutUint32(b[1:], want)
	s.wire(b[:], false)
	got := s.c.negotiate(want)
	var r [6]byte
	r[0] = 3
	binary.LittleEndian.PutUint32(r[1:], got)
	r[5] = byte(s.c.depth)
	s.wire(r[:], true)
	s.depth = s.c.depth
	return got, s.depth, nil
}

// Submit queues a descriptor in the current batch. The driver tracks
// credits itself (depth minus requests in flight): no round trip is
// needed to learn that the far queue is full.
func (s *Serial) Submit(d Descriptor, data []byte) error {
	if d.Flags&FlCancel == 0 {
		if s.inflight >= s.depth {
			return ErrFull
		}
		s.inflight++
	}
	e := d.Encode()
	s.batch = append(s.batch, e[:]...)
	if d.Flags&FlWrite != 0 {
		s.batch = append(s.batch, data...)
	}
	s.nbatch++
	return nil
}

// Notify sends the batch as one frame; the far end answers with one
// frame carrying every completion available.
func (s *Serial) Notify() {
	if s.nbatch == 0 {
		return
	}
	body := s.wire(append([]byte{1}, s.batch...), false)
	s.batch, s.nbatch = nil, 0
	for p := body[1:]; len(p) >= 8; {
		d, _ := DecodeDescriptor(p)
		p = p[8:]
		var data []byte
		if d.Flags&FlWrite != 0 {
			data, p = p[:d.Len], p[d.Len:]
		}
		if err := s.c.submit(d, data); err != nil {
			s.c.complete(Completion{Dev: d.Dev, Tag: d.Tag, Status: StBusy})
		}
	}
	s.pull()
}

func (s *Serial) pull() {
	s.c.tick()
	var out []byte
	out = append(out, 2)
	n := 0
	for {
		comp, ok := s.c.reap()
		if !ok {
			break
		}
		h := comp.Header()
		out = append(out, h[:]...)
		out = append(out, comp.Data...)
		n++
	}
	if n == 0 {
		return
	}
	body := s.wire(out, true)
	for p := body[1:]; len(p) >= 6; {
		comp := Completion{Dev: p[0], Tag: p[1], Status: p[2], Flags: p[3], Len: binary.LittleEndian.Uint16(p[4:])}
		comp.Data = append([]byte(nil), p[6:6+int(comp.Len)]...)
		p = p[6+int(comp.Len):]
		s.rx = append(s.rx, comp)
	}
}

func (s *Serial) Reap() (Completion, bool) {
	if len(s.rx) == 0 {
		s.pull() // a poll frame would be needed on a real link; counted by pull's frame
	}
	if len(s.rx) == 0 {
		return Completion{}, false
	}
	comp := s.rx[0]
	s.rx = s.rx[1:]
	s.inflight--
	return comp, true
}

func (s *Serial) Reset() error {
	s.wire([]byte{4}, false)
	s.c.reset()
	s.batch, s.nbatch = nil, 0
	s.pull()
	return nil
}

func (s *Serial) Cost() Cost { return s.cost }

func crc16(b []byte) uint16 {
	crc := uint16(0xFFFF)
	for _, x := range b {
		crc ^= uint16(x) << 8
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

func encodeFrame(body []byte) []byte {
	c := crc16(body)
	raw := append(append([]byte(nil), body...), byte(c>>8), byte(c))
	out := []byte{0x7E}
	for _, b := range raw {
		if b == 0x7E || b == 0x7D {
			out = append(out, 0x7D, b^0x20)
		} else {
			out = append(out, b)
		}
	}
	return append(out, 0x7E)
}

func decodeFrame(f []byte) ([]byte, error) {
	if len(f) < 4 || f[0] != 0x7E || f[len(f)-1] != 0x7E {
		return nil, errors.New("vio65: bad frame delimiters")
	}
	var raw []byte
	for i := 1; i < len(f)-1; i++ {
		b := f[i]
		if b == 0x7D {
			i++
			b = f[i] ^ 0x20
		}
		raw = append(raw, b)
	}
	if len(raw) < 2 {
		return nil, errors.New("vio65: short frame")
	}
	body := raw[:len(raw)-2]
	if crc16(body) != uint16(raw[len(raw)-2])<<8|uint16(raw[len(raw)-1]) {
		return nil, errors.New("vio65: CRC mismatch")
	}
	return body, nil
}
