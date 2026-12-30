package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"io"

	"apple2-lab/internal/a2mon"
)

const (
	tcpFIN = 1
	tcpSYN = 2
	tcpRST = 4
	tcpACK = 16
)

func tcpSum(p []byte) uint16 {
	pseudo := append(bytes.Clone(p[12:20]), 0, 6, 0, byte(len(p)-20))
	return internetSum(append(pseudo, p[20:]...))
}

func tcpPacket(local, remote uint16, seq, ack uint32, flags byte, window uint16, payload string) []byte {
	p := testEcho(0, 12+len(payload))
	clear(p[20:])
	p[9] = 6
	binary.BigEndian.PutUint16(p[20:], local)
	binary.BigEndian.PutUint16(p[22:], remote)
	binary.BigEndian.PutUint32(p[24:], seq)
	binary.BigEndian.PutUint32(p[28:], ack)
	p[32], p[33] = 0x50, flags
	binary.BigEndian.PutUint16(p[34:], window)
	copy(p[40:], payload)
	binary.BigEndian.PutUint16(p[36:], tcpSum(p))
	setSum(p[:20], 10)
	return p
}

func checkTCP(p []byte, local, remote uint16) error {
	if len(p) < 40 || p[9] != 6 || !bytes.Equal(p[12:16], appleIP.AsSlice()) ||
		!bytes.Equal(p[16:20], hostIP.AsSlice()) || binary.BigEndian.Uint16(p[20:]) != local ||
		binary.BigEndian.Uint16(p[22:]) != remote || internetSum(p[:20]) != 0 || tcpSum(p) != 0 {
		return fmt.Errorf("invalid native TCP response %x", p)
	}
	return nil
}

