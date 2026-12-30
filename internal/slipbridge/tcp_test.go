package slipbridge

import (
	"bytes"
	"encoding/binary"
	"net"
	"testing"
)

// tcpClient is a scripted C-tcp_core-like peer for unit tests: it builds
// segments with correct checksums and tracks seq/ack like the real core.
type tcpClient struct {
	ip     net.IP
	port   uint16
	iss    uint32
	sndNxt uint32
	rcvNxt uint32
	sndUna uint32
}

func newTCPClient(port uint16) *tcpClient {
	return &tcpClient{ip: net.IPv4(10, 77, 0, 2), port: port, iss: 1000, sndNxt: 1001}
}

func (c *tcpClient) seg(peer *Peer, dstPort uint16, flags byte, seq, ack uint32, win uint16, payload []byte, peerIP net.IP) []byte {
	seg := make([]byte, 20+len(payload))
	binary.BigEndian.PutUint16(seg[0:2], c.port)
	binary.BigEndian.PutUint16(seg[2:4], dstPort)
	binary.BigEndian.PutUint32(seg[4:8], seq)
	binary.BigEndian.PutUint32(seg[8:12], ack)
	seg[12] = 0x50
	seg[13] = flags
	binary.BigEndian.PutUint16(seg[14:16], win)
	copy(seg[20:], payload)
	binary.BigEndian.PutUint16(seg[16:18], tcpChecksum(c.ip, peer.cfg.Peer, seg))
	return seg
}

func ipPkt(payload []byte, proto byte, src, dst net.IP) []byte {
	d := make([]byte, 20+len(payload))
	d[0] = 0x45
	binary.BigEndian.PutUint16(d[2:4], uint16(len(d)))
	d[8] = 64
	d[9] = proto
	copy(d[12:16], src.To4())
	copy(d[16:20], dst.To4())
	binary.BigEndian.PutUint16(d[10:12], checksum(d[:20]))
	copy(d[20:], payload)
	return d
}

type parsedSeg struct {
	flags byte
	seq   uint32
	ack   uint32
	win   uint16
	data  []byte
	pkt   []byte
}

func parseSeg(pkt []byte) parsedSeg {
	hl := int(pkt[0]&0x0F) * 4
	seg := pkt[hl:]
	th := int(seg[12]>>4) * 4
	return parsedSeg{
		flags: seg[13],
		seq:   binary.BigEndian.Uint32(seg[4:8]),
		ack:   binary.BigEndian.Uint32(seg[8:12]),
		win:   binary.BigEndian.Uint16(seg[14:16]),
		data:  append([]byte(nil), seg[th:]...),
		pkt:   pkt,
	}
}

// drive sends one IP packet to the peer and returns parsed TCP replies.
func drive(t *testing.T, p *Peer, pkt []byte) []parsedSeg {
	t.Helper()
	typ, reply, ok := p.Handle(TypeIPv4, pkt)
	if !ok && len(p.outQ) == 0 {
		_ = typ
		return nil
	}
	var out []parsedSeg
	if ok {
		if typ != TypeIPv4 {
			t.Fatalf("reply typ=%#x want TypeIPv4", typ)
		}
		out = append(out, parseSeg(reply))
	}
	for len(p.outQ) > 0 {
		f := p.outQ[0]
		p.outQ = p.outQ[1:]
		if f.typ != TypeIPv4 {
			t.Fatalf("queued typ=%#x want TypeIPv4 (compressOut off in SLIP mode)", f.typ)
		}
		out = append(out, parseSeg(f.body))
	}
	return out
}

// handshake completes a 3-way open against dstPort and returns the SYN+ACK seg.
func handshake(t *testing.T, p *Peer, c *tcpClient, dstPort uint16) parsedSeg {
	t.Helper()
	syn := c.seg(p, dstPort, TCP_SYN, c.iss, 0, 512, nil, p.cfg.Peer)
	reps := drive(t, p, ipPkt(syn, ProtoTCP, c.ip, p.cfg.Peer))
	if len(reps) != 1 {
		t.Fatalf("SYN: got %d replies want 1", len(reps))
	}
	sa := reps[0]
	if sa.flags&TCP_SYN == 0 || sa.flags&TCP_ACK == 0 {
		t.Fatalf("SYNACK flags=%#x", sa.flags)
	}
	if sa.ack != c.iss+1 {
		t.Fatalf("SYNACK ack=%d want %d", sa.ack, c.iss+1)
	}
	c.rcvNxt = sa.seq + 1
	c.sndUna = c.iss + 1
	ackSeg := c.seg(p, dstPort, TCP_ACK, c.sndNxt, c.rcvNxt, 512, nil, p.cfg.Peer)
	reps = drive(t, p, ipPkt(ackSeg, ProtoTCP, c.ip, p.cfg.Peer))
	_ = reps // daytime may already send its banner here
	return sa
}

