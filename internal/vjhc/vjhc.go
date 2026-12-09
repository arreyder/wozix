// Package vjhc is a standalone prototype of Van Jacobson TCP/IP header
// compression (RFC 1144) for IPv4 over the serial link. It is independent
// of the native TCP stack: packets above the link stay standard IPv4/TCP;
// only the link carries compressed headers. docs/research/vj-header-compression.md.
//
// Packet types on the link (RFC 1144 section 3.2): TypeIP (unchanged),
// TypeUncompressedTCP (full header, IP protocol byte replaced by the slot
// number, refreshes the decompressor's state) and TypeCompressedTCP
// (change mask, optional slot, TCP checksum, deltas, then data).
package vjhc

import (
	"encoding/binary"
	"errors"
)

const (
	TypeIP              = 0x40
	TypeUncompressedTCP = 0x70
	TypeCompressedTCP   = 0x80

	maxSlots = 16 // RFC 1144 allows up to 256; 16 is the reference choice

	newC        = 0x40
	newI        = 0x20
	newS        = 0x08
	newA        = 0x04
	newW        = 0x02
	newU        = 0x01
	newP        = 0x10                      // change-mask bit carrying the TCP PSH flag
	tcpPSH      = 0x08                      // PSH in the TCP flags byte
	specialI    = newS | newW | newU        // echoed interactive traffic
	specialD    = newS | newA | newW | newU // unidirectional data
	specialMask = newS | newA | newW | newU
)

// ErrToss means the decompressor is discarding compressed packets until
// an uncompressed one resynchronises it (after a link error).
var ErrToss = errors.New("vjhc: tossing until resynchronised")

type slot struct {
	hdr   []byte // last IP+TCP header (no options beyond what it carried)
	valid bool
}

// Compressor holds per-connection state (one direction of the link).
type Compressor struct {
	slots    [maxSlots]slot
	lastSent int
	lru      []int
	SlotIDs  bool // always send the slot number (the C bit) -- RFC default compresses it away
}

// Decompressor holds the receiving side's state.
type Decompressor struct {
	slots [maxSlots]slot
	last  int
	toss  bool
}

func ihl(p []byte) int  { return int(p[0]&0x0F) * 4 }
func thl(t []byte) int  { return int(t[12]>>4) * 4 }
func be16(b []byte) int { return int(binary.BigEndian.Uint16(b)) }

func sameConn(a, b []byte) bool {
	ia, ib := ihl(a), ihl(b)
	return string(a[12:20]) == string(b[12:20]) && string(a[ia:ia+4]) == string(b[ib:ib+4])
}

