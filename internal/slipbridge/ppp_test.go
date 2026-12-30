package slipbridge

import (
	"bytes"
	"encoding/binary"
	"net"
	"testing"

	"apple2-lab/internal/vjhc"
)

func feedPPPBytes(t *testing.T, d *PPPDecoder, b []byte) (uint16, []byte, bool) {
	t.Helper()
	var proto uint16
	var info []byte
	got := false
	for _, c := range b {
		p, inf, err := d.Feed(c)
		if err == ErrPPPBadFrame {
			t.Fatalf("bad frame on clean encode")
		}
		if err != nil {
			t.Fatalf("feed err: %v", err)
		}
		if inf != nil {
			proto, info, got = p, inf, true
		}
	}
	return proto, info, got
}

func TestPPPFramingRoundTripAndFCS(t *testing.T) {
	// Known-shape frame: FLAG FF03 proto info fcs FLAG, with bytes that
	// must be escaped (FLAG, ESC, and a control byte).
	info := []byte{1, 2, 0x7E, 0x7D, 0x01, 'A'}
	frame := pppEncode(PPPProtoIP, info)
	if frame[0] != Flag || frame[len(frame)-1] != Flag {
		t.Fatalf("frame not FLAG-delimited: % x", frame)
	}
	d := &PPPDecoder{}
	proto, got, ok := feedPPPBytes(t, d, frame)
	if !ok || proto != PPPProtoIP || !bytes.Equal(got, info) {
		t.Fatalf("round trip proto=%#x info=%v ok=%v", proto, got, ok)
	}
	// Corrupt one info byte in the raw (pre-FCS) body: residual must fail.
	raw := []byte{0xFF, 0x03, 0x00, 0x21}
	raw = append(raw, info...)
	f := pppFCS(raw) ^ 0xFFFF
	raw = append(raw, byte(f), byte(f>>8))
	if !pppFrameGood(raw) {
		t.Fatal("fresh FCS does not verify")
	}
	raw[5] ^= 0xFF
	if pppFrameGood(raw) {
		t.Fatal("corrupted FCS still verifies")
	}
	// Corruption on the wire is reported as a bad frame and resyncs.
	bad := append([]byte(nil), frame...)
	bad[3] ^= 0x01
	d2 := &PPPDecoder{}
	sawBad := false
	for _, c := range bad {
		if _, _, err := d2.Feed(c); err == ErrPPPBadFrame {
			sawBad = true
		}
	}
	if !sawBad {
		t.Fatal("corrupt frame not reported")
	}
	// Tolerant receive: no addr/ctrl, 1-byte protocol.
	body := []byte{0x21}
	body = append(body, info...)
	f2 := pppFCS(body) ^ 0xFFFF
	body = append(body, byte(f2), byte(f2>>8))
	p2, inf2, ok2 := pppDecodeBody(body)
	if !ok2 || p2 != PPPProtoIP || !bytes.Equal(inf2, info) {
		t.Fatalf("PFC decode proto=%#x ok=%v", p2, ok2)
	}
}

// driveLCPToOpen runs both LCP directions to OPENED and returns our IPCP
// Configure-Request captured from the outputs.
func driveLCPToOpen(t *testing.T, p *Peer) []byte {
	t.Helper()
	// Our start frame: LCP ConfReq.
	start := p.PPPStartFrames()
	if len(start) != 1 || start[0].info[0] != pppConfReq {
		t.Fatalf("start frames = %+v", start)
	}
	ourLCPID := start[0].info[1]
	// Peer ConfReq (MRU 296 + ACCM 0, like ppp_core defaults) -> Ack.
	peerReq := confPacket(pppConfReq, 7, append(optMRU(296), optACCM(0)...))
	out := p.HandlePPP(PPPProtoLCP, peerReq)
	if len(out) != 1 || out[0].info[0] != pppConfAck {
		t.Fatalf("peer LCP ConfReq reply = %+v", out)
	}
	// Ack for ours -> LCP open; IPCP ConfReq must now be emitted.
	out = p.HandlePPP(PPPProtoLCP, confPacket(pppConfAck, ourLCPID, nil))
	if len(out) != 1 || out[0].proto != PPPProtoIPCP || out[0].info[0] != pppConfReq {
		t.Fatalf("expected IPCP ConfReq after LCP open, got %+v", out)
	}
	return out[0].info
}

