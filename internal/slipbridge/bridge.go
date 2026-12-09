package slipbridge

import (
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"sync/atomic"
	"time"

	"apple2-lab/internal/vjhc"
)

// traceBytes mirrors the received byte stream to stderr when A2SLIPD_TRACE is
// set (A2-682: the Apple's SLIP frames failed CRC on every boot, and the raw
// bytes are what separates a dropped byte from an interleaved XON/XOFF).
var traceBytes = os.Getenv("A2SLIPD_TRACE") != ""

// Protocol numbers and well-known ports the peer answers.
const (
	ProtoICMP = 1
	ProtoTCP  = 6
	ProtoUDP  = 17

	ICMPEcho      = 8
	ICMPEchoReply = 0

	UDPEcho = 7
	UDPDNS  = 53
)

// Resolver turns a DNS name into addresses. The default uses Go's resolver;
// tests inject a mock so nothing touches the network.
type Resolver func(name string) ([]net.IP, error)

// Config is the zero-root peer's setup: the Apple's address, our address, the
// link MTU, an optional resolver and an optional pcap writer.
type Config struct {
	IP       net.IP
	Peer     net.IP
	MTU      int
	Resolver Resolver
	Pcap     io.Writer
}

// Stats are the counters a2slipd prints and the tests assert on.
type Stats struct {
	Frames                                 uint64
	RXPackets, TXPackets, RXBytes, TXBytes uint64
	CRCErrors, Dropped, Bad                uint64
	ICMPIn, ICMPOut, UDPIn, UDPOut, DNSIn  uint64
	FlowOff, FlowOn                        uint64
	TCPIn, TCPOut                          uint64
	Panics                                 uint64
	VJCompressed, VJUncompressed           uint64
}

// Peer is the host-side IPv4 peer: it decompresses what the Apple sends,
// answers ICMP Echo and UDP port 7, resolves UDP port 53 with the Go resolver,
// and builds the datagrams it sends back. No root, no TUN device.
// outFrame is one queued outbound link frame (SLIP type + body as Handle
// would return it). TCP replies can be several segments per input segment,
// so they queue here and Serve/ServePPP drain them (A2-714).
type outFrame struct {
	typ  byte
	body []byte
}

type Peer struct {
	cfg    Config
	decomp *vjhc.Decompressor
	comp   *vjhc.Compressor
	tcp    *tcpPeer
	ppp    *pppState
	outQ   []outFrame
	// compressOut compresses outbound TCP (RFC 1144). Off by default for the
	// SLIP path: the serial ServeWith duplicates frames (copies=2) and a
	// duplicated compressed frame desyncs the peer decompressor. PPP mode
	// turns it on once IPCP has acked VJHC in both directions (A2-714).
	compressOut bool
	stats       Stats
	pcapHd      bool
}

// New builds a peer. A nil resolver falls back to net.DefaultResolver.
func New(cfg Config) *Peer {
	if cfg.IP == nil {
		cfg.IP = net.IPv4(10, 77, 0, 2)
	}
	if cfg.Peer == nil {
		cfg.Peer = net.IPv4(10, 77, 0, 1)
	}
	if cfg.MTU < 240 || cfg.MTU > 576 {
		cfg.MTU = 576
	}
	if cfg.Resolver == nil {
		/* LookupIP walks ctx.Done() before it does anything else, so a nil
		 * context is a nil-pointer dereference inside the net package, not a
		 * DNS error: the first port-53 datagram the Apple sent took the whole
		 * bridge down (A2-688, panic stack in the evidence). A bounded
		 * context also keeps a stalled resolver from freezing the link. */
		cfg.Resolver = func(name string) ([]net.IP, error) {
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			defer cancel()
			return net.DefaultResolver.LookupIP(ctx, "ip4", name)
		}
	}
	return &Peer{
		cfg:    cfg,
		decomp: &vjhc.Decompressor{},
		comp:   &vjhc.Compressor{},
		tcp:    newTCPPeer(),
		ppp:    newPPPState(cfg),
	}
}