// Compress returns the link packet type and bytes for one IPv4 packet.
func (c *Compressor) Compress(p []byte) (byte, []byte) {
	if len(p) < 40 || p[0]>>4 != 4 || p[9] != 6 {
		return TypeIP, p
	}
	ip := ihl(p)
	if ip < 20 || len(p) < ip+20 {
		return TypeIP, p
	}
	frag := binary.BigEndian.Uint16(p[6:8])
	tcp := p[ip:]
	th := thl(tcp)
	flags := tcp[13]
	// SYN/FIN/RST/!ACK and fragments go uncompressed (RFC 1144 3.2.3).
	if frag&0x3FFF != 0 || flags&0x07 != 0 || flags&0x10 == 0 || len(p) < ip+th {
		return TypeIP, p
	}
	hdrLen := ip + th
	s := -1
	for i := range c.slots {
		if c.slots[i].valid && sameConn(c.slots[i].hdr, p) {
			s = i
			break
		}
	}
	if s < 0 {
		s = c.victim()
		return c.uncompressed(s, p, hdrLen)
	}
	o := c.slots[s].hdr
	oip := ihl(o)
	otcp := o[oip:]
	// Anything unusual changed: send uncompressed (RFC 1144 3.2.3).
	if ip != oip || th != thl(otcp) || string(p[:2]) != string(o[:2]) || string(p[6:9]) != string(o[6:9]) ||
		string(p[20:ip]) != string(o[20:oip]) || string(tcp[20:th]) != string(otcp[20:th]) {
		return c.uncompressed(s, p, hdrLen)
	}
	var out []byte
	changes := byte(0)
	put := func(v uint32) {
		if v >= 1 && v <= 255 {
			out = append(out, byte(v))
		} else {
			out = append(out, 0, byte(v>>8), byte(v))
		}
	}
	if flags&0x20 != 0 { // URG
		changes |= newU
		out = append(out, tcp[18], tcp[19])
	} else if string(tcp[18:20]) != string(otcp[18:20]) {
		return c.uncompressed(s, p, hdrLen)
	}
	if dw := uint32(uint16(be16(tcp[14:]) - be16(otcp[14:]))); dw != 0 {
		if dw > 0xFFFF {
			return c.uncompressed(s, p, hdrLen)
		}
		changes |= newW
		put(dw)
	}
	da := binary.BigEndian.Uint32(tcp[8:]) - binary.BigEndian.Uint32(otcp[8:])
	if da != 0 {
		if da > 0xFFFF {
			return c.uncompressed(s, p, hdrLen)
		}
		changes |= newA
		put(da)
	}
	ds := binary.BigEndian.Uint32(tcp[4:]) - binary.BigEndian.Uint32(otcp[4:])
	if ds != 0 {
		if ds > 0xFFFF {
			return c.uncompressed(s, p, hdrLen)
		}
		changes |= newS
		put(ds)
	}
	olddata := be16(o[2:]) - (oip + thl(otcp))
	switch changes {
	case 0:
		// Nothing changed: a duplicate ACK or a retransmission; RFC sends
		// these uncompressed so the receiver resynchronises.
		if be16(p[2:]) != be16(o[2:]) && olddata == 0 {
			break // new data after a pure ACK
		}
		return c.uncompressed(s, p, hdrLen)
	case specialI, specialD:
		return c.uncompressed(s, p, hdrLen) // collides with a special encoding
	case newS | newA:
		if ds == da && int(ds) == olddata {
			changes, out = specialI, nil
		}
	case newS:
		if int(ds) == olddata {
			changes, out = specialD, nil
		}
	}
	if did := uint16(be16(p[4:]) - be16(o[4:])); did != 1 {
		changes |= newI
		put(uint32(did))
	}
	if flags&tcpPSH != 0 {
		changes |= newP
	}
	c.slots[s].hdr = append(c.slots[s].hdr[:0], p[:hdrLen]...)
	head := []byte{changes}
	if s != c.lastSent || c.SlotIDs {
		head[0] |= newC
		head = append(head, byte(s))
		c.lastSent = s
	}
	head = append(head, tcp[16], tcp[17]) // TCP checksum, always
	pkt := append(append(head, out...), p[hdrLen:]...)
	return TypeCompressedTCP, pkt
}

func (c *Compressor) victim() int {
	for i := range c.slots {
		if !c.slots[i].valid {
			return i
		}
	}
	v := (c.lastSent + 1) % maxSlots // simple round robin when full
	return v
}

func (c *Compressor) uncompressed(s int, p []byte, hdrLen int) (byte, []byte) {
	c.slots[s].hdr = append(c.slots[s].hdr[:0], p[:hdrLen]...)
	c.slots[s].valid = true
	c.lastSent = s
	out := append([]byte(nil), p...)
	out[9] = byte(s) // the protocol byte carries the slot number
	return TypeUncompressedTCP, out
}

// LinkError tells the decompressor a frame was lost or damaged: it
// discards compressed packets until an uncompressed one arrives.
func (d *Decompressor) LinkError() { d.toss = true }