func TestTCPHandshakeAndEcho(t *testing.T) {
	p := New(Config{})
	c := newTCPClient(4000)
	sa := handshake(t, p, c, TCPEcho)
	// SYN+ACK carries MSS option 256
	seg := sa.pkt[20:]
	if seg[20] != 2 || binary.BigEndian.Uint16(seg[22:24]) != 256 {
		t.Fatalf("SYNACK MSS option missing/wrong: %v", seg[20:24])
	}
	data := bytes.Repeat([]byte("0123456789abcdef"), 40) // 640 B > 512
	var echoed []byte
	sent := 0
	for sent < len(data) {
		n := 256
		if len(data)-sent < n {
			n = len(data) - sent
		}
		ch := data[sent : sent+n]
		seg := c.seg(p, TCPEcho, TCP_ACK|TCP_PSH, c.sndNxt, c.rcvNxt, 512, ch, p.cfg.Peer)
		c.sndNxt += uint32(n)
		reps := drive(t, p, ipPkt(seg, ProtoTCP, c.ip, p.cfg.Peer))
		for _, r := range reps {
			echoed = append(echoed, r.data...)
			if r.ack > c.sndUna {
				c.sndUna = r.ack
			}
			c.rcvNxt = r.seq + uint32(len(r.data))
		}
		sent += n
		// ack whatever the peer acked
		if c.sndUna > c.iss+1 {
			ackSeg := c.seg(p, TCPEcho, TCP_ACK, c.sndNxt, c.rcvNxt, 512, nil, p.cfg.Peer)
			drive(t, p, ipPkt(ackSeg, ProtoTCP, c.ip, p.cfg.Peer))
		}
	}
	if !bytes.Equal(echoed, data) {
		t.Fatalf("echo mismatch: got %d bytes want %d", len(echoed), len(data))
	}
}

func TestTCPHTTP(t *testing.T) {
	p := New(Config{})
	c := newTCPClient(4001)
	handshake(t, p, c, TCPHTTP)
	req := []byte("GET / HTTP/1.0\r\n\r\n")
	seg := c.seg(p, TCPHTTP, TCP_ACK|TCP_PSH, c.sndNxt, c.rcvNxt, 512, req, p.cfg.Peer)
	c.sndNxt += uint32(len(req))
	reps := drive(t, p, ipPkt(seg, ProtoTCP, c.ip, p.cfg.Peer))
	var body []byte
	for _, r := range reps {
		body = append(body, r.data...)
	}
	if !bytes.HasPrefix(body, []byte("HTTP/1.0 200 OK\r\n")) {
		t.Fatalf("HTTP response = %q", body)
	}
}

func TestTCPClosedPortRST(t *testing.T) {
	p := New(Config{})
	c := newTCPClient(4002)
	syn := c.seg(p, 9999, TCP_SYN, c.iss, 0, 512, nil, p.cfg.Peer)
	reps := drive(t, p, ipPkt(syn, ProtoTCP, c.ip, p.cfg.Peer))
	if len(reps) != 1 || reps[0].flags&TCP_RST == 0 {
		t.Fatalf("closed port: reps=%v", reps)
	}
	if reps[0].ack != c.iss+1 {
		t.Fatalf("RST ack=%d want %d", reps[0].ack, c.iss+1)
	}
}

