package vio65

import (
	"bytes"
	"errors"
	"fmt"
	"math/rand"
	"testing"
)

// ramBlock is a synchronous block device (a RAM disk, or an SD card
// read that completes within the request).
type ramBlock struct{ blocks [][]byte }

func newRAMBlock(n int) *ramBlock {
	r := &ramBlock{}
	for i := 0; i < n; i++ {
		r.blocks = append(r.blocks, make([]byte, 512))
	}
	return r
}
func (r *ramBlock) Class() byte      { return 2 }
func (r *ramBlock) Features() uint32 { return 0 }
func (r *ramBlock) Handle(d Descriptor, data []byte) (Completion, bool) {
	switch d.Op {
	case OpInfo:
		return Completion{Status: StOK, Data: []byte{r.Class(), byte(len(r.blocks)), byte(len(r.blocks) >> 8)}}, false
	case OpRead, OpWrite:
		if int(d.Arg) >= len(r.blocks) || d.Len != 512 {
			return Completion{Status: StBadArg}, false
		}
		if d.Op == OpRead {
			return Completion{Status: StOK, Data: append([]byte(nil), r.blocks[d.Arg]...)}, false
		}
		copy(r.blocks[d.Arg], data)
		return Completion{Status: StOK}, false
	case OpFlush:
		return Completion{Status: StOK}, false
	}
	return Completion{Status: StBadOp}, false
}
func (r *ramBlock) Poll() []Completion   { return nil }
func (r *ramBlock) Cancel(tag byte) bool { return false }
func (r *ramBlock) Reset()               {}

// slowBlock completes each request after `delay` polls (a network-backed
// block device). A queued request can be cancelled until it starts.
type slowBlock struct {
	ramBlock
	delay int
	queue []slowReq
}
type slowReq struct {
	d     Descriptor
	data  []byte
	left  int
	start bool
}

func (s *slowBlock) Handle(d Descriptor, data []byte) (Completion, bool) {
	s.queue = append(s.queue, slowReq{d: d, data: append([]byte(nil), data...), left: s.delay})
	return Completion{}, true
}
func (s *slowBlock) Poll() []Completion {
	var done []Completion
	var keep []slowReq
	for i := range s.queue {
		q := &s.queue[i]
		q.start = true
		if q.left--; q.left > 0 {
			keep = append(keep, *q)
			continue
		}
		c, _ := s.ramBlock.Handle(q.d, q.data)
		c.Tag = q.d.Tag
		done = append(done, c)
		if len(done) == 1 { // one completion per poll: models a serial device
			keep = append(keep, s.queue[i+1:]...)
			break
		}
	}
	s.queue = keep
	return done
}
func (s *slowBlock) Cancel(tag byte) bool {
	for i, q := range s.queue {
		if q.d.Tag == tag && !q.start {
			s.queue = append(s.queue[:i], s.queue[i+1:]...)
			return true
		}
	}
	return false
}
func (s *slowBlock) Reset() { s.queue = nil }

// entropy is a second logical device behind the same slot.
type entropy struct{ r *rand.Rand }

func (e *entropy) Class() byte      { return 9 }
func (e *entropy) Features() uint32 { return 0 }
func (e *entropy) Handle(d Descriptor, _ []byte) (Completion, bool) {
	if d.Op != OpRecv || d.Len > 64 {
		return Completion{Status: StBadArg}, false
	}
	b := make([]byte, d.Len)
	e.r.Read(b)
	return Completion{Status: StOK, Data: b}, false
}
func (e *entropy) Poll() []Completion   { return nil }
func (e *entropy) Cancel(tag byte) bool { return false }
func (e *entropy) Reset()               {}

// driver is the Apple-side logic, written once against Transport.
type driver struct {
	t       Transport
	nextTag byte
	depth   int
	done    map[byte]Completion
}

func newDriver(t Transport) (*driver, error) {
	got, depth, err := t.Negotiate(FeatIRQ | FeatWindow | FeatCancel | FeatEventIdx | FeatMulti)
	if err != nil {
		return nil, err
	}
	if got&FeatCancel == 0 {
		return nil, errors.New("cancel not offered")
	}
	return &driver{t: t, depth: depth, done: map[byte]Completion{}}, nil
}

func (dr *driver) submit(d Descriptor, data []byte) (byte, error) {
	dr.nextTag++
	d.Tag = dr.nextTag
	return d.Tag, dr.t.Submit(d, data)
}

