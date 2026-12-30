package vio65

// core is the device side shared by every transport: logical devices
// behind one slot, a bounded submission queue (depth) and a bounded
// completion queue, feature negotiation, cancellation and reset. A
// transport only moves descriptors, completions and data between the
// driver and this core.
type core struct {
	devs       []Backend
	offered    uint32
	agreed     uint32
	ready      bool
	depth      int // max requests in flight (submitted, not yet reaped)
	inflight   map[byte]Descriptor
	cq         []Completion
	irqEnabled bool
	irqLine    bool // level: asserted while CQ non-empty and not suppressed
}

func newCore(depth int, devs ...Backend) *core {
	c := &core{devs: devs, depth: depth, inflight: map[byte]Descriptor{}}
	c.offered = FeatIRQ | FeatCancel | FeatEventIdx
	if len(devs) > 1 {
		c.offered |= FeatMulti
	}
	for _, d := range devs {
		c.offered |= d.Features()
	}
	return c
}

func (c *core) negotiate(want uint32) uint32 {
	c.agreed = want & c.offered
	c.ready = true
	c.irqEnabled = c.agreed&FeatIRQ != 0
	return c.agreed
}

// submit accepts a descriptor. It never blocks: a full queue is the
// driver's backpressure signal (the driver should not have sent it; the
// core refuses rather than overruns).
func (c *core) submit(d Descriptor, data []byte) error {
	if !c.ready {
		return ErrNotReady
	}
	if d.Flags&FlCancel != 0 {
		c.cancel(d)
		return nil
	}
	if len(c.inflight) >= c.depth {
		return ErrFull
	}
	if _, dup := c.inflight[d.Tag]; dup {
		c.complete(Completion{Dev: d.Dev, Tag: d.Tag, Status: StBadArg})
		return nil
	}
	if int(d.Dev) >= len(c.devs) {
		c.inflight[d.Tag] = d
		c.complete(Completion{Dev: d.Dev, Tag: d.Tag, Status: StBadOp})
		return nil
	}
	c.inflight[d.Tag] = d
	comp, pending := c.devs[d.Dev].Handle(d, data)
	if !pending {
		comp.Dev, comp.Tag = d.Dev, d.Tag
		c.complete(comp)
	}
	return nil
}

func (c *core) cancel(d Descriptor) {
	orig, ok := c.inflight[d.Tag]
	if !ok {
		return // already completed: the completion is the answer
	}
	if c.devs[orig.Dev].Cancel(d.Tag) {
		c.complete(Completion{Dev: orig.Dev, Tag: d.Tag, Status: StCancelled})
	}
	// Started requests complete normally; cancellation is best effort.
}

// tick lets asynchronous backends finish work.
func (c *core) tick() {
	for i, d := range c.devs {
		for _, comp := range d.Poll() {
			comp.Dev = byte(i)
			if _, ok := c.inflight[comp.Tag]; ok {
				c.complete(comp)
			}
		}
	}
}

func (c *core) complete(comp Completion) {
	comp.Len = uint16(len(comp.Data))
	if d, ok := c.inflight[comp.Tag]; ok && d.Flags&FlNoIRQ != 0 {
		comp.Flags |= FlNoIRQ
	}
	c.cq = append(c.cq, comp)
	c.updateIRQ()
}

// reap removes the oldest completion; the request is no longer in flight,
// so its tag may be reused.
func (c *core) reap() (Completion, bool) {
	if len(c.cq) == 0 {
		return Completion{}, false
	}
	comp := c.cq[0]
	c.cq = c.cq[1:]
	delete(c.inflight, comp.Tag)
	c.updateIRQ()
	return comp, true
}

// Interrupt rule with suppression (FeatEventIdx): assert only while the
// CQ holds a completion the driver asked to be interrupted for.
func (c *core) updateIRQ() {
	want := false
	for _, comp := range c.cq {
		if comp.Flags&FlNoIRQ == 0 {
			want = true
			break
		}
	}
	c.irqLine = c.irqEnabled && want
}

// reset discards all work. Every request still in flight completes with
// StReset, so the driver can release every buffer and waiter it holds:
// nothing is silently forgotten. Negotiation must be repeated.
func (c *core) reset() {
	for _, d := range c.devs {
		d.Reset()
	}
	reaped := map[byte]bool{}
	for _, comp := range c.cq {
		reaped[comp.Tag] = true
	}
	for tag, d := range c.inflight {
		if !reaped[tag] {
			c.cq = append(c.cq, Completion{Dev: d.Dev, Tag: tag, Status: StReset})
		}
	}
	c.ready = false
	c.agreed = 0
	c.updateIRQ()
}

func (c *core) status() byte {
	var s byte
	if len(c.cq) > 0 {
		s |= 0x80
	}
	if len(c.inflight) >= c.depth {
		s |= 0x40
	}
	if !c.ready {
		s |= 0x20
	} else {
		s |= 0x01
	}
	return s
}
