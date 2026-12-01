package main

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"time"

	"apple2-lab/internal/a2mon"
)

func tcpStreamPeer(c *a2mon.Client, local uint16) func(uint16, uint32, uint32, byte, uint16, string, a2mon.IPDisposition) ([]byte, error) {
	return func(port uint16, seq, ack uint32, flags byte, window uint16, data string, want a2mon.IPDisposition) ([]byte, error) {
		packet, disposition, err := c.IPv4(tcpPacket(local, port, seq, ack, flags, window, data))
		if err != nil || disposition != want {
			return nil, fmt.Errorf("port %d: got %s, expected %s: %w", port, disposition, want, err)
		}
		if want == a2mon.IPReply {
			err = checkTCP(packet, port, local)
		}
		return packet, err
	}
}

func nativeTCPStreamTest(c *a2mon.Client) error {
	const sink, source, echo = 8000, 8001, 8002
	exchange := tcpStreamPeer(c, 39050)
	advance := func(packet []byte) uint32 {
		return binary.BigEndian.Uint32(packet[24:]) + uint32(len(packet)-40) + uint32(packet[33]&tcpFIN)
	}
	syn, err := exchange(source, 1, 0, tcpSYN, 4096, "", a2mon.IPReply)
	if err != nil {
		return err
	}
	ack := binary.BigEndian.Uint32(syn[24:]) + 1
	if _, err := exchange(source, 2, ack, tcpACK, 0, "", a2mon.IPQuiet); err != nil {
		return err
	}
	window := uint16(37)
	for received := 0; received < 8192; {
		packet, err := exchange(source, 2, ack, tcpACK, window, "", a2mon.IPReply)
		if err != nil {
			return err
		}
		n := min(int(window), 200, 8192-received)
		if len(packet) != 40+n || binary.BigEndian.Uint32(packet[24:]) != ack ||
			(packet[33]&tcpFIN != 0) != (received+n == 8192) {
			return fmt.Errorf("unexpected segment at offset %d, window %d: %x", received, window, packet)
		}
		for i, value := range packet[40:] {
			if value != byte(received+i) {
				return fmt.Errorf("source byte %d: %02x", received+i, value)
			}
		}
		if received == 0 {
			replay, err := c.TCPPoll(10)
			if err != nil || !bytes.Equal(packet, replay) {
				return fmt.Errorf("source replay mismatch: %w", err)
			}
		}
		ack = advance(packet)
		received += n
		window = 4096
	}
	if _, err := exchange(source, 2, ack, tcpFIN|tcpACK, 4096, "", a2mon.IPReply); err != nil {
		return err
	}
	if _, err := c.TCPPoll(20); err != nil {
		return err
	}
	syn, err = exchange(echo, 9, 0, tcpSYN, 4096, "", a2mon.IPReply)
	if err != nil {
		return err
	}
	ack = binary.BigEndian.Uint32(syn[24:]) + 1
	data := "\x00\x7d\x7e\xff"
	zero, err := exchange(echo, 10, ack, tcpACK, 0, data, a2mon.IPReply)
	if err != nil || len(zero) != 40 || binary.BigEndian.Uint32(zero[28:]) != 14 {
		return fmt.Errorf("echo failed to retain received bytes while blocked: %w", err)
	}
	blocked, err := exchange(echo, 14, ack, tcpACK, 0, "extra", a2mon.IPReply)
	if err != nil || !bytes.Equal(zero, blocked) {
		return fmt.Errorf("echo accepted more than its one-slot capacity: %w", err)
	}
	reopened, err := exchange(echo, 14, ack, tcpACK, 4, "", a2mon.IPReply)
	if err != nil || string(reopened[40:]) != data {
		return fmt.Errorf("echo lost bytes when the window reopened: %w", err)
	}
	if _, err := exchange(echo, 14, advance(reopened), tcpRST, 0, "", a2mon.IPQuiet); err != nil {
		return err
	}
	stats, err := c.TCPStats()
	if err != nil || stats.Slots != [2]byte{} || stats.Retransmits != 1 || stats.Resets != 1 {
		return fmt.Errorf("stream resources not reclaimed: %+v: %w", stats, err)
	}
	syn, err = exchange(sink, 21, 0, tcpSYN, 4096, "", a2mon.IPReply)
	if err != nil {
		return err
	}
	for _, ticks := range []byte{10, 20, 40, 80} {
		replay, err := c.TCPPoll(ticks)
		if err != nil || !bytes.Equal(replay, syn) {
			return fmt.Errorf("half-open retransmission changed at %d ticks: %w", ticks, err)
		}
	}
	if replay, err := c.TCPPoll(80); err != nil || len(replay) != 0 {
		return fmt.Errorf("half-open connection exceeded its retry budget: %w", err)
	}
	stats, err = c.TCPStats()
	if err != nil || stats.Slots != [2]byte{} || stats.Retransmits != 5 {
		return fmt.Errorf("retry exhaustion failed to release slot: %+v: %w", stats, err)
	}
	return nil
}

func nativeTCPWindowBench(c *a2mon.Client) error {
	const source, size = 8001, 8192
	exchange := tcpStreamPeer(c, 39051)
	for _, window := range []uint16{37, 200, 4096} {
		syn, err := exchange(source, 1, 0, tcpSYN, window, "", a2mon.IPReply)
		if err != nil {
			return err
		}
		ack := binary.BigEndian.Uint32(syn[24:]) + 1
		start := time.Now()
		segments := 0
		for received := 0; received < size; {
			packet, err := exchange(source, 2, ack, tcpACK, window, "", a2mon.IPReply)
			if err != nil {
				return err
			}
			count := min(int(window), 200, size-received)
			if len(packet) != 40+count || binary.BigEndian.Uint32(packet[24:]) != ack {
				return fmt.Errorf("window %d: invalid segment at offset %d", window, received)
			}
			for i, value := range packet[40:] {
				if value != byte(received+i) {
					return fmt.Errorf("window %d: source byte %d was %02x", window, received+i, value)
				}
			}
			ack += uint32(count) + uint32(packet[33]&tcpFIN)
			received += count
			segments++
		}
		duration := time.Since(start)
		if _, err := exchange(source, 2, ack, tcpFIN|tcpACK, window, "", a2mon.IPReply); err != nil {
			return err
		}
		if _, err := c.TCPPoll(20); err != nil {
			return err
		}
		fmt.Printf("Peer window %d bytes: %d payload segments, %s, %.1f B/s\n",
			window, segments, duration.Round(time.Millisecond), size/duration.Seconds())
	}
	return nil
}