// Stats returns a snapshot of the counters.
func (p *Peer) Stats() Stats { return p.stats }

// flowPaused is the wire's out-of-band XON/XOFF gate (A2-713). One peer per
// boot; the pacedWriter waits on it between bytes and the Serve decoder sets
// it from the raw flow bytes the guest's kernel emits at its ring water marks.
var flowPaused int32

// SetFlow records a raw XOFF (pause) or XON (resume) from the guest.
func (p *Peer) SetFlow(xon bool) {
	if xon {
		p.stats.FlowOn++
		atomic.StoreInt32(&flowPaused, 0)
	} else {
		p.stats.FlowOff++
		atomic.StoreInt32(&flowPaused, 1)
	}
}

// flowMaxWait bounds the pause: if the guest's owed XON is ever lost, the
// link must still make progress (the frame's copies retry anyway).
const flowMaxWait = 2 * time.Second

// waitFlow blocks while the guest has asked for a pause.
func waitFlow() {
	if atomic.LoadInt32(&flowPaused) == 0 {
		return
	}
	t0 := time.Now()
	for atomic.LoadInt32(&flowPaused) != 0 {
		if time.Since(t0) > flowMaxWait {
			return
		}
		time.Sleep(2 * time.Millisecond)
	}
}

// LinkError tells the decompressor a frame was lost (CRC/length), which makes
// it toss compressed packets until an uncompressed one resynchronises it.
func (p *Peer) LinkError() {
	p.decomp.LinkError()
	p.stats.CRCErrors++
}

// Route is the next hop for dst: dst itself on-link, else the peer/gateway.
func (p *Peer) Route(dst net.IP) net.IP {
	d := dst.To4()
	if d == nil {
		return p.cfg.Peer
	}
	if d.Equal(p.cfg.IP) || (d[0] == p.cfg.IP[0] && d[1] == p.cfg.IP[1] && d[2] == p.cfg.IP[2]) {
		return d
	}
	return p.cfg.Peer
}

// Decompress is the VJHC step Handle performs, exposed so a test can assert the
// round trip on a payload the peer would not otherwise answer.
func (p *Peer) Decompress(typ byte, body []byte) ([]byte, error) {
	out, err := p.decomp.Decompress(typ, body)
	if err != nil {
		p.stats.Dropped++
		return nil, err
	}
	if typ == TypeUncompTCP {
		p.stats.VJUncompressed++
	} else if typ == TypeCompTCP {
		p.stats.VJCompressed++
	}
	return out, nil
}

// Handle takes one decoded link frame and returns the reply frame, if any.
func (p *Peer) Handle(typ byte, body []byte) (byte, []byte, bool) {
	var pkt []byte

	p.stats.Frames++
	switch typ {
	case TypeCredit:
		return 0, nil, false
	case TypeIPv4:
		pkt = append([]byte(nil), body...)
	case TypeCompTCP, TypeUncompTCP:
		out, err := p.Decompress(typ, body)
		if err != nil {
			return 0, nil, false
		}
		pkt = out
	default:
		p.stats.Dropped++
		return 0, nil, false
	}

	p.stats.RXPackets++
	p.stats.RXBytes += uint64(len(pkt))
	p.writePcap(pkt)

	reply, ok := p.ip4(pkt)
	if !ok {
		// TCP replies queue in outQ (multi-segment); pop the first as this
		// frame's return and let Serve drain the rest. Stats for queued
		// packets are counted in ip4's TCP case.
		if len(p.outQ) > 0 {
			f := p.outQ[0]
			p.outQ = p.outQ[1:]
			return f.typ, f.body, true
		}
		return 0, nil, false
	}
	p.stats.TXPackets++
	p.stats.TXBytes += uint64(len(reply))
	p.writePcap(reply)
	return TypeIPv4, reply, true
}

