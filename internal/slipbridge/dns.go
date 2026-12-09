package slipbridge

import (
	"encoding/binary"
	"net"
)

// readName decodes a (possibly compressed) DNS name at off. Pointers are
// followed with a hop budget and every offset is bounds-checked, matching the
// C decoder in os/maux/netd/dns_core.h.
func readName(msg []byte, off int) (string, int, bool) {
	name := ""
	next := -1
	hops := 0
	for {
		if off < 0 || off >= len(msg) {
			return "", 0, false
		}
		l := int(msg[off])
		if l&0xC0 == 0xC0 {
			if off+1 >= len(msg) {
				return "", 0, false
			}
			ptr := int(l&0x3F)<<8 | int(msg[off+1])
			if next < 0 {
				next = off + 2
			}
			hops++
			if hops > 16 || ptr >= len(msg) || ptr == off {
				return "", 0, false
			}
			off = ptr
			continue
		}
		if l&0xC0 != 0 {
			return "", 0, false
		}
		off++
		if l == 0 {
			break
		}
		if off+l > len(msg) {
			return "", 0, false
		}
		if len(name) > 0 {
			name += "."
		}
		name += string(msg[off : off+l])
		off += l
	}
	if next < 0 {
		next = off
	}
	return name, next, true
}

// Query is the parsed part of a DNS question we need to answer.
type Query struct {
	ID    uint16
	Name  string
	QName []byte // the question section, echoed verbatim
	Type  uint16
	Class uint16
}

// ParseQuery reads a standard single-question query. ok is false for anything
// else (a response, a malformed name, a non-1 question count).
func ParseQuery(msg []byte) (Query, bool) {
	var q Query
	if len(msg) < 12 {
		return q, false
	}
	q.ID = binary.BigEndian.Uint16(msg[0:2])
	if msg[2]&0x80 != 0 { // QR set: this is a response
		return q, false
	}
	if binary.BigEndian.Uint16(msg[4:6]) != 1 { // exactly one question
		return q, false
	}
	name, next, ok := readName(msg, 12)
	if !ok {
		return q, false
	}
	if next+4 > len(msg) {
		return q, false
	}
	q.Name = name
	q.QName = append([]byte(nil), msg[12:next+4]...)
	q.Type = binary.BigEndian.Uint16(msg[next : next+2])
	q.Class = binary.BigEndian.Uint16(msg[next+2 : next+4])
	return q, true
}

// BuildReply answers q with A records for addrs. rcode is the DNS rcode (0 ok,
// 3 NXDOMAIN). The question is echoed byte for byte and each answer's name is
// the 0xC00C compression pointer back to it, which the Apple's decoder follows.
func BuildReply(q Query, addrs []net.IP, rcode int) []byte {
	out := make([]byte, 12, 12+len(q.QName)+16*(len(addrs)+1))
	binary.BigEndian.PutUint16(out[0:2], q.ID)
	binary.BigEndian.PutUint16(out[2:4], 0x8180) // QR, RD, RA, rcode 0
	out[3] = byte(rcode & 0x0F)
	binary.BigEndian.PutUint16(out[4:6], 1) // QDCOUNT
	binary.BigEndian.PutUint16(out[6:8], uint16(len(addrs)))
	out = append(out, q.QName...)
	for _, ip := range addrs {
		v4 := ip.To4()
		if v4 == nil {
			continue
		}
		out = append(out, 0xC0, 0x0C) // pointer to offset 12
		out = append(out, 0, 1, 0, 1) // TYPE A, CLASS IN
		out = append(out, 0, 0, 0, 60) // TTL
		out = append(out, 0, 4)
		out = append(out, v4...)
	}
	return out
}