// wait reaps until tag completes, keeping other completions.
func (dr *driver) wait(tag byte) Completion {
	for i := 0; i < 10000; i++ {
		if c, ok := dr.done[tag]; ok {
			delete(dr.done, tag)
			return c
		}
		dr.t.Notify()
		if c, ok := dr.t.Reap(); ok {
			dr.done[c.Tag] = c
		}
	}
	panic(fmt.Sprintf("tag %d never completed", tag))
}

func (dr *driver) readBlock(dev byte, n uint16) ([]byte, byte) {
	tag, err := dr.submit(Descriptor{Dev: dev, Op: OpRead, Len: 512, Arg: n}, nil)
	if err != nil {
		panic(err)
	}
	c := dr.wait(tag)
	return c.Data, c.Status
}

func (dr *driver) writeBlock(dev byte, n uint16, data []byte) byte {
	tag, err := dr.submit(Descriptor{Dev: dev, Op: OpWrite, Flags: FlWrite, Len: 512, Arg: n}, data)
	if err != nil {
		panic(err)
	}
	return dr.wait(tag).Status
}

type mk func(depth int, devs ...Backend) Transport

var transports = map[string]mk{
	"fifo":          func(d int, b ...Backend) Transport { return NewFIFO(d, b...) },
	"serial-polled": func(d int, b ...Backend) Transport { return NewSerial(d, true, b...) },
	"serial-irq":    func(d int, b ...Backend) Transport { return NewSerial(d, false, b...) },
}

func each(t *testing.T, f func(t *testing.T, mk mk)) {
	for name, m := range transports {
		t.Run(name, func(t *testing.T) { f(t, m) })
	}
}

func TestSameDriverBothTransports(t *testing.T) {
	each(t, func(t *testing.T, mk mk) {
		dr, err := newDriver(mk(4, newRAMBlock(64), &entropy{rand.New(rand.NewSource(1))}))
		if err != nil {
			t.Fatal(err)
		}
		rng := rand.New(rand.NewSource(2))
		want := map[uint16][]byte{}
		for i := 0; i < 32; i++ {
			blk := uint16(rng.Intn(64))
			data := make([]byte, 512)
			rng.Read(data)
			if st := dr.writeBlock(0, blk, data); st != StOK {
				t.Fatalf("write %d: status %d", blk, st)
			}
			want[blk] = data
		}
		for blk, data := range want {
			got, st := dr.readBlock(0, blk)
			if st != StOK || !bytes.Equal(got, data) {
				t.Fatalf("block %d: status %d, equal %v", blk, st, bytes.Equal(got, data))
			}
		}
		// Second logical device behind the same slot.
		tag, _ := dr.submit(Descriptor{Dev: 1, Op: OpRecv, Len: 16}, nil)
		if c := dr.wait(tag); c.Status != StOK || len(c.Data) != 16 {
			t.Fatalf("entropy: %+v", c)
		}
	})
}

func TestErrors(t *testing.T) {
	each(t, func(t *testing.T, mk mk) {
		dr, _ := newDriver(mk(4, newRAMBlock(8)))
		if _, st := dr.readBlock(0, 99); st != StBadArg {
			t.Fatalf("out-of-range block: status %d", st)
		}
		if _, st := dr.readBlock(5, 0); st != StBadOp {
			t.Fatalf("missing device: status %d", st)
		}
		tag, _ := dr.submit(Descriptor{Dev: 0, Op: 0x0E}, nil)
		if c := dr.wait(tag); c.Status != StBadOp {
			t.Fatalf("unknown op: status %d", c.Status)
		}
	})
}

// Backpressure: the driver cannot submit more than the negotiated depth.
// Nothing is dropped; the driver learns "full" before sending.
func TestBackpressure(t *testing.T) {
	each(t, func(t *testing.T, mk mk) {
		dev := &slowBlock{ramBlock: *newRAMBlock(8), delay: 3}
		dr, _ := newDriver(mk(2, dev))
		var tags []byte
		for i := 0; i < 2; i++ {
			tag, err := dr.submit(Descriptor{Op: OpRead, Len: 512, Arg: uint16(i)}, nil)
			if err != nil {
				t.Fatalf("submit %d: %v", i, err)
			}
			tags = append(tags, tag)
		}
		if _, err := dr.submit(Descriptor{Op: OpRead, Len: 512}, nil); !errors.Is(err, ErrFull) {
			t.Fatalf("third submit: %v, want ErrFull", err)
		}
		dr.nextTag-- // the refused tag was never sent
		for _, tag := range tags {
			if c := dr.wait(tag); c.Status != StOK {
				t.Fatalf("tag %d: %+v", tag, c)
			}
		}
		if _, err := dr.submit(Descriptor{Op: OpRead, Len: 512}, nil); err != nil {
			t.Fatalf("after drain: %v", err)
		}
	})
}