// ip4 validates a datagram and answers it when we have something to say.
func (p *Peer) ip4(pkt []byte) ([]byte, bool) {
	if len(pkt) < 20 || pkt[0]>>4 != 4 {
		p.stats.Bad++
		return nil, false
	}
	hl := int(pkt[0]&0x0F) * 4
	if hl < 20 || hl > len(pkt) {
		p.stats.Bad++
		return nil, false
	}
	tot := int(binary.BigEndian.Uint16(pkt[2:4]))
	if tot < hl || tot > len(pkt) {
		p.stats.Bad++
		return nil, false
	}
	if vjhc.IPChecksum(pkt[:hl]) != 0 {
		p.stats.Bad++
		return nil, false
	}
	if binary.BigEndian.Uint16(pkt[6:8])&0x3FFF != 0 {
		p.stats.Dropped++ // fragments are not reassembled here
		return nil, false
	}
	src := net.IP(pkt[12:16])
	dst := net.IP(pkt[16:20])

	switch pkt[9] {
	case ProtoTCP:
		pkts := p.handleTCP(src, dst, pkt[hl:tot])
		for _, rp := range pkts {
			if rp == nil {
				continue
			}
			p.stats.TCPOut++
			p.stats.TXPackets++
			p.stats.TXBytes += uint64(len(rp))
			p.writePcap(rp)
			typ, body := p.frameForPacket(rp)
			p.outQ = append(p.outQ, outFrame{typ: typ, body: body})
		}
		return nil, false
	case ProtoICMP:
		ic := pkt[hl:tot]
		if len(ic) < 8 || ic[0] != ICMPEcho {
			p.stats.Dropped++
			return nil, false
		}
		p.stats.ICMPIn++
		reply := make([]byte, len(ic))
		copy(reply, ic)
		reply[0] = ICMPEchoReply
		binary.BigEndian.PutUint16(reply[2:4], 0)
		binary.BigEndian.PutUint16(reply[2:4], checksum(reply))
		out, ok := p.build(src, dst, ProtoICMP, reply)
		if ok {
			p.stats.ICMPOut++
		}
		return out, ok
	case ProtoUDP:
		u := pkt[hl:tot]
		if len(u) < 8 {
			p.stats.Dropped++
			return nil, false
		}
		if !udpOK(src, dst, u) {
			p.stats.Bad++
			return nil, false
		}
		dport := binary.BigEndian.Uint16(u[2:4])
		sport := binary.BigEndian.Uint16(u[0:2])
		switch {
		case dport == UDPEcho:
			p.stats.UDPIn++
			payload := u[8:]
			out, ok := p.udp(src, dport, sport, payload)
			if ok {
				p.stats.UDPOut++
			}
			return out, ok
		case dport == UDPDNS:
			p.stats.UDPIn++
			p.stats.DNSIn++
			reply := p.dns(u[8:])
			if reply == nil {
				return nil, false
			}
			out, ok := p.udp(src, 53, sport, reply)
			if ok {
				p.stats.UDPOut++
			}
			return out, ok
		default:
			p.stats.UDPIn++
			p.stats.Dropped++
			return nil, false
		}
	}
	p.stats.Dropped++
	return nil, false
}

// dns answers an A query from the configured resolver. A failure becomes
// NXDOMAIN-shaped (rcode 3) so the Apple's nslookup can report it.
func (p *Peer) dns(msg []byte) []byte {
	q, ok := ParseQuery(msg)
	if !ok {
		return nil
	}
	addrs, err := p.cfg.Resolver(q.Name)
	if err != nil || len(addrs) == 0 {
		return BuildReply(q, nil, 3)
	}
	return BuildReply(q, addrs, 0)
}

// frameForPacket maps a complete outbound IPv4 datagram to its link frame
// type/body: RFC 1144 compression for TCP when compressOut is negotiated,
// plain IPv4 otherwise.
func (p *Peer) frameForPacket(pkt []byte) (byte, []byte) {
	if len(pkt) >= 20 && pkt[9] == ProtoTCP && p.compressOut {
		return p.comp.Compress(pkt)
	}
	return TypeIPv4, pkt
}

