package slipbridge

// Minimal userspace TCP peer for the zero-root a2slipd peer (A2-714):
// RFC 793 passive-open server on the peer address (documentation example
// 192.0.2.1) answering port 7 (echo), port 13 (daytime) and port 80 (minimal
// HTTP/1.0 200),
// with RST for closed ports. MSS is negotiated at 256 (the C tcp_core's
// cap), sends are window- and MSS-segmented, duplicate/retransmitted
// segments are deduped by sequence number and re-ACKed, and unacked data
// is resent on duplicate ACKs or duplicate data. Sequence arithmetic is
// wraparound-safe (int32 deltas), mirroring os/maux/netd/tcp_core.c.

import (
	"encoding/binary"
	"fmt"
	"net"
	"time"
)

const (
	TCPEcho    = 7
	TCPDaytime = 13
	TCPHTTP    = 80

	tcpWindow      = 512 // advertised receive window, matches the C ring
	tcpMSS         = 256 // our advertised MSS and send cap
	tcpFinWait     = 1   // our FIN sent, awaiting its ACK
	tcpEstablished = 2
	tcpSynRcvd     = 3
	tcpCloseWait   = 4 // peer FIN received; our FIN may still be pending
)

type tcpTuple struct {
	srcIP string
	sport uint16
	dport uint16
}

type tcpConn struct {
	state    int
	service  uint16
	remoteIP net.IP
	sport    uint16
	dport    uint16

	iss     uint32
	sndUna  uint32
	sndNxt  uint32 // next seq to transmit (data end; FIN occupies finSeq)
	rcvNxt  uint32
	peerWin uint32
	peerMSS int

	sendBuf   []byte // queued application data not yet fully sent
	sendBase  uint32 // sequence of sendBuf[0] once transmission starts
	sentOff   int    // bytes of sendBuf already transmitted (<= len)
	finSeq    uint32
	finSent   bool
	peerFin   bool
	responded bool   // http/daytime payload queued
	reqBuf    []byte // http request accumulator
	dupAcks   int
}

type tcpPeer struct {
	conns   map[tcpTuple]*tcpConn
	issNext uint32
}

func newTCPPeer() *tcpPeer {
	return &tcpPeer{conns: make(map[tcpTuple]*tcpConn), issNext: 0x71400000}
}

func seqBefore(a, b uint32) bool { return int32(a-b) < 0 }
func seqLE(a, b uint32) bool     { return int32(a-b) <= 0 }

func tcpChecksum(src, dst net.IP, seg []byte) uint16 {
	var s uint32
	a, b := src.To4(), dst.To4()
	s += uint32(a[0])<<8 | uint32(a[1])
	s += uint32(a[2])<<8 | uint32(a[3])
	s += uint32(b[0])<<8 | uint32(b[1])
	s += uint32(b[2])<<8 | uint32(b[3])
	s += ProtoTCP
	s += uint32(len(seg))
	return ^foldSum(s, seg)
}

func foldSum(s uint32, b []byte) uint16 {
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
	return uint16(s)
}

func tcpOK(src, dst net.IP, seg []byte) bool {
	return tcpChecksum(src, dst, seg) == 0
}

// buildSeg writes one TCP segment (header+payload) with checksum. mssOpt
// adds the MSS option (SYN/SYN+ACK only).
func (p *Peer) buildTCP(dst net.IP, sport, dport uint16, flags byte,
	seq, ack uint32, payload []byte, mssOpt bool) []byte {
	hdr := 20
	if mssOpt {
		hdr = 24
	}
	seg := make([]byte, hdr+len(payload))
	binary.BigEndian.PutUint16(seg[0:2], sport)
	binary.BigEndian.PutUint16(seg[2:4], dport)
	binary.BigEndian.PutUint32(seg[4:8], seq)
	binary.BigEndian.PutUint32(seg[8:12], ack)
	seg[12] = byte(hdr / 4 << 4)
	seg[13] = flags
	binary.BigEndian.PutUint16(seg[14:16], tcpWindow)
	if mssOpt {
		seg[20] = 2 // kind MSS
		seg[21] = 4
		binary.BigEndian.PutUint16(seg[22:24], tcpMSS)
	}
	copy(seg[hdr:], payload)
	binary.BigEndian.PutUint16(seg[16:18], tcpChecksum(p.cfg.Peer, dst, seg))
	return seg
}