// Decompress rebuilds the IPv4 packet.
func (d *Decompressor) Decompress(typ byte, b []byte) ([]byte, error) {
	switch typ {
	case TypeIP:
		return b, nil
	case TypeUncompressedTCP:
		if len(b) < 40 || int(b[9]) >= maxSlots {
			d.toss = true
			return nil, errors.New("vjhc: bad uncompressed packet")
		}
		s := int(b[9])
		p := append([]byte(nil), b...)
		p[9] = 6
		// A2-667: a hostile peer can lie about IHL/THL. Without this
		// check the slices below panic on short packets (and the C port
		// reads out of bounds on the same bytes).
		ip := ihl(p)
		if ip < 20 || len(p) < ip+14 {
			d.toss = true
			return nil, errors.New("vjhc: bad uncompressed header length")
		}
		th := thl(p[ip:])
		if th < 20 || len(p) < ip+th {
			d.toss = true
			return nil, errors.New("vjhc: bad uncompressed header length")
		}
		hl := ip + th
		d.slots[s] = slot{hdr: append([]byte(nil), p[:hl]...), valid: true}
		d.last, d.toss = s, false
		return p, nil
	case TypeCompressedTCP:
	default:
		d.toss = true
		return nil, errors.New("vjhc: unknown packet type")
	}
	if len(b) < 3 {
		d.toss = true
		return nil, errors.New("vjhc: short compressed packet")
	}
	ch := b[0]
	i := 1
	if ch&newC != 0 {
		if int(b[1]) >= maxSlots {
			d.toss = true
			return nil, errors.New("vjhc: bad slot")
		}
		d.last, d.toss = int(b[1]), false
		i = 2
	}
	if d.toss {
		return nil, ErrToss
	}
	st := &d.slots[d.last]
	if !st.valid {
		d.toss = true
		return nil, errors.New("vjhc: slot not initialised")
	}
	h := st.hdr
	ip := ihl(h)
	tcp := h[ip:]
	th := thl(tcp)
	if len(b) < i+2 {
		d.toss = true
		return nil, errors.New("vjhc: short")
	}
	tcp[16], tcp[17] = b[i], b[i+1]
	i += 2
	get := func() (uint32, error) {
		if i >= len(b) {
			return 0, errors.New("vjhc: short delta")
		}
		if b[i] != 0 {
			i++
			return uint32(b[i-1]), nil
		}
		if i+2 >= len(b) {
			return 0, errors.New("vjhc: short delta")
		}
		v := uint32(b[i+1])<<8 | uint32(b[i+2])
		i += 3
		return v, nil
	}
	add32 := func(f []byte, v uint32) { binary.BigEndian.PutUint32(f, binary.BigEndian.Uint32(f)+v) }
	olddata := uint32(be16(h[2:]) - (ip + th))
	if ch&newP != 0 {
		tcp[13] |= tcpPSH
	} else {
		tcp[13] &^= tcpPSH
	}
	var err error
	switch ch & specialMask {
	case specialI:
		add32(tcp[4:], olddata)
		add32(tcp[8:], olddata)
	case specialD:
		add32(tcp[4:], olddata)
	default:
		if ch&newU != 0 {
			if i+1 >= len(b) {
				return nil, errors.New("vjhc: short")
			}
			tcp[18], tcp[19] = b[i], b[i+1]
			i += 2
			tcp[13] |= 0x20
		} else {
			tcp[13] &^= 0x20
		}
		var v uint32
		if ch&newW != 0 {
			if v, err = get(); err != nil {
				d.toss = true
				return nil, err
			}
			binary.BigEndian.PutUint16(tcp[14:], uint16(be16(tcp[14:])+int(v)))
		}
		if ch&newA != 0 {
			if v, err = get(); err != nil {
				d.toss = true
				return nil, err
			}
			add32(tcp[8:], v)
		}
		if ch&newS != 0 {
			if v, err = get(); err != nil {
				d.toss = true
				return nil, err
			}
			add32(tcp[4:], v)
		}
	}
	id := uint16(1)
	if ch&newI != 0 {
		v, err := get()
		if err != nil {
			d.toss = true
			return nil, err
		}
		id = uint16(v)
	}
	binary.BigEndian.PutUint16(h[4:], uint16(be16(h[4:])+int(id)))
	data := b[i:]
	binary.BigEndian.PutUint16(h[2:], uint16(ip+th+len(data)))
	h[10], h[11] = 0, 0
	binary.BigEndian.PutUint16(h[10:], IPChecksum(h[:ip]))
	return append(append([]byte(nil), h...), data...), nil
}

// IPChecksum is the IPv4 header checksum.
func IPChecksum(h []byte) uint16 {
	var s uint32
	for i := 0; i+1 < len(h); i += 2 {
		s += uint32(h[i])<<8 | uint32(h[i+1])
	}
	for s>>16 != 0 {
		s = s&0xFFFF + s>>16
	}
	return ^uint16(s)
}
