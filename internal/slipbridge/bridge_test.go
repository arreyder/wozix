package slipbridge

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net"
	"testing"

	"apple2-lab/internal/vjhc"
)

var (
	apple = net.IPv4(10, 77, 0, 2)
	host  = net.IPv4(10, 77, 0, 1)
)

// buildIPv4 makes a datagram with a valid header checksum.
func buildIPv4(src, dst net.IP, proto byte, payload []byte) []byte {
	out := make([]byte, 20+len(payload))
	out[0] = 0x45
	binary.BigEndian.PutUint16(out[2:4], uint16(len(out)))
	out[4], out[5] = 0, 1
	out[8] = 64
	out[9] = proto
	copy(out[12:16], src.To4())
	copy(out[16:20], dst.To4())
	binary.BigEndian.PutUint16(out[10:12], checksum(out[:20]))
	copy(out[20:], payload)
	return out
}

func buildUDP(src, dst net.IP, sp, dp uint16, payload []byte) []byte {
	udp := make([]byte, 8+len(payload))
	binary.BigEndian.PutUint16(udp[0:2], sp)
	binary.BigEndian.PutUint16(udp[2:4], dp)
	binary.BigEndian.PutUint16(udp[4:6], uint16(len(udp)))
	copy(udp[8:], payload)
	c := udpChecksum(src, dst, udp)
	if c == 0 {
		c = 0xFFFF
	}
	binary.BigEndian.PutUint16(udp[6:8], c)
	return buildIPv4(src, dst, ProtoUDP, udp)
}

func TestICMPEchoReply(t *testing.T) {
	p := New(Config{IP: apple, Peer: host, MTU: 576})
	icmp := make([]byte, 16)
	icmp[0] = ICMPEcho
	binary.BigEndian.PutUint16(icmp[4:6], 0xBEEF)
	binary.BigEndian.PutUint16(icmp[6:8], 9)
	copy(icmp[8:], []byte("abcdefgh"))
	binary.BigEndian.PutUint16(icmp[2:4], checksum(icmp))
	req := buildIPv4(host, apple, ProtoICMP, icmp)

	typ, reply, ok := p.Handle(TypeIPv4, req)
	if !ok || typ != TypeIPv4 {
		t.Fatalf("no reply: ok=%v type=%#02x", ok, typ)
	}
	if reply[9] != ProtoICMP || reply[20] != ICMPEchoReply {
		t.Fatalf("reply proto/type: %d/%d", reply[9], reply[20])
	}
	if !net.IP(reply[12:16]).Equal(apple) || !net.IP(reply[16:20]).Equal(host) {
		t.Fatalf("reply addresses are not swapped: %v -> %v", net.IP(reply[12:16]), net.IP(reply[16:20]))
	}
	if vjhc.IPChecksum(reply[:20]) != 0 || checksum(reply[20:]) != 0 {
		t.Fatal("reply checksums are wrong")
	}
	if !bytes.Equal(reply[28:], []byte("abcdefgh")) {
		t.Fatal("the payload was not echoed")
	}
	s := p.Stats()
	if s.ICMPIn != 1 || s.ICMPOut != 1 || s.RXPackets != 1 || s.TXPackets != 1 {
		t.Fatalf("counters: %+v", s)
	}
}

func TestUDPEcho(t *testing.T) {
	p := New(Config{IP: apple, Peer: host, MTU: 576})
	req := buildUDP(host, apple, 40000, UDPEcho, []byte("hello"))
	_, reply, ok := p.Handle(TypeIPv4, req)
	if !ok || reply[9] != ProtoUDP {
		t.Fatalf("no UDP echo reply: %v", ok)
	}
	if got := binary.BigEndian.Uint16(reply[20:22]); got != UDPEcho {
		t.Fatalf("reply source port %d, want %d", got, UDPEcho)
	}
	if got := binary.BigEndian.Uint16(reply[22:24]); got != 40000 {
		t.Fatalf("reply destination port %d, want 40000", got)
	}
	if !bytes.Equal(reply[28:], []byte("hello")) {
		t.Fatal("the payload was not echoed")
	}
	if !udpOK(net.IP(reply[12:16]), net.IP(reply[16:20]), reply[20:]) {
		t.Fatal("the reply UDP checksum is wrong")
	}
	if s := p.Stats(); s.UDPIn != 1 || s.UDPOut != 1 {
		t.Fatalf("counters: %+v", s)
	}
}

