package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"

	"apple2-lab/internal/a2mon"
)

// coexist keeps an open TCP connection and an open streamed WRITE across
// alternating commands on a single serial owner. The scratch write is
// restored with ordinary POKE and independently read back.
func coexist(c *a2mon.Client, h *a2mon.Hello) (failure error) {
	if h.Load != 0x8100 || !h.HighSpeed || !h.NativeTCP || !h.LargeIPv4 {
		return fmt.Errorf("expected combined HELLO at $8100, got %+v", h)
	}
	want, err := c.Peek(scratchBase, 33, false)
	if err != nil {
		return err
	}
	defer func() {
		failure = errors.Join(failure, c.Poke(scratchBase, want, false))
		got, err := c.Peek(scratchBase, len(want), false)
		if !bytes.Equal(got, want) {
			err = errors.Join(err, errors.New("coexist scratch readback differs"))
		}
		failure = errors.Join(failure, err)
	}()

	p, result, err := c.IPv4(coexistTCP(44, 0, 2, nil))
	if err != nil || result != a2mon.IPReply {
		return fmt.Errorf("native SYN during coexist: %s (%v)", result, err)
	}
	if len(p) < 40 || p[33] != 0x12 || coexistSum(p) != 0 {
		return fmt.Errorf("wrong SYN-ACK %x", p)
	}
	ack := binary.BigEndian.Uint32(p[24:]) + 1
	begin := []byte{a2mon.HSWBegin, 0, scratchBase >> 8, 33, 0}
	if _, err := c.Do(a2mon.CmdHS, begin); err != nil {
		return err
	}
	ip := coexistICMP(576)
	turns := 0
	var data = bytes.Repeat([]byte{0x7d, 0x7e, 0xa5}, 11)
	p, result, err = c.IPv4Datagram(ip, func() error {
		turns++
		if turns == 1 {
			// This 33-byte WRITE uses an escaped $7E header checksum.
			frame := append(a2mon.EncodeData(0xf1, 0, data), 0x7e)
			if _, err := c.RawWrite(frame); err != nil {
				return err
			}
			acks, err := c.Do(a2mon.CmdHS, []byte{a2mon.HSWAck})
			if err != nil || len(acks) < 3 || acks[0] != 1 {
				return fmt.Errorf("coexist WACK %x: %v", acks, err)
			}
		}
		_, err := c.TCPStats()
		return err
	})
	if err != nil || result != a2mon.IPReply || turns < 3 || len(p) != len(ip) ||
		p[20] != 0 || !bytes.Equal(p[24:], ip[24:]) || checksum(p[:20]) != 0 || checksum(p[20:]) != 0 {
		return fmt.Errorf("interleaved 576-byte ICMP reply failed, %s (%v)", result, err)
	}
	if _, err := c.Do(a2mon.CmdHS, []byte{a2mon.HSWEnd}); err != nil {
		return err
	}
	got, err := c.ReadStream(scratchBase, len(data), false)
	if err != nil || !bytes.Equal(got, data) {
		return fmt.Errorf("interleaved streamed write did not verify: %v", err)
	}
	p, result, err = c.IPv4(coexistTCP(45, ack, 0x10, []byte("GET / HTTP/1.0\r\n\r\n")))
	if err != nil || result != a2mon.IPReply || len(p) <= 40 || coexistSum(p) != 0 ||
		!bytes.HasPrefix(p[40:], []byte("HTTP/1.0 200 OK")) ||
		!bytes.Contains(p[40:], []byte(fmt.Sprintf("SSC baud: %d", wireRate))) {
		return fmt.Errorf("TCP state lost across streamed WRITE: %s (%v)", result, err)
	}
	stats, err := c.TCPStats()
	if err != nil || stats.DatagramPhase != 0 || stats.Slots[0] != 3 {
		return fmt.Errorf("coexist ownership after HTTP: %+v (%v)", stats, err)
	}
	return nil
}

func coexistIP(protocol byte, length int) []byte {
	p := make([]byte, length)
	p[0], p[6], p[8], p[9] = 0x45, 0x40, 64, protocol
	binary.BigEndian.PutUint16(p[2:4], uint16(length))
	copy(p[12:20], []byte{10, 77, 0, 1, 10, 77, 0, 2})
	binary.BigEndian.PutUint16(p[10:12], checksum(p[:20]))
	return p
}

func coexistTCP(seq, ack uint32, flags byte, data []byte) []byte {
	p := coexistIP(6, 40+len(data))
	binary.BigEndian.PutUint16(p[20:22], 38111)
	binary.BigEndian.PutUint16(p[22:24], 80)
	binary.BigEndian.PutUint32(p[24:28], seq)
	binary.BigEndian.PutUint32(p[28:32], ack)
	p[32], p[33], p[34] = 0x50, flags, 8
	copy(p[40:], data)
	binary.BigEndian.PutUint16(p[36:38], coexistSum(p))
	return p
}

func coexistICMP(length int) []byte {
	p := coexistIP(1, length)
	p[20] = 8
	for i := range p[24:] {
		p[24+i] = byte(37*i + 1)
	}
	binary.BigEndian.PutUint16(p[22:24], checksum(p[20:]))
	return p
}

func coexistSum(p []byte) uint16 {
	s := append(bytes.Clone(p[12:20]), 0, 6)
	s = binary.BigEndian.AppendUint16(s, uint16(len(p)-20))
	return checksum(append(s, p[20:]...))
}

func checksum(p []byte) uint16 {
	var sum uint32
	for len(p) > 1 {
		sum += uint32(binary.BigEndian.Uint16(p))
		p = p[2:]
	}
	if len(p) > 0 {
		sum += uint32(p[0]) << 8
	}
	for sum > 65535 {
		sum = sum&65535 + sum>>16
	}
	return ^uint16(sum)
}

func checkWriteState(c *a2mon.Client, addr uint16, want byte) error {
	p, err := c.Peek(addr, 1, false)
	if err != nil {
		return err
	}
	if len(p) != 1 || p[0] != want {
		return fmt.Errorf("streamed WRITE state at $%04X is %x, expected %02x", addr, p, want)
	}
	return nil
}

func seedWriteState(c *a2mon.Client, addr uint16) (failure error) {
	const scratch = 0x5fe0
	routine := []byte{0xa9, 1, 0x8d, byte(addr), byte(addr >> 8), 0x60}
	old, err := c.Peek(scratch, len(routine), false)
	if err != nil {
		return err
	}
	defer func() {
		failure = errors.Join(failure, c.Poke(scratch, old, false))
		p, err := c.Peek(scratch, len(old), false)
		if !bytes.Equal(p, old) {
			err = errors.Join(err, errors.New("test routine scratch was not restored"))
		}
		failure = errors.Join(failure, err)
	}()
	if err := c.Poke(scratch, routine, false); err != nil {
		return err
	}
	p, err := c.Peek(scratch, len(routine), false)
	if err != nil || !bytes.Equal(p, routine) {
		return errors.Join(err, errors.New("test routine did not verify"))
	}
	if _, err := c.Call(scratch, a2mon.Regs{}); err != nil {
		return err
	}
	return checkWriteState(c, addr, 1)
}