func TestCancel(t *testing.T) {
	each(t, func(t *testing.T, mk mk) {
		dev := &slowBlock{ramBlock: *newRAMBlock(8), delay: 50}
		tr := mk(4, dev)
		dr, _ := newDriver(tr)
		a, _ := dr.submit(Descriptor{Op: OpRead, Len: 512, Arg: 1}, nil)
		b, _ := dr.submit(Descriptor{Op: OpRead, Len: 512, Arg: 2}, nil)
		// Let the device start working on both, then add a third and cancel it
		// before it starts, as a process killed while waiting would.
		dr.t.Notify()
		c3, _ := dr.submit(Descriptor{Op: OpRead, Len: 512, Arg: 3}, nil)
		if err := tr.Submit(Descriptor{Tag: c3, Flags: FlCancel}, nil); err != nil {
			t.Fatal(err)
		}
		if c := dr.wait(c3); c.Status != StCancelled {
			t.Fatalf("cancelled request: %+v", c)
		}
		for _, tag := range []byte{a, b} {
			if c := dr.wait(tag); c.Status != StOK {
				t.Fatalf("started request %d: %+v", tag, c)
			}
		}
	})
}

// Reset with requests outstanding: every one completes with StReset, so a
// kernel can wake each waiter and free each buffer; then renegotiation.
func TestResetCompletesOutstanding(t *testing.T) {
	each(t, func(t *testing.T, mk mk) {
		dev := &slowBlock{ramBlock: *newRAMBlock(8), delay: 1000}
		tr := mk(4, dev)
		dr, _ := newDriver(tr)
		var tags []byte
		for i := 0; i < 3; i++ {
			tag, _ := dr.submit(Descriptor{Op: OpRead, Len: 512, Arg: uint16(i)}, nil)
			tags = append(tags, tag)
		}
		dr.t.Notify()
		if err := tr.Reset(); err != nil {
			t.Fatal(err)
		}
		for _, tag := range tags {
			if c := dr.wait(tag); c.Status != StReset {
				t.Fatalf("tag %d after reset: %+v", tag, c)
			}
		}
		if err := tr.Submit(Descriptor{Tag: 9, Op: OpRead, Len: 512}, nil); !errors.Is(err, ErrNotReady) && err != nil {
			t.Fatalf("submit before renegotiation: %v", err)
		}
		dr2, err := newDriver(tr)
		if err != nil {
			t.Fatal(err)
		}
		dev.delay = 1
		if _, st := dr2.readBlock(0, 0); st != StOK {
			t.Fatalf("after renegotiation: %d", st)
		}
	})
}

// Interrupt suppression: completions flagged FlNoIRQ do not assert /IRQ.
func TestIRQSuppression(t *testing.T) {
	f := NewFIFO(4, newRAMBlock(4))
	if _, _, err := f.Negotiate(FeatIRQ | FeatEventIdx); err != nil {
		t.Fatal(err)
	}
	f.Submit(Descriptor{Tag: 1, Op: OpRead, Len: 512, Flags: FlNoIRQ}, nil)
	if f.IRQ() {
		t.Fatal("IRQ asserted for a suppressed completion")
	}
	f.Submit(Descriptor{Tag: 2, Op: OpRead, Len: 512}, nil)
	if !f.IRQ() {
		t.Fatal("IRQ not asserted")
	}
	f.Reap()
	f.Reap()
	if f.IRQ() {
		t.Fatal("IRQ still asserted with an empty CQ")
	}
}

func TestFrameCRC(t *testing.T) {
	f := encodeFrame([]byte{1, 0x7E, 0x7D, 3})
	if _, err := decodeFrame(f); err != nil {
		t.Fatal(err)
	}
	f[3] ^= 1
	if _, err := decodeFrame(f); err == nil {
		t.Fatal("corrupted frame accepted")
	}
}

// TestCostReport prints the modelled 6502 cost of 64 sequential 512-byte
// block reads per transport (go test -run CostReport -v ./internal/vio65).
func TestCostReport(t *testing.T) {
	for _, name := range []string{"fifo", "serial-polled", "serial-irq"} {
		dr, _ := newDriver(transports[name](8, newRAMBlock(64)))
		for i := 0; i < 64; i++ {
			dr.readBlock(0, uint16(i))
		}
		c := dr.t.Cost()
		bytesMoved := 64 * 512
		t.Logf("%-14s %8d cycles  %5.1f cycles/byte  wire %6d B  frames %3d  reg r/w %5d/%4d",
			name, c.Cycles, float64(c.Cycles)/float64(bytesMoved), c.WireBytes, c.Frames, c.RegReads, c.RegWrites)
	}
}
