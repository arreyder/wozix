package a2mon

import (
	"encoding/binary"
	"fmt"
	"net/netip"

	"apple2-lab/internal/serialtrace"
)

const (
	CmdIPv4     = 0x0f
	CmdNetStats = 0x10
	IPv4MTU     = 240
)

type IPDisposition byte

const (
	IPReply IPDisposition = iota
	IPLength
	IPHeader
	IPDestination
	IPHeaderChecksum
	IPProtocol
	IPKind
	IPBodyChecksum
	IPFragment
	IPQuiet
	IPBusy
)

func (s IPDisposition) String() string {
	names := [...]string{"reply", "length", "IPv4 header", "destination", "IPv4 checksum", "protocol", "transport type/port", "transport checksum", "fragment", "no packet", "TCP slots full"}
	if int(s) >= len(names) {
		return fmt.Sprintf("unknown disposition %d", s)
	}
	return names[s]
}

// IPv4 carries an opaque datagram. Any reply bytes come from the monitor.
// Oversized A2MON payloads are rejected by Do and never reach the wire.
func (c *Client) IPv4(packet []byte) ([]byte, IPDisposition, error) {
	data, err := c.Do(CmdIPv4, packet)
	if err != nil {
		return nil, 0, err
	}
	if len(data) == 0 {
		return nil, 0, fmt.Errorf("missing IPv4 disposition")
	}
	result := IPDisposition(data[0])
	tcp := len(packet) >= 20 && packet[9] == 6
	if result > IPBusy || (result == IPReply && (!validIPReply(data[1:]) || (!tcp && len(data)-1 != len(packet)))) || (result != IPReply && len(data) != 1) {
		return nil, result, fmt.Errorf("invalid IPv4 reply length %d or disposition %s", len(data)-1, result)
	}
	event := serialtrace.Event{Kind: "network", Mode: "a2mon", Operation: "Native IPv4", N: len(packet), Result: result.String()}
	if result == IPReply {
		event.Text = "Apple sent IPv4 reply"
		event.Total = len(data) - 1
	} else if result != IPQuiet {
		event.Text = "Apple rejected IPv4 packet"
	}
	c.trace.Emit(event)
	return data[1:], result, nil
}

type NetStats struct {
	Address          netip.Addr    `json:"address"`
	RXPackets        uint16        `json:"rx_packets"`
	TXPackets        uint16        `json:"tx_packets"`
	ICMPEchoes       uint16        `json:"icmp_echoes"`
	UDPEchoes        uint16        `json:"udp_echoes"`
	Drops            uint16        `json:"drops"`
	ChecksumFailures uint16        `json:"checksum_failures"`
	RXBytes          uint32        `json:"rx_bytes"`
	TXBytes          uint32        `json:"tx_bytes"`
	Last             IPDisposition `json:"last_disposition"`
}

func (c *Client) NetStats() (NetStats, error) {
	data, err := c.Do(CmdNetStats, nil)
	if err != nil {
		return NetStats{}, err
	}
	if len(data) != 25 {
		return NetStats{}, fmt.Errorf("unexpected IPv4 counter payload length %d", len(data))
	}
	u16, u32 := binary.LittleEndian.Uint16, binary.LittleEndian.Uint32
	s := NetStats{
		Address:   netip.AddrFrom4([4]byte(data[21:25])),
		RXPackets: u16(data), TXPackets: u16(data[2:]), ICMPEchoes: u16(data[4:]),
		Drops: u16(data[6:]), ChecksumFailures: u16(data[8:]),
		RXBytes: u32(data[10:]), TXBytes: u32(data[14:]), Last: IPDisposition(data[18]),
		UDPEchoes: u16(data[19:]),
	}
	c.trace.Emit(serialtrace.Event{Kind: "target_counters", Mode: "a2mon", Operation: "IPv4 counters", Address: s.Address.String(), Counters: map[string]uint64{
		"ip_rx_packets": uint64(s.RXPackets), "ip_tx_packets": uint64(s.TXPackets),
		"ip_icmp_requests": uint64(s.ICMPEchoes), "ip_icmp_replies": uint64(s.ICMPEchoes),
		"ip_udp_echoes": uint64(s.UDPEchoes),
		"ip_drops":      uint64(s.Drops), "ip_checksum_failures": uint64(s.ChecksumFailures),
		"ip_rx_bytes": uint64(s.RXBytes), "ip_tx_bytes": uint64(s.TXBytes),
		"ip_last_disposition": uint64(s.Last), "ip_monitor_queued_packets": 0,
	}})
	return s, nil
}