func TestDNSQueryAnswered(t *testing.T) {
	calls := 0
	p := New(Config{IP: apple, Peer: host, MTU: 576, Resolver: func(name string) ([]net.IP, error) {
		calls++
		if name != "example.test" {
			return nil, errors.New("unexpected name " + name)
		}
		return []net.IP{net.IPv4(93, 184, 216, 34)}, nil
	}})
	q := buildQuery(t, "example.test", 0x4242)
	req := buildUDP(host, apple, 40000, UDPDNS, q)

	_, reply, ok := p.Handle(TypeIPv4, req)
	if !ok {
		t.Fatal("the DNS query was not answered")
	}
	if got := binary.BigEndian.Uint16(reply[20:22]); got != UDPDNS {
		t.Fatalf("reply source port %d, want 53", got)
	}
	dnsp := reply[28:]
	if len(dnsp) < 12 || binary.BigEndian.Uint16(dnsp[6:8]) != 1 {
		t.Fatalf("the reply has no answer: %x", dnsp)
	}
	if binary.BigEndian.Uint16(dnsp[0:2]) != 0x4242 {
		t.Fatal("the reply id does not match")
	}
	name, next, okName := readName(dnsp, 12)
	if !okName || name != "example.test" {
		t.Fatalf("question name %q ok=%v", name, okName)
	}
	an := next + 4 // the answers follow QTYPE+QCLASS
	if dnsp[an] != 0xC0 || dnsp[an+1] != 0x0C {
		t.Fatalf("the answer name is not the 0xC00C pointer: %x", dnsp[an:an+4])
	}
	if !bytes.Equal(dnsp[an+12:an+16], []byte{93, 184, 216, 34}) {
		t.Fatalf("the A record is wrong: %x", dnsp[an+12:an+16])
	}
	if calls != 1 {
		t.Fatalf("the resolver was called %d times", calls)
	}
	if s := p.Stats(); s.DNSIn != 1 {
		t.Fatalf("counters: %+v", s)
	}

	// A resolver failure becomes NXDOMAIN and still answers.
	p2 := New(Config{IP: apple, Peer: host, MTU: 576, Resolver: func(string) ([]net.IP, error) {
		return nil, errors.New("no such name")
	}})
	_, reply2, ok2 := p2.Handle(TypeIPv4, req)
	if !ok2 {
		t.Fatal("a failed lookup must still answer with an rcode")
	}
	if rcode := reply2[28+3] & 0x0F; rcode != 3 {
		t.Fatalf("rcode %d, want 3", rcode)
	}
}

func TestVJHCCompressedRoundTrip(t *testing.T) {
	p := New(Config{IP: apple, Peer: host, MTU: 576})
	first := tcpPacket(apple, host, 0x1234, 0x17, 1000, 2000, 0x18, 4096, []byte("payload!"))
	second := tcpPacket(apple, host, 0x1234, 0x17, 1008, 2000, 0x18, 4096, []byte("payload!"))

	c := &vjhc.Compressor{}
	typ0, body0 := c.Compress(first)
	if typ0 != vjhc.TypeUncompressedTCP {
		t.Fatalf("the first packet must go uncompressed, got %#02x", typ0)
	}
	got0, err := p.Decompress(typ0, body0)
	if err != nil {
		t.Fatalf("the uncompressed packet: %v", err)
	}
	if !bytes.Equal(got0, first) {
		t.Fatal("the uncompressed packet did not decode to the original")
	}

	typ, comp := c.Compress(second)
	if typ != vjhc.TypeCompressedTCP {
		t.Fatalf("the second packet must compress, got %#02x", typ)
	}
	got, err := p.Decompress(typ, comp)
	if err != nil {
		t.Fatalf("decompress: %v", err)
	}
	if !bytes.Equal(got, second) {
		t.Fatalf("VJHC round trip differs:\n got %x\nwant %x", got, second)
	}
	if s := p.Stats(); s.VJCompressed != 1 || s.VJUncompressed != 1 {
		t.Fatalf("counters: %+v", s)
	}
}

func TestLinkErrorTossesCompressed(t *testing.T) {
	p := New(Config{IP: apple, Peer: host, MTU: 576})
	pkt := tcpPacket(apple, host, 0x1234, 0x17, 1000, 2000, 0x18, 4096, []byte("x"))
	c := &vjhc.Compressor{}
	_, comp := c.Compress(pkt)
	c2 := &vjhc.Compressor{}
	typ, first := c2.Compress(tcpPacket(apple, host, 0x1111, 0x17, 1, 0, 0x02, 1024, nil))
	if typ != vjhc.TypeIP {
		t.Fatal("expected an uncompressed SYN")
	}
	_ = first
	p.LinkError()
	if _, err := p.Decompress(TypeCompTCP, comp); err == nil {
		t.Fatal("a compressed packet must be tossed after LinkError")
	}
	if p.Stats().CRCErrors != 1 {
		t.Fatalf("the link error was not counted: %+v", p.Stats())
	}
}

