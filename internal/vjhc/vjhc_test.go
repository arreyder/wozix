package vjhc

import (
	"bytes"
	"encoding/binary"
	"testing"
)

// conn builds standard IPv4/TCP packets for one direction of a connection.
type conn struct {
	src, dst     [4]byte
	sport, dport uint16
	seq, ack     uint32
	id           uint16
	win          uint16
}

func (c *conn) packet(flags byte, data []byte) []byte {
	p := make([]byte, 40+len(data))
	p[0], p[8], p[9] = 0x45, 64, 6
	binary.BigEndian.PutUint16(p[2:], uint16(len(p)))
	binary.BigEndian.PutUint16(p[4:], c.id)
	c.id++
	copy(p[12:], c.src[:])
	copy(p[16:], c.dst[:])
	binary.BigEndian.PutUint16(p[10:], IPChecksum(p[:20]))
	t := p[20:]
	binary.BigEndian.PutUint16(t[0:], c.sport)
	binary.BigEndian.PutUint16(t[2:], c.dport)
	binary.BigEndian.PutUint32(t[4:], c.seq)
	binary.BigEndian.PutUint32(t[8:], c.ack)
	t[12], t[13] = 5<<4, flags
	binary.BigEndian.PutUint16(t[14:], c.win)
	binary.BigEndian.PutUint16(t[16:], uint16(c.seq*7+c.ack)) // stand-in checksum, carried verbatim
	copy(t[20:], data)
	c.seq += uint32(len(data))
	return p
}

type stats struct{ packets, ipBytes, linkBytes, headerBytes int }

// run sends a trace through compressor and decompressor, checking every
// packet round-trips exactly, and returns header bytes on the link.
func run(t *testing.T, trace [][]byte, drop map[int]bool) stats {
	t.Helper()
	var c Compressor
	var d Decompressor
	var s stats
	for i, p := range trace {
		typ, b := c.Compress(p)
		s.packets++
		s.ipBytes += len(p)
		s.linkBytes += len(b) + 1 // + the link's type indication
		data := len(p) - 40
		if typ == TypeIP {
			data = len(p) - 40
		}
		s.headerBytes += len(b) + 1 - data
		if drop[i] {
			d.LinkError()
			continue
		}
		got, err := d.Decompress(typ, b)
		if err == ErrToss {
			continue
		}
		if err != nil {
			t.Fatalf("packet %d: %v", i, err)
		}
		if !bytes.Equal(got, p) {
			t.Fatalf("packet %d (type %02X) differs:\n got % X\nwant % X", i, typ, got, p)
		}
	}
	return s
}

// telnet: one keystroke per packet with PSH, echoed, then a pure ACK.
func telnetTrace(n int) [][]byte {
	cl := &conn{src: [4]byte{10, 77, 0, 2}, dst: [4]byte{10, 77, 0, 1}, sport: 1025, dport: 23, seq: 1000, ack: 5000, win: 4096, id: 100}
	sv := &conn{src: cl.dst, dst: cl.src, sport: 23, dport: 1025, seq: 5000, ack: 1000, win: 8192, id: 900}
	var tr [][]byte
	for i := 0; i < n; i++ {
		tr = append(tr, cl.packet(0x18, []byte{byte('a' + i%26)}))
		sv.ack = cl.seq
		tr = append(tr, sv.packet(0x18, []byte{byte('a' + i%26)}))
		cl.ack = sv.seq
		tr = append(tr, cl.packet(0x10, nil))
	}
	return tr
}

// bulk: 240-byte segments (the native stack's MTU budget) and an ACK
// for every second segment.
func bulkTrace(n int) [][]byte {
	sv := &conn{src: [4]byte{10, 77, 0, 1}, dst: [4]byte{10, 77, 0, 2}, sport: 80, dport: 1026, seq: 1, ack: 1, win: 8192, id: 1}
	cl := &conn{src: sv.dst, dst: sv.src, sport: 1026, dport: 80, seq: 1, ack: 1, win: 1024, id: 1}
	var tr [][]byte
	seg := bytes.Repeat([]byte("x"), 200)
	for i := 0; i < n; i++ {
		tr = append(tr, sv.packet(0x10, seg))
		if i%2 == 1 {
			cl.ack = sv.seq
			tr = append(tr, cl.packet(0x10, nil))
		}
	}
	return tr
}

