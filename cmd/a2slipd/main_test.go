package main

import (
	"encoding/binary"
	"net"
	"testing"

	"apple2-lab/internal/slipbridge"
)

// TestListenerAnswersPing drives the real listener path: a TCP client sends one
// framed ICMP Echo Request and must read back a framed Echo Reply.
func TestListenerAnswersPing(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	p := slipbridge.New(slipbridge.Config{
		IP:   net.IPv4(10, 77, 0, 2),
		Peer: net.IPv4(10, 77, 0, 1),
		MTU:  576,
	})
	go func() {
		c, err := ln.Accept()
		if err != nil {
			return
		}
		_ = slipbridge.Serve(c, p)
	}()

	c, err := net.Dial("tcp", ln.Addr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()

	icmp := make([]byte, 8)
	icmp[0] = slipbridge.ICMPEcho
	binary.BigEndian.PutUint16(icmp[4:6], 0x4321)
	icmp[6], icmp[7] = 0, 7
	binary.BigEndian.PutUint16(icmp[2:4], cs(icmp))

	pkt := make([]byte, 28)
	pkt[0] = 0x45
	binary.BigEndian.PutUint16(pkt[2:4], 28)
	pkt[4], pkt[5] = 0, 1
	pkt[8] = 64
	pkt[9] = slipbridge.ProtoICMP
	copy(pkt[12:16], net.IPv4(10, 77, 0, 1).To4())
	copy(pkt[16:20], net.IPv4(10, 77, 0, 2).To4())
	binary.BigEndian.PutUint16(pkt[10:12], cs(pkt[:20]))
	copy(pkt[20:], icmp)

	if _, err := c.Write(slipbridge.Encode(slipbridge.TypeIPv4, pkt)); err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, 256)
	n, err := c.Read(buf)
	if err != nil {
		t.Fatal(err)
	}
	var d slipbridge.Decoder
	var got []byte
	for _, b := range buf[:n] {
		_, out, derr := d.Feed(b)
		if derr != nil {
			t.Fatalf("dropped the reply: %v", derr)
		}
		if out != nil {
			got = out
		}
	}
	if len(got) < 28 {
		t.Fatalf("the reply is short: %d bytes", len(got))
	}
	if got[9] != slipbridge.ProtoICMP || got[20] != slipbridge.ICMPEchoReply {
		t.Fatalf("not an echo reply: proto=%d type=%d", got[9], got[20])
	}
	if !net.IP(got[12:16]).Equal(net.IPv4(10, 77, 0, 2)) {
		t.Fatalf("the reply source is %v", net.IP(got[12:16]))
	}
	if s := p.Stats(); s.ICMPIn != 1 || s.ICMPOut != 1 {
		t.Fatalf("counters: %+v", s)
	}
}

func cs(b []byte) uint16 {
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