func TestPPPLCPIPCPHandshake(t *testing.T) {
	p := New(Config{})
	ipcpReq := driveLCPToOpen(t, p)
	// Ack our IPCP request (IP + DNS + VJHC options echoed back).
	out := p.HandlePPP(PPPProtoIPCP, confPacket(pppConfAck, ipcpReq[1], nil))
	if len(out) != 0 {
		t.Fatalf("unexpected IPCP Ack reply %v", out)
	}
	// Peer IPCP ConfReq with 0.0.0.0 IP and DNS -> Nak with assignments.
	zero := net.IPv4(0, 0, 0, 0)
	opts := optIP(pppOptIPAddr, zero)
	opts = append(opts, optIP(pppOptDNS1, zero)...)
	opts = append(opts, optVJHC()...)
	out = p.HandlePPP(PPPProtoIPCP, confPacket(pppConfReq, 3, opts))
	if len(out) != 1 || out[0].info[0] != pppConfNak {
		t.Fatalf("0.0.0.0 IPCP reply = %+v, want ConfNak", out)
	}
	nakOpts := out[0].info[4:]
	var sawIP, sawDNS bool
	eachOpt(nakOpts, func(typ byte, val []byte) bool {
		switch typ {
		case pppOptIPAddr:
			sawIP = net.IP(val).Equal(p.cfg.IP)
		case pppOptDNS1:
			sawDNS = net.IP(val).Equal(p.cfg.Peer)
		}
		return true
	})
	if !sawIP || !sawDNS {
		t.Fatalf("Nak assignments ip=%v dns=%v", sawIP, sawDNS)
	}
	// Peer resends with assigned values + VJHC -> Ack; link up, VJHC on.
	opts = optIP(pppOptIPAddr, p.cfg.IP)
	opts = append(opts, optIP(pppOptDNS1, p.cfg.Peer)...)
	opts = append(opts, optVJHC()...)
	out = p.HandlePPP(PPPProtoIPCP, confPacket(pppConfReq, 4, opts))
	if len(out) != 1 || out[0].info[0] != pppConfAck {
		t.Fatalf("assigned IPCP reply = %+v, want ConfAck", out)
	}
	if !p.ppp.up() {
		t.Fatal("PPP not up after both IPCP acks")
	}
	if !p.compressOut {
		t.Fatal("VJHC outbound compression not enabled after both-way ack")
	}
}

func TestPPPLCPRejectAndEcho(t *testing.T) {
	p := New(Config{})
	// Peer ConfReq with an unknown option (Magic=5) -> ConfRej that option.
	opts := append(optMRU(296), putOpt(nil, 5, []byte{0, 0, 0, 1})...)
	out := p.HandlePPP(PPPProtoLCP, confPacket(pppConfReq, 9, opts))
	if len(out) != 1 || out[0].info[0] != pppConfRej {
		t.Fatalf("magic option reply = %+v, want ConfRej", out)
	}
	found := false
	eachOpt(out[0].info[4:], func(typ byte, val []byte) bool {
		if typ == 5 {
			found = true
		}
		return true
	})
	if !found {
		t.Fatal("ConfRej did not list the Magic option")
	}
	// Echo-Req -> Echo-Rep with same id and payload.
	echo := []byte{pppEchoReq, 42, 0, 9}
	echo = append(echo, 0xDE, 0xAD, 0xBE, 0xEF, 'x')
	out = p.HandlePPP(PPPProtoLCP, echo)
	if len(out) != 1 || out[0].info[0] != pppEchoRep || out[0].info[1] != 42 ||
		!bytes.Equal(out[0].info[4:], echo[4:]) {
		t.Fatalf("echo reply = %+v", out)
	}
	// Terminate: TermReq -> TermAck and session reset.
	term := []byte{pppTermReq, 3, 0, 4}
	out = p.HandlePPP(PPPProtoLCP, term)
	if len(out) != 1 || out[0].info[0] != pppTermAck {
		t.Fatalf("term reply = %+v", out)
	}
	if p.ppp.lcpPeerAck {
		t.Fatal("LCP state not reset after Terminate")
	}
}