func TestTelnetRoundTripAndSize(t *testing.T) {
	s := run(t, telnetTrace(200), nil)
	perPkt := float64(s.headerBytes) / float64(s.packets)
	t.Logf("telnet: %d packets, %.2f header bytes per packet (40 uncompressed)", s.packets, perPkt)
	if perPkt > 6 {
		t.Fatalf("expected RFC 1144 compression, got %.2f bytes per header", perPkt)
	}
}

func TestBulkRoundTripAndSize(t *testing.T) {
	s := run(t, bulkTrace(300), nil)
	t.Logf("bulk: %d packets, %.2f header bytes per packet, link/IP bytes %.3f", s.packets,
		float64(s.headerBytes)/float64(s.packets), float64(s.linkBytes)/float64(s.ipBytes))
}

// A damaged frame: the decompressor tosses compressed packets until the
// sender's next uncompressed packet (TCP retransmits one after a loss).
// A2-667: a hostile peer can lie about IHL/THL in an uncompressed packet.
// Both lengths must be validated before the stored-header slice is taken
// (the old code panicked here); the decompressor must toss afterwards.
func TestLyingHeaderLengths(t *testing.T) {
	cl := &conn{src: [4]byte{10, 0, 0, 2}, dst: [4]byte{10, 0, 0, 1}, sport: 1, dport: 2, seq: 1, ack: 1, win: 100, id: 1}
	var d Decompressor

	bad := cl.packet(0x18, nil)
	bad[0] = 0x4F // version 4, IHL 15 (60 bytes) in a 40-byte packet
	bad[9] = 3   // slot byte: valid
	if _, err := d.Decompress(TypeUncompressedTCP, bad); err == nil {
		t.Fatal("lying IHL must be rejected, not stored")
	}
	if _, err := d.Decompress(TypeCompressedTCP, []byte{0x00, 0x12, 0x34}); err != ErrToss {
		t.Fatalf("after a bad uncompressed packet the decompressor must toss, got %v", err)
	}

	good := cl.packet(0x18, nil)
	good[12+20] = 0xF0 // TCP data offset 15 (60 bytes) in a 40-byte packet
	good[9] = 4
	d = Decompressor{}
	if _, err := d.Decompress(TypeUncompressedTCP, good); err == nil {
		t.Fatal("lying TCP data offset must be rejected, not stored")
	}
}

func TestResyncAfterLinkError(t *testing.T) {
	cl := &conn{src: [4]byte{10, 0, 0, 2}, dst: [4]byte{10, 0, 0, 1}, sport: 1, dport: 2, seq: 1, ack: 1, win: 100, id: 1}
	var c Compressor
	var d Decompressor
	p1 := cl.packet(0x18, []byte("one"))
	typ, b := c.Compress(p1)
	if _, err := d.Decompress(typ, b); err != nil || typ != TypeUncompressedTCP {
		t.Fatalf("first packet %02X %v", typ, err)
	}
	p2 := cl.packet(0x18, []byte("two"))
	c.Compress(p2) // lost on the link
	d.LinkError()
	p3 := cl.packet(0x18, []byte("three"))
	typ, b = c.Compress(p3)
	if _, err := d.Decompress(typ, b); err != ErrToss {
		t.Fatalf("after a link error compressed packets must be tossed, got %v", err)
	}
	// TCP retransmits p2 (same sequence number): the compressor sees no
	// change in seq relative to its state? It sees a negative delta and
	// sends uncompressed, which resynchronises.
	cl.seq -= uint32(len("two") + len("three"))
	r := cl.packet(0x18, []byte("two"))
	typ, b = c.Compress(r)
	if typ != TypeUncompressedTCP {
		t.Fatalf("retransmission should go uncompressed, got %02X", typ)
	}
	got, err := d.Decompress(typ, b)
	if err != nil || !bytes.Equal(got, r) {
		t.Fatalf("resync failed: %v", err)
	}
}
