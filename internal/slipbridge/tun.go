package slipbridge

import (
	"errors"
	"io"
	"sync"

	"apple2-lab/internal/vjhc"
)

// TUN routing mode (A2-668): instead of answering packets itself (the zero-root
// peer), a2slipd can hand every IPv4 datagram to a Linux TUN interface and let
// the host's routing/NAT decide what happens to it. The pump itself only knows
// two io.ReadWriters, so the tests drive it with mocks and never need root.

// ErrClosed is returned by a stopped pump.
var ErrClosed = errors.New("slipbridge: pump stopped")

// TunPump forwards raw IPv4 between a link (SLIP/CRC framing) and a TUN device.
type TunPump struct {
	link io.ReadWriter
	tun  io.ReadWriter
	peer *Peer
	dec    *Decoder
	mu     sync.Mutex
	stop   bool
	frames uint64
}

// NewTunPump builds a pump over an established link and an open TUN device.
func NewTunPump(link, tun io.ReadWriter, p *Peer) *TunPump {
	return &TunPump{link: link, tun: tun, peer: p, dec: &Decoder{}}
}

// Stats exposes the peer's counters plus the frames this pump moved in each
// direction (the peer's Handle, which counts them in peer mode, is not used
// here because the TUN decides what happens to the packet).
func (t *TunPump) Stats() Stats {
	s := t.peer.Stats()
	t.mu.Lock()
	s.Frames += t.frames
	t.mu.Unlock()
	return s
}

func (t *TunPump) bumpFrames() {
	t.mu.Lock()
	t.frames++
	t.mu.Unlock()
}

// Stop makes both directions return. A goroutine blocked in Read cannot see a
// flag, so the underlying readers are closed as well (the link and the TUN are
// owned by the pump); a plain io.Pipe mock in the tests behaves the same way.
func (t *TunPump) Stop() {
	t.mu.Lock()
	if t.stop {
		t.mu.Unlock()
		return
	}
	t.stop = true
	t.mu.Unlock()
	if c, ok := t.link.(io.Closer); ok {
		_ = c.Close()
	}
	if c, ok := t.tun.(io.Closer); ok {
		_ = c.Close()
	}
}

func (t *TunPump) stopped() bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.stop
}

// Run pumps both directions until the context ends or an I/O error occurs. The
// first error is returned (ErrClosed after Stop()).
func (t *TunPump) Run() error {
	errs := make(chan error, 2)
	go func() { errs <- t.linkToTun() }()
	go func() { errs <- t.tunToLink() }()
	err := <-errs
	t.Stop()
	<-errs
	if err == nil || t.stopped() {
		return ErrClosed
	}
	return err
}

// linkToTun: bytes from the Apple -> framed frames -> raw IPv4 to the TUN.
func (t *TunPump) linkToTun() error {
	buf := make([]byte, 1024)
	for {
		if t.stopped() {
			return ErrClosed
		}
		n, err := t.link.Read(buf)
		for i := 0; i < n; i++ {
			typ, body, ferr := t.dec.Feed(buf[i])
			if ferr == ErrBadFrame {
				t.peer.LinkError()
				continue
			}
			if ferr != nil {
				return ferr
			}
			if body == nil {
				continue
			}
			pkt, ok := t.frameToIP(typ, body)
			if !ok || len(pkt) == 0 {
				continue
			}
			t.bumpFrames()
			if _, werr := t.tun.Write(pkt); werr != nil {
				return werr
			}
		}
		if err != nil {
			if err == io.EOF || t.stopped() {
				return ErrClosed
			}
			return err
		}
	}
}

// frameToIP turns a link frame into the raw IPv4 datagram the TUN expects.
func (t *TunPump) frameToIP(typ byte, body []byte) ([]byte, bool) {
	switch typ {
	case TypeIPv4:
		return append([]byte(nil), body...), true
	case TypeCompTCP, TypeUncompTCP:
		out, err := t.peer.Decompress(typ, body)
		if err != nil {
			return nil, false
		}
		return out, true
	}
	return nil, false // a credit frame and anything unknown
}

// tunToLink: raw IPv4 from the TUN -> compressed frames -> the Apple.
func (t *TunPump) tunToLink() error {
	buf := make([]byte, 2048)
	c := &vjhc.Compressor{}
	for {
		if t.stopped() {
			return ErrClosed
		}
		n, err := t.tun.Read(buf)
		if n > 0 {
			pkt := append([]byte(nil), buf[:n]...)
			typ, body := c.Compress(pkt)
			if typ == 0 {
				typ = TypeIPv4
				body = pkt
			}
			if t.peer.cfg.Pcap != nil {
				t.peer.writePcap(pkt)
			}
			t.bumpFrames()
			if _, werr := t.link.Write(Encode(typ, body)); werr != nil {
				return werr
			}
		}
		if err != nil {
			if err == io.EOF || t.stopped() {
				return ErrClosed
			}
			return err
		}
	}
}