func TestPPPVJHCOverPPP(t *testing.T) {
	p := New(Config{})
	ipcpReq := driveLCPToOpen(t, p)
	p.HandlePPP(PPPProtoIPCP, confPacket(pppConfAck, ipcpReq[1], nil))
	opts := optIP(pppOptIPAddr, p.cfg.IP)
	opts = append(opts, optIP(pppOptDNS1, p.cfg.Peer)...)
	opts = append(opts, optVJHC()...)
	p.HandlePPP(PPPProtoIPCP, confPacket(pppConfReq, 4, opts))
	if !p.compressOut {
		t.Fatal("precondition: compressOut off")
	}
	c := newTCPClient(4006)
	// SYN over plain IPv4 PPP (SYNs are never compressed).
	syn := c.seg(p, TCPEcho, TCP_SYN, c.iss, 0, 512, nil, p.cfg.Peer)
	out := p.HandlePPP(PPPProtoIP, ipPkt(syn, ProtoTCP, c.ip, p.cfg.Peer))
	if len(out) != 1 || out[0].proto != PPPProtoIP {
		t.Fatalf("SYNACK over PPP = %+v", out)
	}
	sa := parseSeg(out[0].info)
	c.rcvNxt = sa.seq + 1
	c.sndUna = c.iss + 1
	ackSeg := c.seg(p, TCPEcho, TCP_ACK, c.sndNxt, c.rcvNxt, 512, nil, p.cfg.Peer)
	p.HandlePPP(PPPProtoIP, ipPkt(ackSeg, ProtoTCP, c.ip, p.cfg.Peer))
	// Data segment compressed with a fresh RFC1144 compressor, sent as
	// VJHC (0x002D) or uncompressed-TCP (0x002F) per compressor output.
	data := []byte("vjhc-over-ppp")
	dseg := c.seg(p, TCPEcho, TCP_ACK|TCP_PSH, c.sndNxt, c.rcvNxt, 512, data, p.cfg.Peer)
	c.sndNxt += uint32(len(data))
	dpkt := ipPkt(dseg, ProtoTCP, c.ip, p.cfg.Peer)
	comp := &vjhc.Compressor{}
	ctyp, cbody := comp.Compress(dpkt)
	var proto uint16 = PPPProtoIP
	switch ctyp {
	case TypeCompTCP:
		proto = PPPProtoVJHC
	case TypeUncompTCP:
		proto = PPPProtoVJHCU
	}
	out = p.HandlePPP(proto, cbody)
	// Collect echo data, decompressing if the peer compressed its reply.
	decomp := &vjhc.Decompressor{}
	var echoed []byte
	for _, f := range out {
		var pkt []byte
		switch f.proto {
		case PPPProtoIP:
			pkt = f.info
		case PPPProtoVJHC:
			d, err := decomp.Decompress(TypeCompTCP, f.info)
			if err != nil {
				t.Fatalf("reply decompress: %v", err)
			}
			pkt = d
		case PPPProtoVJHCU:
			d, err := decomp.Decompress(TypeUncompTCP, f.info)
			if err != nil {
				t.Fatalf("reply decompress: %v", err)
			}
			pkt = d
		default:
			t.Fatalf("unexpected reply proto %#x", f.proto)
		}
		echoed = append(echoed, parseSeg(pkt).data...)
	}
	if !bytes.Equal(echoed, data) {
		t.Fatalf("VJHC echo = %q want %q (in proto %#x)", echoed, data, proto)
	}
	_ = binary.BigEndian
}

func TestPPPSecondSessionAfterTerminate(t *testing.T) {
	p := New(Config{})
	driveLCPToOpen(t, p)
	// Terminate, then a fresh session must negotiate again from scratch.
	term := []byte{pppTermReq, 3, 0, 8, 0, 0, 0, 1}
	out := p.HandlePPP(PPPProtoLCP, term)
	if len(out) != 1 || out[0].info[0] != pppTermAck {
		t.Fatalf("term reply = %+v", out)
	}
	if !p.ppp.stopped {
		t.Fatal("state not stopped after Terminate")
	}
	// New ServePPP session: start frames + full handshake again.
	start := p.PPPStartFrames()
	if len(start) != 1 || start[0].info[0] != pppConfReq {
		t.Fatalf("restart frames = %+v", start)
	}
	peerReq := confPacket(pppConfReq, 11, append(optMRU(296), optACCM(0)...))
	out = p.HandlePPP(PPPProtoLCP, peerReq)
	if len(out) != 1 || out[0].info[0] != pppConfAck {
		t.Fatalf("second-session LCP reply = %+v", out)
	}
	out = p.HandlePPP(PPPProtoLCP, confPacket(pppConfAck, start[0].info[1], nil))
	if len(out) != 1 || out[0].proto != PPPProtoIPCP {
		t.Fatalf("second session did not reopen IPCP: %+v", out)
	}
}