// build writes an IPv4 header for payload, from src to dst (addresses swapped
// for a reply, which is what the callers pass).
func (p *Peer) build(to, from net.IP, proto byte, payload []byte) ([]byte, bool) {
	total := 20 + len(payload)
	if total > p.cfg.MTU {
		return nil, false
	}
	out := make([]byte, total)
	out[0] = 0x45
	binary.BigEndian.PutUint16(out[2:4], uint16(total))
	out[4], out[5] = 0, 1
	binary.BigEndian.PutUint16(out[6:8], 0)
	out[8] = 64
	out[9] = proto
	copy(out[12:16], from.To4()) /* source */
	copy(out[16:20], to.To4())   /* destination */
	binary.BigEndian.PutUint16(out[10:12], checksum(out[:20]))
	copy(out[20:], payload)
	return out, true
}

// udp sends a datagram to the Apple: srcPort is the port we send from (the
// request's destination port) and dstPort is the request's source port.
func (p *Peer) udp(dst net.IP, srcPort, dstPort uint16, payload []byte) ([]byte, bool) {
	udp := make([]byte, 8+len(payload))
	binary.BigEndian.PutUint16(udp[0:2], srcPort)
	binary.BigEndian.PutUint16(udp[2:4], dstPort)
	binary.BigEndian.PutUint16(udp[4:6], uint16(len(udp)))
	copy(udp[8:], payload)
	c := udpChecksum(p.cfg.Peer, dst, udp)
	if c == 0 {
		c = 0xFFFF
	}
	binary.BigEndian.PutUint16(udp[6:8], c)
	return p.build(dst, p.cfg.Peer, ProtoUDP, udp)
}

func checksum(b []byte) uint16 {
	var s uint32
	i := 0
	for ; i+1 < len(b); i += 2 {
		s += uint32(b[i])<<8 | uint32(b[i+1])
	}
	if i < len(b) {
		s += uint32(b[i]) << 8
	}
	for s>>16 != 0 {
		s = s&0xFFFF + s>>16
	}
	return ^uint16(s)
}

func udpChecksum(src, dst net.IP, udp []byte) uint16 {
	var s uint32
	a := src.To4()
	b := dst.To4()
	s += uint32(a[0])<<8 | uint32(a[1])
	s += uint32(a[2])<<8 | uint32(a[3])
	s += uint32(b[0])<<8 | uint32(b[1])
	s += uint32(b[2])<<8 | uint32(b[3])
	s += ProtoUDP
	s += uint32(len(udp))
	i := 0
	for ; i+1 < len(udp); i += 2 {
		s += uint32(udp[i])<<8 | uint32(udp[i+1])
	}
	if i < len(udp) {
		s += uint32(udp[i]) << 8
	}
	for s>>16 != 0 {
		s = s&0xFFFF + s>>16
	}
	return ^uint16(s)
}

// udpOK verifies the datagram: the 1's-complement sum over the pseudo-header
// plus the UDP header (its checksum field included) must fold to zero. A zero
// checksum field means "not computed" and is accepted, matching RFC 768.
func udpOK(src, dst net.IP, udp []byte) bool {
	if binary.BigEndian.Uint16(udp[6:8]) == 0 {
		return true
	}
	return udpChecksum(src, dst, udp) == 0
}