// handleTCP processes one TCP segment for the peer and returns complete
// IPv4 datagrams to send back (possibly several for multi-segment data).
func (p *Peer) handleTCP(src, dst net.IP, seg []byte) [][]byte {
	if len(seg) < 20 {
		p.stats.Bad++
		return nil
	}
	hdrlen := int(seg[12]>>4) * 4
	if hdrlen < 20 || hdrlen > 60 || hdrlen > len(seg) {
		p.stats.Bad++
		return nil
	}
	if !tcpOK(src, dst, seg) {
		p.stats.Bad++
		return nil
	}
	p.stats.TCPIn++
	sport := binary.BigEndian.Uint16(seg[0:2])
	dport := binary.BigEndian.Uint16(seg[2:4])
	seq := binary.BigEndian.Uint32(seg[4:8])
	ack := binary.BigEndian.Uint32(seg[8:12])
	win := uint32(binary.BigEndian.Uint16(seg[14:16]))
	flags := seg[13]
	payload := seg[hdrlen:]

	key := tcpTuple{srcIP: string(src.To4()), sport: sport, dport: dport}
	c := p.tcp.conns[key]

	// RST rules for segments with no matching connection.
	if c == nil {
		if flags&TCP_RST != 0 {
			return nil
		}
		switch {
		case flags&TCP_SYN != 0 && flags&TCP_ACK == 0 && supportedPort(dport):
			return p.tcpPassiveOpen(src, key, sport, dport, seq, win, seg, hdrlen)
		default:
			return [][]byte{p.rstPacket(src, sport, dport, flags, seq, ack, len(payload))}
		}
	}

	// Established-connection processing.
	if flags&TCP_RST != 0 {
		if seq == c.rcvNxt || (seqLE(c.rcvNxt, seq) && seqLE(seq, c.rcvNxt+tcpWindow)) {
			delete(p.tcp.conns, key)
		}
		return nil
	}
	if flags&TCP_SYN != 0 && c.state != tcpSynRcvd {
		// Stray SYN on a live connection: bare ACK (challenge-style).
		return [][]byte{p.tcpPacket(c, TCP_ACK, c.sndNxt, nil, false)}
	}

	var out [][]byte
	emit := func(pkt []byte) { out = append(out, pkt) }

	if c.state == tcpSynRcvd {
		if flags&TCP_SYN != 0 && flags&TCP_ACK == 0 {
			// Duplicate SYN (our SYN+ACK was lost): resend it.
			emit(p.tcpPacket(c, TCP_SYN|TCP_ACK, c.iss, nil, true))
			return out
		}
		if flags&TCP_ACK == 0 || ack != c.iss+1 {
			emit(p.tcpPacket(c, TCP_ACK, c.sndNxt, nil, false))
			return out
		}
		c.state = tcpEstablished
		c.sndUna = c.iss + 1
		c.peerWin = win
		if c.service == TCPDaytime {
			c.queueAppData([]byte(daytimeBanner()))
			c.responded = true
		}
		// fall through: the completing ACK may carry data
	} else if flags&TCP_ACK != 0 {
		effNxt := c.sndNxt
		if c.finSent {
			effNxt = c.finSeq + 1
		}
		if seqLE(c.sndUna, ack) && seqLE(ack, effNxt) {
			if seqBefore(c.sndUna, ack) {
				c.sndUna = ack
				c.dupAcks = 0
				// drop acknowledged application bytes
				if n := int(ack - c.sendBase); n > 0 && n <= len(c.sendBuf) {
					c.sendBuf = append([]byte(nil), c.sendBuf[n:]...)
					c.sentOff -= n
					if c.sentOff < 0 {
						c.sentOff = 0
					}
					c.sendBase = ack
				}
				if c.finSent && ack == c.finSeq+1 {
					delete(p.tcp.conns, key)
					return out
				}
			} else if ack == c.sndUna && seqBefore(c.sndUna, effNxt) {
				c.dupAcks++
			}
			c.peerWin = win
		}
	}

	// Receive data / FIN, in-order only (duplicates trimmed, early dropped).
	dlen := len(payload)
	dseq := seq
	if c.state == tcpEstablished || c.state == tcpCloseWait {
		if seqBefore(dseq, c.rcvNxt) {
			trim := int(c.rcvNxt - dseq)
			if trim >= dlen && flags&TCP_FIN == 0 {
				// duplicate of consumed bytes: re-ACK and resend unacked
				emit(p.tcpPacket(c, TCP_ACK, c.sndNxt, nil, false))
				out = append(out, c.resendUnacked(p)...)
				return out
			}
			if trim < dlen {
				payload = payload[trim:]
				dseq += uint32(trim)
				dlen -= trim
			}
		}
		if dseq == c.rcvNxt && dlen > 0 {
			c.rcvNxt += uint32(dlen)
			switch c.service {
			case TCPEcho:
				c.queueAppData(payload)
			case TCPHTTP:
				c.reqBuf = append(c.reqBuf, payload...)
				if !c.responded && httpRequestComplete(c.reqBuf) {
					c.queueAppData([]byte(httpResponse()))
					c.responded = true
				}
			}
		}
		if flags&TCP_FIN != 0 && seq+uint32(len(seg[hdrlen:])) == c.rcvNxt {
			c.rcvNxt++
			c.peerFin = true
			if c.state == tcpEstablished {
				c.state = tcpCloseWait
			}
			if c.service == TCPHTTP && !c.responded {
				c.queueAppData([]byte(httpResponse()))
				c.responded = true
			}
		}
	}

	// Send pending data (segmented by peer MSS and window), then FIN when
	// its turn comes. A duplicate ACK (or dup data above) also lands here.
	out = append(out, c.pump(p)...)
	if c.dupAcks > 0 && seqBefore(c.sndUna, c.sndNxt) {
		out = append(out, c.resendUnacked(p)...)
		c.dupAcks = 0
	}
	if finDue(c) {
		c.finSeq = c.sndNxt
		c.finSent = true
		c.state = tcpFinWait
		emit(p.tcpPacket(c, TCP_ACK|TCP_FIN, c.finSeq, nil, false))
	} else if dlen > 0 || flags&TCP_FIN != 0 || c.state == tcpSynRcvd {
		emit(p.tcpPacket(c, TCP_ACK, c.sndNxt, nil, false))
	}
	return out
}

