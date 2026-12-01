package a2mon

import (
	"encoding/binary"
	"fmt"
	"net/netip"

	"apple2-lab/internal/serialtrace"
)

const (
	CmdTCPPoll  = 0x18
	CmdTCPStats = 0x19
)

func validIPReply(packet []byte) bool {
	return len(packet) >= 28 && len(packet) <= IPv4MTU && binary.BigEndian.Uint16(packet[2:4]) == uint16(len(packet))
}

func (c *Client) TCPPoll(elapsed byte) ([]byte, error) { return c.tcpPoll([]byte{elapsed}) }

func (c *Client) TCPConnect(local, remote uint16) ([]byte, error) {
	if local == 0 || remote == 0 {
		return nil, fmt.Errorf("TCP ports must be nonzero")
	}
	req := binary.BigEndian.AppendUint16([]byte{1}, local)
	return c.tcpPoll(binary.BigEndian.AppendUint16(req, remote))
}

func (c *Client) tcpPoll(req []byte) ([]byte, error) {
	p, err := c.Do(CmdTCPPoll, req)
	if err != nil {
		return nil, err
	}
	if len(p) == 1 && IPDisposition(p[0]) == IPQuiet {
		return nil, nil
	}
	if len(p) < 41 || IPDisposition(p[0]) != IPReply || !validIPReply(p[1:]) || p[10] != 6 {
		return nil, fmt.Errorf("invalid native TCP poll response (%d bytes, disposition %x)", len(p), p[:min(1, len(p))])
	}
	c.trace.Emit(serialtrace.Event{Kind: "network", Operation: "Native TCP output", Result: "reply", N: len(p) - 1,
		Address: netip.AddrFrom4([4]byte(p[17:21])).String()})
	return p[1:], nil
}

type TCPStats struct {
	State          byte    `json:"state"`
	Local          uint16  `json:"local_port"`
	Remote         uint16  `json:"remote_port"`
	Window         uint16  `json:"peer_window"`
	Buffered       byte    `json:"buffered_payload"`
	Retransmits    byte    `json:"retransmissions"`
	Resets         byte    `json:"resets"`
	TX             byte    `json:"tx_segments"`
	RX             byte    `json:"rx_segments"`
	DatagramPhase  byte    `json:"datagram_phase"`
	DatagramOffset uint16  `json:"datagram_offset"`
	DatagramTotal  uint16  `json:"datagram_total"`
	Slots          [2]byte `json:"connection_states"`
}

func (c *Client) TCPStats() (TCPStats, error) {
	p, err := c.Do(CmdTCPStats, nil)
	if err != nil {
		return TCPStats{}, err
	}
	if len(p) != 19 {
		return TCPStats{}, fmt.Errorf("invalid native TCP counters (%d bytes)", len(p))
	}
	u16 := binary.BigEndian.Uint16
	s := TCPStats{State: p[0], Local: u16(p[1:]), Remote: u16(p[3:]), Window: u16(p[5:]),
		Buffered: p[7], Retransmits: p[8], Resets: p[9], TX: p[10], RX: p[11],
		DatagramPhase: p[12], DatagramOffset: binary.LittleEndian.Uint16(p[13:]), DatagramTotal: binary.LittleEndian.Uint16(p[15:]),
		Slots: [2]byte(p[17:19])}
	c.trace.Emit(serialtrace.Event{Kind: "target_counters", Operation: "TCP counters", Counters: map[string]uint64{
		"tcp_state": uint64(s.State), "tcp_local_port": uint64(s.Local), "tcp_remote_port": uint64(s.Remote),
		"tcp_peer_window": uint64(s.Window), "tcp_buffered_bytes": uint64(s.Buffered),
		"tcp_retransmissions": uint64(s.Retransmits), "tcp_resets": uint64(s.Resets),
		"tcp_tx_segments": uint64(s.TX), "tcp_rx_segments": uint64(s.RX),
		"ip_datagram_phase": uint64(s.DatagramPhase), "ip_datagram_offset": uint64(s.DatagramOffset),
		"ip_datagram_total": uint64(s.DatagramTotal),
		"tcp_slot_0_state":  uint64(s.Slots[0]), "tcp_slot_1_state": uint64(s.Slots[1]),
	}})
	return s, nil
}