// writePcap appends one raw-IP record when a pcap writer is configured.
func (p *Peer) writePcap(pkt []byte) {
	if p.cfg.Pcap == nil {
		return
	}
	if !p.pcapHd {
		hdr := make([]byte, 24)
		binary.LittleEndian.PutUint32(hdr[0:4], 0xa1b2c3d4)
		binary.LittleEndian.PutUint16(hdr[4:6], 2)
		binary.LittleEndian.PutUint16(hdr[6:8], 4)
		binary.LittleEndian.PutUint32(hdr[16:20], 65535)
		binary.LittleEndian.PutUint32(hdr[20:24], 101) // LINKTYPE_RAW
		_, _ = p.cfg.Pcap.Write(hdr)
		p.pcapHd = true
	}
	now := time.Now()
	rec := make([]byte, 16, 16+len(pkt))
	binary.LittleEndian.PutUint32(rec[0:4], uint32(now.Unix()))
	binary.LittleEndian.PutUint32(rec[4:8], uint32(now.Nanosecond()/1000))
	binary.LittleEndian.PutUint32(rec[8:12], uint32(len(pkt)))
	binary.LittleEndian.PutUint32(rec[12:16], uint32(len(pkt)))
	rec = append(rec, pkt...)
	_, _ = p.cfg.Pcap.Write(rec)
}

// handleSafe runs the frame handler behind a panic guard. A malformed or
// unexpected frame must fail closed -- dropped and counted -- and never take
// the peer, the connection or the bridge process down with it (A2-688). The
// guard is deliberately here rather than in Handle so it also covers the
// compression and resolver paths Handle reaches.
func (p *Peer) handleSafe(typ byte, body []byte) (outType byte, reply []byte, ok bool) {
	defer func() {
		if r := recover(); r != nil {
			p.stats.Panics++
			outType, reply, ok = 0, nil, false
		}
	}()
	return p.Handle(typ, body)
}

// PaceGap is the pause a PacedWriter leaves between two bytes of one reply.
// The 6551 is wire-clocked and its receive register is one byte deep: net.c's
// own comment records that "any window > 1 lets the host emit contiguous reply
// bytes with no inter-byte gap, and the 6551's shift register is wire-clocked
// -- a kernel SEI stretch ... loses a byte mid-burst". The gateway solves this
// with its credit protocol; a2slipd writes to netd's framer instead, so it
// leaves the gap itself. Without it the guest never completes a frame and
// reports neither a frame nor a CRC error (A2-692: rx_packets 0, crc_errors 0).
// PaceGap is the pause a PacedWriter leaves between two bytes. One character
// at 9600 8N1 (the emulated SSC's DIP-pinned rate) takes 1.04 ms, so a 1 ms
// pause left NO idle time at all: the line never returned to mark long enough
// for the guest's 6551 to find a real start bit, and it locked onto a data bit
// instead. That is why a run of FLAGs came back as 0xE7 bytes (A2-694's dump
// was read as if %02x printed ASCII): the receiver stayed misaligned for as
// long as the run lasted. 2.5 ms per byte leaves ~1.5 character times of idle
// between characters. (A2-698 tried 19200 baud with 1.3 ms and both boots
// lost the wire -- the emulator still framed at 9600 -- so 9600 stands.)
const PaceGap = 2500 * time.Microsecond

// PreambleFlags is how many FLAG bytes precede each frame. ONE: a run of
// identical bytes is exactly what a receiver that has lost the character
// boundary can stay locked to (A2-694 saw sixteen 0x7E bytes come back as
// sixteen 0xE7), so the sync is a single FLAG after an idle period rather
// than a long run.
const PreambleFlags = 1

// pacedWriter writes one byte per call with PaceGap between them. It wraps
// the *serial* side only (a2slipd's wire), so Serve's own readers and tests
// keep seeing whole frames.
type pacedWriter struct {
	w   io.Writer
	gap time.Duration
}

// NewPacedWriter returns a writer that leaves a gap between the bytes it is
// handed, one byte per Write.
func NewPacedWriter(w io.Writer) io.Writer {
	return &pacedWriter{w: w, gap: PaceGap}
}