func TestTCPRetransmitAndDup(t *testing.T) {
	p := New(Config{})
	c := newTCPClient(4003)
	handshake(t, p, c, TCPEcho)
	data := []byte("hello-retransmit")
	seg := c.seg(p, TCPEcho, TCP_ACK|TCP_PSH, c.sndNxt, c.rcvNxt, 512, data, p.cfg.Peer)
	c.sndNxt += uint32(len(data))
	reps := drive(t, p, ipPkt(seg, ProtoTCP, c.ip, p.cfg.Peer))
	var echoed []byte
	var echoSeq, peerIssPlus1 uint32
	for _, r := range reps {
		if len(r.data) > 0 && echoSeq == 0 {
			echoSeq = r.seq
		}
		echoed = append(echoed, r.data...)
		peerIssPlus1 = r.ack // peer's ack of our data == its SYN seq + 1 + ...
	}
	if !bytes.Equal(echoed, data) {
		t.Fatalf("first echo = %q", echoed)
	}
	// Withhold the ACK for the echo: a duplicate ACK (ack stuck at the
	// SYN+ACK's ack... here: ack == echoSeq, i.e. nothing of the echo
	// acknowledged) must make the peer resend the unacked echo segment
	// with the SAME sequence number.
	dupAck := c.seg(p, TCPEcho, TCP_ACK, c.sndNxt, echoSeq, 512, nil, p.cfg.Peer)
	reps = drive(t, p, ipPkt(dupAck, ProtoTCP, c.ip, p.cfg.Peer))
	var resent []byte
	for _, r := range reps {
		if len(r.data) > 0 && r.seq != echoSeq {
			t.Fatalf("resent seq=%d want %d", r.seq, echoSeq)
		}
		resent = append(resent, r.data...)
	}
	if !bytes.Equal(resent, data) {
		t.Fatalf("resent after dupACK = %q want %q", resent, data)
	}
	// Now ACK the echo properly; the peer drains its send buffer.
	ackEcho := c.seg(p, TCPEcho, TCP_ACK, c.sndNxt, echoSeq+uint32(len(data)), 512, nil, p.cfg.Peer)
	drive(t, p, ipPkt(ackEcho, ProtoTCP, c.ip, p.cfg.Peer))
	// Retransmitted duplicate data segment: peer re-ACKs only, no re-echo.
	dup := c.seg(p, TCPEcho, TCP_ACK|TCP_PSH, c.sndNxt-uint32(len(data)), peerIssPlus1, 512, data, p.cfg.Peer)
	reps = drive(t, p, ipPkt(dup, ProtoTCP, c.ip, p.cfg.Peer))
	for _, r := range reps {
		if len(r.data) != 0 {
			t.Fatalf("dup data after ack produced %d bytes of new data", len(r.data))
		}
	}
}

func repsAck(reps []parsedSeg) uint32 {
	for _, r := range reps {
		if r.flags&TCP_ACK != 0 {
			return r.ack
		}
	}
	return 0
}

func TestTCPFINClose(t *testing.T) {
	p := New(Config{})
	c := newTCPClient(4004)
	handshake(t, p, c, TCPEcho)
	data := []byte("bye")
	seg := c.seg(p, TCPEcho, TCP_ACK|TCP_PSH, c.sndNxt, c.rcvNxt, 512, data, p.cfg.Peer)
	c.sndNxt += uint32(len(data))
	reps := drive(t, p, ipPkt(seg, ProtoTCP, c.ip, p.cfg.Peer))
	var echoed []byte
	var peerAck uint32
	for _, r := range reps {
		echoed = append(echoed, r.data...)
		peerAck = r.ack
	}
	if !bytes.Equal(echoed, data) {
		t.Fatalf("echo = %q", echoed)
	}
	// Client ACKs echo, then sends FIN.
	ackFin := c.seg(p, TCPEcho, TCP_ACK|TCP_FIN, c.sndNxt, peerAck, 512, nil, p.cfg.Peer)
	c.sndNxt++
	reps = drive(t, p, ipPkt(ackFin, ProtoTCP, c.ip, p.cfg.Peer))
	sawFin := false
	for _, r := range reps {
		if r.flags&TCP_FIN != 0 {
			sawFin = true
			// ACK the peer FIN; connection should be dropped peer-side.
			ack := c.seg(p, TCPEcho, TCP_ACK, c.sndNxt, r.seq+1, 512, nil, p.cfg.Peer)
			drive(t, p, ipPkt(ack, ProtoTCP, c.ip, p.cfg.Peer))
		}
	}
	if !sawFin {
		t.Fatalf("peer never sent FIN after client FIN (reps=%v)", reps)
	}
	if len(p.tcp.conns) != 0 {
		t.Fatalf("conn not cleaned up: %d conns", len(p.tcp.conns))
	}
	if p.Stats().TCPIn == 0 || p.Stats().TCPOut == 0 {
		t.Fatalf("TCP stats not counted: %+v", p.Stats())
	}
}

func TestTCPBadChecksumDropped(t *testing.T) {
	p := New(Config{})
	c := newTCPClient(4005)
	syn := c.seg(p, TCPEcho, TCP_SYN, c.iss, 0, 512, nil, p.cfg.Peer)
	syn[10] ^= 0xFF // corrupt payload-area byte (window hi) -> checksum fails
	reps := drive(t, p, ipPkt(syn, ProtoTCP, c.ip, p.cfg.Peer))
	if len(reps) != 0 {
		t.Fatalf("bad-checksum SYN answered with %d segs", len(reps))
	}
}