func supportedPort(dport uint16) bool {
	return dport == TCPEcho || dport == TCPDaytime || dport == TCPHTTP
}

func (p *Peer) tcpPassiveOpen(src net.IP, key tcpTuple, sport, dport uint16,
	seq uint32, win uint32, seg []byte, hdrlen int) [][]byte {
	c := &tcpConn{
		service:  dport,
		remoteIP: append(net.IP(nil), src...),
		sport:    sport,
		dport:    dport,
		peerWin:  win,
		peerMSS:  parseMSS(seg, hdrlen),
	}
	c.iss = p.tcp.issNext
	p.tcp.issNext += 0x10000
	c.sndUna = c.iss
	c.sndNxt = c.iss + 1
	c.sendBase = c.sndNxt
	c.rcvNxt = seq + 1
	c.state = tcpSynRcvd
	p.tcp.conns[key] = c
	pkt := p.tcpPacket(c, TCP_SYN|TCP_ACK, c.iss, nil, true)
	return [][]byte{pkt}
}

func parseMSS(seg []byte, hdrlen int) int {
	mss := tcpMSS
	for i := 20; i+1 < hdrlen; {
		kind := seg[i]
		if kind == 0 {
			break
		}
		if kind == 1 {
			i++
			continue
		}
		olen := int(seg[i+1])
		if olen < 2 || i+olen > hdrlen {
			break
		}
		if kind == 2 && olen == 4 {
			mss = int(binary.BigEndian.Uint16(seg[i+2 : i+4]))
			if mss > tcpMSS {
				mss = tcpMSS
			}
			if mss < 1 {
				mss = tcpMSS
			}
		}
		i += olen
	}
	return mss
}

func (c *tcpConn) queueAppData(b []byte) {
	if c.sendBase == 0 && c.state == tcpSynRcvd {
		c.sendBase = c.sndNxt
	}
	if len(c.sendBuf) == 0 {
		// base of the next queued byte is the sequence after all sent data
		c.sendBase = c.sndUna + uint32(c.sentOff)
		if seqBefore(c.sendBase, c.sndNxt) {
			c.sendBase = c.sndNxt
		}
	}
	c.sendBuf = append(c.sendBuf, b...)
}