// longFramePace: a frame past this many bytes leaves a wider gap per byte.
// A2-713's tap forensics: on the same wire, 30-byte ICMP replies landed but
// the 73-byte DNS reply failed in every copy across four boots, with the
// guest's rx+crc_errors accounting for every physical copy. The guest drops
// single bytes in the long kernel stretches (tap/disk writes, scan storms)
// and any one drop kills the frame's CRC; a wider gap gives every byte a
// longer window instead of making the whole frame miss its deadline. Short
// frames keep the calibrated 2.5 ms gap (a2-694/a2-695).
const (
	longFrameBytes = 48
	longFrameGap   = 4 * time.Millisecond
)

func (p *pacedWriter) Write(b []byte) (int, error) {
	gap := p.gap
	if len(b) > longFrameBytes {
		gap = longFrameGap
	}
	// A SLIP sync preamble before every frame. The guest's receive path can
	// lose the first bytes of a burst (the 6551's register and the kernel's
	// ring are armed on the first poll, and A2-693's RX hex dump shows the
	// frame's opening bytes missing from the first read: the guest sees a
	// slice of the IP packet with no leading FLAG and therefore never a frame
	// boundary, which is exactly "no frame and no CRC error"). Extra FLAGs
	// are free -- the decoder resets its buffer on each one.
	if len(b) > 0 && b[0] == Flag {
		// An idle period, then one FLAG. The idle is what re-establishes the
		// character boundary; the FLAG then starts the frame.
		time.Sleep(2 * PaceGap)
		if _, err := p.w.Write([]byte{Flag}); err != nil {
			return 0, err
		}
		time.Sleep(gap)
	}
	for i := range b {
		waitFlow()
		if _, err := p.w.Write(b[i : i+1]); err != nil {
			return i, err
		}
		if i+1 < len(b) {
			time.Sleep(gap)
		}
	}
	return len(b), nil
}

// Serve decodes a byte stream, hands frames to the peer and writes the replies
// back. It is what both the TCP listener and the serial device use.
func Serve(rw io.ReadWriter, p *Peer) error { return ServeWith(rw, p, 0, 1) }

// ServeWith is Serve with the timing knobs the serial link needs.
//
// lead is a pause before each reply copy. The Apple answers with a write()
// whose bytes are still shifting out of the 6551 while the host has already
// decoded the frame and started replying; bytes that arrive in that window
// sit in the card's one-byte receive register and are lost when the next one
// lands, which is why every reply reached the guest missing its head (A2-693:
// the RX hex starts mid-IP-header, so no FLAG and no frame boundary).
// copies > 1 sends the frame more than once: the first copy arms the guest's
// receive path and the later one arrives whole.
func ServeWith(rw io.ReadWriter, p *Peer, lead time.Duration, copies int) error {
	if copies < 1 {
		copies = 1
	}
	dec := &Decoder{FlowCB: p.SetFlow}
	buf := make([]byte, 1024)
	for {
		n, err := rw.Read(buf)
		for i := 0; i < n; i++ {
			if traceBytes {
				fmt.Fprintf(os.Stderr, "%02x ", buf[i])
			}
			typ, body, ferr := dec.Feed(buf[i])
			switch {
			case ferr == ErrBadFrame:
				p.LinkError()
			case ferr != nil:
				return ferr
			case body != nil:
				if outType, reply, ok := p.handleSafe(typ, body); ok {
					frame := Encode(outType, reply)
					for c := 0; c < copies; c++ {
						if lead > 0 {
							time.Sleep(lead)
						}
						if _, werr := rw.Write(frame); werr != nil {
							return werr
						}
					}
				}
				// Queued extra segments (TCP multi-segment replies) go out
				// once each: duplicating a compressed frame would desync
				// the peer's VJHC decompressor state.
				for len(p.outQ) > 0 {
					f := p.outQ[0]
					p.outQ = p.outQ[1:]
					if _, werr := rw.Write(Encode(f.typ, f.body)); werr != nil {
						return werr
					}
				}
			}
		}
		if traceBytes {
			fmt.Fprintf(os.Stderr, "\n")
		}
		if err != nil {
			if errors.Is(err, io.EOF) {
				return nil
			}
			return err
		}
	}
}