func TestRejectsAndCounters(t *testing.T) {
	p := New(Config{IP: apple, Peer: host, MTU: 576})

	// Bad header checksum.
	bad := buildIPv4(host, apple, ProtoICMP, []byte{ICMPEcho, 0, 0, 0, 0, 1, 0, 1})
	bad[10] ^= 0xFF
	if _, _, ok := p.Handle(TypeIPv4, bad); ok {
		t.Fatal("a bad header checksum must be dropped")
	}
	// A fragment.
	frag := buildIPv4(host, apple, ProtoICMP, []byte{ICMPEcho, 0, 0, 0, 0, 1, 0, 1})
	frag[6], frag[7] = 0x20, 0x00
	binary.BigEndian.PutUint16(frag[10:12], 0)
	binary.BigEndian.PutUint16(frag[10:12], checksum(frag[:20]))
	if _, _, ok := p.Handle(TypeIPv4, frag); ok {
		t.Fatal("a fragment must be dropped")
	}
	// A short packet and an unknown frame type.
	if _, _, ok := p.Handle(TypeIPv4, []byte{0x45, 0}); ok {
		t.Fatal("a short packet must be dropped")
	}
	if _, _, ok := p.Handle(0x55, nil); ok {
		t.Fatal("an unknown frame type must be dropped")
	}
	// A credit frame is silently ignored.
	if _, _, ok := p.Handle(TypeCredit, nil); ok {
		t.Fatal("a credit frame carries no datagram")
	}
	// Bad counts malformed datagrams (bad checksum, short); Dropped counts
	// well-formed ones we cannot deliver (a fragment, an unknown type).
	if s := p.Stats(); s.Bad != 2 || s.Dropped != 2 {
		t.Fatalf("counters: %+v", s)
	}
}

func TestPcapCapture(t *testing.T) {
	var buf bytes.Buffer
	p := New(Config{IP: apple, Peer: host, MTU: 576, Pcap: &buf})
	icmp := make([]byte, 8)
	icmp[0] = ICMPEcho
	binary.BigEndian.PutUint16(icmp[2:4], checksum(icmp))
	if _, _, ok := p.Handle(TypeIPv4, buildIPv4(host, apple, ProtoICMP, icmp)); !ok {
		t.Fatal("no reply")
	}
	b := buf.Bytes()
	if len(b) < 24+16+28+16+28 {
		t.Fatalf("the pcap is short: %d bytes", len(b))
	}
	if b[0] != 0xd4 || b[1] != 0xc3 || b[2] != 0xb2 || b[3] != 0xa1 {
		t.Fatalf("the pcap magic is %x", b[0:4])
	}
	if got := binary.LittleEndian.Uint32(b[20:24]); got != 101 {
		t.Fatalf("linktype %d, want 101 (raw IP)", got)
	}
}

func TestServeOverPipe(t *testing.T) {
	client, server := net.Pipe()
	defer client.Close()
	p := New(Config{IP: apple, Peer: host, MTU: 576})
	go func() { _ = Serve(server, p) }()

	icmp := make([]byte, 8)
	icmp[0] = ICMPEcho
	binary.BigEndian.PutUint16(icmp[4:6], 0x1234)
	binary.BigEndian.PutUint16(icmp[2:4], checksum(icmp))
	req := Encode(TypeIPv4, buildIPv4(host, apple, ProtoICMP, icmp))
	if _, err := client.Write(req); err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, 128)
	n, err := client.Read(buf)
	if err != nil {
		t.Fatal(err)
	}
	var d Decoder
	var got []byte
	for _, b := range buf[:n] {
		_, out, derr := d.Feed(b)
		if derr != nil {
			t.Fatal(derr)
		}
		if out != nil {
			got = out
		}
	}
	if len(got) < 28 || got[20] != ICMPEchoReply {
		t.Fatalf("the pipe reply is wrong: %x", got)
	}
}

func tcpPacket(src, dst net.IP, sport, dport uint16, seq, ack uint32, flags byte, win uint16, payload []byte) []byte {
	total := 40 + len(payload)
	p := make([]byte, total)
	p[0] = 0x45
	binary.BigEndian.PutUint16(p[2:4], uint16(total))
	p[4], p[5] = 0, 1
	p[8] = 64
	p[9] = 6
	copy(p[12:16], src.To4())
	copy(p[16:20], dst.To4())
	binary.BigEndian.PutUint16(p[20:22], sport)
	binary.BigEndian.PutUint16(p[22:24], dport)
	binary.BigEndian.PutUint32(p[24:28], seq)
	binary.BigEndian.PutUint32(p[28:32], ack)
	p[32] = 0x50
	p[33] = flags
	binary.BigEndian.PutUint16(p[34:36], win)
	copy(p[40:], payload)
	// A real packet carries a valid header checksum; the VJHC decompressor
	// rebuilds it, so a mismatch here would only show up as a header diff.
	binary.BigEndian.PutUint16(p[10:12], checksum(p[:20]))
	return p
}

func buildQuery(t *testing.T, name string, id uint16) []byte {
	t.Helper()
	out := make([]byte, 12)
	binary.BigEndian.PutUint16(out[0:2], id)
	out[2] = 0x01
	binary.BigEndian.PutUint16(out[4:6], 1)
	for _, label := range bytes.Split([]byte(name), []byte(".")) {
		out = append(out, byte(len(label)))
		out = append(out, label...)
	}
	out = append(out, 0, 0, 1, 0, 1)
	return out
}