// pump emits not-yet-transmitted application data, segmented by the peer
// MSS and remaining window. It advances sndNxt/sentOff.
func (c *tcpConn) pump(p *Peer) [][]byte {
	var out [][]byte
	for c.sentOff < len(c.sendBuf) {
		inFlight := c.sndNxt - c.sndUna
		if inFlight >= c.peerWin {
			break
		}
		n := c.peerMSS
		if rem := len(c.sendBuf) - c.sentOff; n > rem {
			n = rem
		}
		if room := int(c.peerWin - inFlight); n > room {
			n = room
		}
		if n <= 0 {
			break
		}
		seq := c.sendBase + uint32(c.sentOff)
		out = append(out, p.tcpPacket(c, TCP_ACK|TCP_PSH, seq, c.sendBuf[c.sentOff:c.sentOff+n], false))
		c.sentOff += n
		c.sndNxt += uint32(n)
	}
	return out
}

// resendUnacked retransmits unacknowledged data (and FIN) from sndUna.
func (c *tcpConn) resendUnacked(p *Peer) [][]byte {
	var out [][]byte
	if seqBefore(c.sndUna, c.sndNxt) {
		n := c.peerMSS
		if rem := int(c.sndNxt - c.sndUna); n > rem {
			n = rem
		}
		off := int(c.sndUna - c.sendBase)
		if off >= 0 && off+n <= len(c.sendBuf) {
			out = append(out, p.tcpPacket(c, TCP_ACK|TCP_PSH, c.sndUna, c.sendBuf[off:off+n], false))
		}
	}
	if c.finSent && seqBefore(c.sndUna, c.finSeq+1) && !seqBefore(c.sndUna, c.sndNxt) {
		out = append(out, p.tcpPacket(c, TCP_ACK|TCP_FIN, c.finSeq, nil, false))
	}
	return out
}

// finDue reports whether our FIN should go out now: all application data
// has been transmitted, and either the peer half-closed (echo) or the
// one-shot response (http/daytime) is fully acknowledged.
func finDue(c *tcpConn) bool {
	if c.finSent || c.sentOff < len(c.sendBuf) {
		return false
	}
	switch c.service {
	case TCPEcho:
		return c.peerFin
	case TCPHTTP, TCPDaytime:
		return c.responded && c.sndUna == c.sndNxt
	}
	return false
}

func (p *Peer) tcpPacket(c *tcpConn, flags byte, seq uint32, payload []byte, mssOpt bool) []byte {
	seg := p.buildTCP(c.remoteIP, c.dport, c.sport, flags, seq, c.rcvNxt, payload, mssOpt)
	pkt, _ := p.build(c.remoteIP, p.cfg.Peer, ProtoTCP, seg)
	return pkt
}

func (p *Peer) rstPacket(src net.IP, sport, dport uint16, flags byte, seq, ack uint32, dlen int) []byte {
	rflags := byte(TCP_RST)
	rseq := uint32(0)
	rack := uint32(0)
	if flags&TCP_ACK != 0 {
		rseq = ack
	} else {
		rflags |= TCP_ACK
		rack = seq + uint32(dlen)
		if flags&TCP_SYN != 0 {
			rack++
		}
		if flags&TCP_FIN != 0 {
			rack++
		}
	}
	seg := p.buildTCP(src, dport, sport, rflags, rseq, rack, nil, false)
	// RST segments carry a zero window.
	binary.BigEndian.PutUint16(seg[14:16], 0)
	binary.BigEndian.PutUint16(seg[16:18], 0)
	binary.BigEndian.PutUint16(seg[16:18], tcpChecksum(p.cfg.Peer, src, seg))
	pkt, _ := p.build(src, p.cfg.Peer, ProtoTCP, seg)
	return pkt
}

func daytimeBanner() string {
	return fmt.Sprintf("A2SLIPD DAYTIME %s UTC\r\n", time.Now().UTC().Format("2006-01-02 15:04:05"))
}

func httpRequestComplete(b []byte) bool {
	for i := 0; i+3 < len(b); i++ {
		if b[i] == '\r' && b[i+1] == '\n' && b[i+2] == '\r' && b[i+3] == '\n' {
			return true
		}
	}
	return false
}

func httpResponse() string {
	body := "a2slipd: minimal TCP peer is up. echo=7 daytime=13 http=80.\n"
	return fmt.Sprintf("HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %d\r\n\r\n%s", len(body), body)
}

// TCP flag bits (mirror tcp_core.h).
const (
	TCP_FIN = 0x01
	TCP_SYN = 0x02
	TCP_RST = 0x04
	TCP_PSH = 0x08
	TCP_ACK = 0x10
)