func nativeTCPTest(c *a2mon.Client) error {
	const local, remote = 38241, 80
	const initial = uint32(0xfffffff8)
	send := func(seq, ack uint32, flags byte, window uint16, payload string, want a2mon.IPDisposition) ([]byte, error) {
		p, d, err := c.IPv4(tcpPacket(local, remote, seq, ack, flags, window, payload))
		if err != nil {
			return nil, err
		}
		if d != want {
			return nil, fmt.Errorf("received %s, expected %s", d, want)
		}
		if d == a2mon.IPReply {
			err = checkTCP(p, remote, local)
		}
		return p, err
	}
	p, err := send(initial, 0, tcpSYN, 4096, "", a2mon.IPReply)
	if err != nil {
		return err
	}
	if p[33] != tcpSYN|tcpACK || binary.BigEndian.Uint32(p[28:]) != initial+1 {
		return fmt.Errorf("incorrect SYN-ACK %x", p)
	}
	seq := initial + 1
	ack := binary.BigEndian.Uint32(p[24:]) + 1
	replay, err := c.TCPPoll(10)
	if err != nil || !bytes.Equal(replay, p) {
		return fmt.Errorf("native SYN-ACK timeout did not replay exact bytes: %x %w", replay, err)
	}
	if _, err := send(seq, ack, tcpACK, 0, "", a2mon.IPQuiet); err != nil {
		return err
	}
	bad := tcpPacket(local, remote, seq, ack, tcpACK, 0, "")
	bad[36] ^= 1
	if _, d, err := c.IPv4(bad); err != nil || d != a2mon.IPBodyChecksum {
		return fmt.Errorf("accepted bad TCP checksum: %s %w", d, err)
	}
	if _, err := send(seq+1, ack, tcpRST, 0, "", a2mon.IPQuiet); err != nil {
		return err
	}
	if p, err := send(seq+9, ack, tcpACK, 0, "junk", a2mon.IPReply); err != nil || binary.BigEndian.Uint32(p[28:]) != seq {
		return fmt.Errorf("out-of-order segment advanced ACK: %x %w", p, err)
	}
	for _, part := range []string{"GE", "T / HTTP/1.0\r\n", "\r\n"} {
		previous := seq
		p, err := send(previous, ack, tcpACK, 0, part, a2mon.IPReply)
		if err != nil {
			return err
		}
		seq += uint32(len(part))
		if p[33] != tcpACK || len(p) != 40 || binary.BigEndian.Uint32(p[28:]) != seq {
			return fmt.Errorf("zero-window data ACK did not reflect receive sequence %x", p)
		}
		if part == "GE" {
			repeated, err := send(previous, ack, tcpACK, 0, part, a2mon.IPReply)
			if err != nil || !bytes.Equal(p, repeated) {
				return fmt.Errorf("duplicate request bytes changed the ACK: %x %w", repeated, err)
			}
		}
	}
	p, err = send(seq, ack, tcpACK, 4096, "", a2mon.IPReply)
	if err != nil {
		return err
	}
	if p[33]&tcpFIN == 0 || !bytes.HasPrefix(p[40:], []byte("HTTP/1.0 200 OK\r\n")) ||
		!bytes.Contains(p[40:], []byte("Apple IIe NMOS 6502")) {
		return fmt.Errorf("bad native HTTP %q", p[40:])
	}
	replay, err = c.TCPPoll(10)
	if err != nil || !bytes.Equal(replay, p) {
		return fmt.Errorf("native HTTP timeout did not replay exact bytes: %x %w", replay, err)
	}
	ack += uint32(len(p)-40) + 1
	if p, err := send(seq, ack, tcpACK|tcpFIN, 4096, "", a2mon.IPReply); err != nil || p[33] != tcpACK || binary.BigEndian.Uint32(p[28:]) != seq+1 {
		return fmt.Errorf("wrong native FIN ACK: %x %w", p, err)
	}
	if _, err := c.TCPPoll(20); err != nil {
		return err
	}
	stats, err := c.TCPStats()
	if err != nil || stats.State != 0 || stats.Retransmits != 2 {
		return fmt.Errorf("wrong passive final state %+v: %w", stats, err)
	}
	p, err = c.TCPConnect(49201, 8021)
	if err != nil {
		return err
	}
	if err := checkTCP(p, 49201, 8021); err != nil || p[33] != tcpSYN {
		return fmt.Errorf("invalid active SYN: %w", err)
	}
	ack = binary.BigEndian.Uint32(p[24:]) + 1
	p, d, err := c.IPv4(tcpPacket(8021, 49201, 601, ack, tcpSYN|tcpACK, 200, ""))
	if err != nil || d != a2mon.IPReply {
		return fmt.Errorf("active SYN-ACK rejected: %s %w", d, err)
	}
	if err := checkTCP(p, 49201, 8021); err != nil || p[33] != tcpACK || binary.BigEndian.Uint32(p[28:]) != 602 {
		return fmt.Errorf("invalid active confirmation: %w", err)
	}
	if _, d, err := c.IPv4(tcpPacket(8021, 49201, 602, ack, tcpRST, 200, "")); err != nil || d != a2mon.IPQuiet {
		return fmt.Errorf("active reset result: %s %w", d, err)
	}
	stats, err = c.TCPStats()
	if err != nil || stats.State != 0 || stats.Resets != 1 {
		return fmt.Errorf("active reset did not release connection: %+v %w", stats, err)
	}
	return nil
}

func nativeDatagramTest(c *a2mon.Client, wire io.Writer) error {
	// A discarded start plus a foreign and a gapped continuation must not
	// alter the ownership or advance the staging pointer.
	request := testEcho(1, 548)
	flag := func(id byte, offset uint16) []byte {
		header := binary.LittleEndian.AppendUint16([]byte{id}, offset)
		return binary.LittleEndian.AppendUint16(header, uint16(len(request)))
	}
	first := append(flag(222, 0), request[:a2mon.DatagramChunk]...)
	if _, err := c.Do(a2mon.CmdDatagramPut, first); err != nil {
		return err
	}
	badHeader := a2mon.Encode(0, a2mon.CmdDatagramPut, append(flag(222, 193), 0x35))
	badHeader[5] ^= 1 // change the offset without recomputing the frame CRC
	if _, err := wire.Write(badHeader); err != nil {
		return err
	}
	for _, attempt := range [][]byte{
		append(flag(223, 192), 0xff),
		append(flag(222, 193), 0xff),
		append(flag(222, 575), 0xff, 0xff),
	} {
		if _, err := c.Do(a2mon.CmdDatagramPut, attempt); wantStatus(err, a2mon.StBadLen) != nil {
			return fmt.Errorf("invalid datagram continuation accepted: %w", err)
		}
	}
	status, err := c.TCPStats()
	if err != nil || status.DatagramPhase != 1 || status.DatagramOffset != a2mon.DatagramChunk {
		return fmt.Errorf("staging lost original ownership: %+v %w", status, err)
	}
	turns := 0
	for _, n := range []int{241, 255, 256, 257, 384, 511, 512, 575, 576} {
		for _, input := range [][]byte{testEcho(n, n-28), testUDP(n, n-28, true)} {
			reply, result, err := c.IPv4Datagram(input, func() error {
				turns++
				_, err := c.TCPStats()
				return err
			})
			if err != nil || result != a2mon.IPReply {
				return fmt.Errorf("%d-byte protocol %d disposition %s: %w", len(input), input[9], result, err)
			}
			if err := checkEcho(input, reply); err != nil {
				return fmt.Errorf("%d-byte protocol %d: %w", len(input), input[9], err)
			}
		}
	}
	request[len(request)-1] ^= 1
	if p, d, err := c.IPv4Datagram(request, nil); err != nil || d != a2mon.IPBodyChecksum || len(p) != 0 {
		return fmt.Errorf("corrupted staged datagram disposition %s, response %x: %w", d, p, err)
	}
	status, err = c.TCPStats()
	if err != nil || status.DatagramPhase != 0 || status.DatagramOffset != 0 || status.DatagramTotal != 0 || turns == 0 {
		return fmt.Errorf("staging not released: %+v, %d management turns: %w", status, turns, err)
	}
	return nil
}

func nativeTCPConcurrentTest(c *a2mon.Client) error {
	const base = 38000
	const seq = 901
	const get = "GET / HTTP/1.0\r\n\r\n"
	type flow struct {
		port  uint16
		ack   uint32
		reply []byte
	}
	pair := [2]flow{{port: base}, {port: base + 1}}
	for i := range pair {
		f := &pair[i]
		p, d, err := c.IPv4(tcpPacket(f.port, 80, seq, 0, tcpSYN, 1024, ""))
		if err != nil || d != a2mon.IPReply {
			return fmt.Errorf("parallel SYN %d, %s: %w", f.port, d, err)
		}
		if err := checkTCP(p, 80, f.port); err != nil || p[33] != tcpSYN|tcpACK {
			return fmt.Errorf("invalid parallel SYN-ACK: %x %w", p, err)
		}
		f.ack = binary.BigEndian.Uint32(p[24:]) + 1
	}
	if _, d, err := c.IPv4(tcpPacket(base+2, 80, seq, 0, tcpSYN, 1024, "")); err != nil || d != a2mon.IPBusy {
		return fmt.Errorf("third peer was not refused at capacity: %s %w", d, err)
	}
	for i := range pair {
		f := &pair[i]
		p, d, err := c.IPv4(tcpPacket(f.port, 80, seq+1, f.ack, tcpACK, 1024, get))
		if err != nil || d != a2mon.IPReply {
			return fmt.Errorf("parallel HTTP %d, %s: %w", f.port, d, err)
		}
		if err := checkTCP(p, 80, f.port); err != nil || p[33]&tcpFIN == 0 ||
			!bytes.HasPrefix(p[40:], []byte("HTTP/1.0 200 OK")) {
			return fmt.Errorf("invalid parallel HTTP reply %x: %w", p, err)
		}
		f.reply = p
	}
	seen := [2]bool{}
	for _, ticks := range []byte{10, 0} {
		p, err := c.TCPPoll(ticks)
		if err != nil {
			return err
		}
		switch {
		case bytes.Equal(p, pair[0].reply):
			seen[0] = true
		case bytes.Equal(p, pair[1].reply):
			seen[1] = true
		default:
			return fmt.Errorf("retry changed peer payload: %x", p)
		}
	}
	if !seen[0] || !seen[1] {
		return fmt.Errorf("timer failed to service both TCP slots: %v", seen)
	}
	for _, f := range pair {
		ack := f.ack + uint32(len(f.reply)-40) + 1
		p, d, err := c.IPv4(tcpPacket(f.port, 80, seq+1+uint32(len(get)), ack, tcpFIN|tcpACK, 1024, ""))
		if err != nil || d != a2mon.IPReply || p[33] != tcpACK {
			return fmt.Errorf("parallel connection close %d: %s %w", f.port, d, err)
		}
	}
	if _, err := c.TCPPoll(20); err != nil {
		return err
	}
	stats, err := c.TCPStats()
	if err != nil || stats.Slots != [2]byte{} {
		return fmt.Errorf("TCP slots not reclaimed: %+v %w", stats, err)
	}
	return nil
}
