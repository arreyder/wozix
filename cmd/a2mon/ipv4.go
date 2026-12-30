package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net/netip"
	"os"
	"slices"
	"time"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/serialtrace"
)

// Lab addresses are injected, never baked in: A2_APPLE_IP and A2_HOST_IP
// override the documentation-range defaults (RFC 5737, 192.0.2.0/24).
var (
	appleIP = envAddr("A2_APPLE_IP", "192.0.2.2")
	hostIP  = envAddr("A2_HOST_IP", "192.0.2.1")
)

func envAddr(name, def string) netip.Addr {
	if v := os.Getenv(name); v != "" {
		if a, err := netip.ParseAddr(v); err == nil {
			return a
		}
	}
	return netip.MustParseAddr(def)
}

// These routines generate and check test fixtures. The TUN bridge never uses
// either routine to construct, modify, or validate a target reply.
func internetSum(b []byte) uint16 {
	var sum uint32
	for len(b) >= 2 {
		sum += uint32(binary.BigEndian.Uint16(b))
		b = b[2:]
	}
	if len(b) != 0 {
		sum += uint32(b[0]) << 8
	}
	for sum>>16 != 0 {
		sum = (sum & 0xffff) + (sum >> 16)
	}
	return ^uint16(sum)
}

func setSum(b []byte, at int) {
	b[at], b[at+1] = 0, 0
	binary.BigEndian.PutUint16(b[at:], internetSum(b))
}

func testEcho(id, payload int) []byte {
	p := make([]byte, 28+payload)
	p[0], p[6], p[8], p[9], p[20] = 0x45, 0x40, 37, 1, 8
	binary.BigEndian.PutUint16(p[2:], uint16(len(p)))
	binary.BigEndian.PutUint16(p[4:], uint16(id+0x1253))
	binary.BigEndian.PutUint16(p[24:], 0x2e65)
	binary.BigEndian.PutUint16(p[26:], uint16(id))
	copy(p[12:16], hostIP.AsSlice())
	copy(p[16:20], appleIP.AsSlice())
	for j := range p[28:] {
		p[28+j] = byte(id*59 + j)
	}
	setSum(p[:20], 10)
	setSum(p[20:], 2)
	return p
}

func checkEcho(request, reply []byte) error {
	want := bytes.Clone(request)
	copy(want[12:16], request[16:20])
	copy(want[16:20], request[12:16])
	want[8] = 64
	setSum(want[:20], 10)
	if request[9] == 1 {
		want[20] = 0
		setSum(want[20:], 2)
	} else {
		copy(want[20:22], request[22:24])
		copy(want[22:24], request[20:22])
		setUDPChecksum(want)
	}
	if !bytes.Equal(reply, want) {
		return fmt.Errorf("IPv4 echo differs\n  got %x\n want %x", reply, want)
	}
	return nil
}

func setUDPChecksum(p []byte) {
	p[26], p[27] = 0, 0
	pseudo := append(bytes.Clone(p[12:20]), 0, 17)
	pseudo = binary.BigEndian.AppendUint16(pseudo, uint16(len(p)-20))
	sum := internetSum(append(pseudo, p[20:]...))
	if sum == 0 {
		sum = 0xffff
	}
	binary.BigEndian.PutUint16(p[26:28], sum)
}

func testUDP(id, payload int, checksum bool) []byte {
	p := testEcho(id, payload)
	p[9] = 17
	binary.BigEndian.PutUint16(p[20:], 0x6942)
	binary.BigEndian.PutUint16(p[22:], 7)
	binary.BigEndian.PutUint16(p[24:], uint16(len(p)-20))
	p[26], p[27] = 0, 0
	setSum(p[:20], 10)
	if checksum {
		setUDPChecksum(p)
	}
	return p
}

type rawCapture struct{ f *os.File }

func openRawCapture(path string) (*rawCapture, error) {
	c := &rawCapture{}
	if path == "" {
		return c, nil
	}
	f, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		return nil, err
	}
	// Classic pcap, microsecond timestamps, LINKTYPE_RAW (101).
	header := []uint32{0xa1b2c3d4, 0x00040002, 0, 0, 65535, 101}
	if err := binary.Write(f, binary.LittleEndian, header); err != nil {
		f.Close()
		return nil, err
	}
	c.f = f
	return c, nil
}

func (c *rawCapture) packet(p []byte) error {
	if c.f == nil || len(p) == 0 {
		return nil
	}
	now := time.Now()
	record := []uint32{uint32(now.Unix()), uint32(now.Nanosecond() / 1000), uint32(len(p)), uint32(len(p))}
	if err := binary.Write(c.f, binary.LittleEndian, record); err != nil {
		return err
	}
	_, err := c.f.Write(p)
	return err
}

func (c *rawCapture) close() error {
	if c.f != nil {
		return c.f.Close()
	}
	return nil
}

type ipTiming struct {
	Payload int     `json:"payload_bytes"`
	Packets int     `json:"packets"`
	P50MS   float64 `json:"p50_ms"`
	P95MS   float64 `json:"p95_ms"`
	P99MS   float64 `json:"p99_ms"`
	MaxMS   float64 `json:"max_ms"`
	Goodput float64 `json:"payload_bytes_per_second_per_direction"`
}

func timing(samples []time.Duration, payload int) ipTiming {
	slices.Sort(samples)
	var elapsed time.Duration
	for _, d := range samples {
		elapsed += d
	}
	q := func(percent int) float64 {
		return float64(samples[(len(samples)*percent+99)/100-1]) / float64(time.Millisecond)
	}
	return ipTiming{Payload: payload, Packets: len(samples), P50MS: q(50), P95MS: q(95), P99MS: q(99), MaxMS: q(100),
		Goodput: float64(payload*len(samples)) / elapsed.Seconds()}
}

type ipTestReport struct {
	Dashboard  bool           `json:"dashboard"`
	Baud       int            `json:"baud"`
	Echo       []ipTiming     `json:"echo"`
	UDP        []ipTiming     `json:"udp"`
	Management ipTiming       `json:"management"`
	Network    a2mon.NetStats `json:"network"`
	Monitor    a2mon.TopStats `json:"monitor"`
	Negative   []string       `json:"negative"`
	Screen     string         `json:"screen,omitempty"`
	Guards     []string       `json:"unchanged_guards"`
	Recovery   string         `json:"recovery"`
}

func runIPTest(c *a2mon.Client, wire io.Writer, enabled bool, baud, count int, capture string) (rep ipTestReport, failure error) {
	rep.Dashboard, rep.Baud = enabled, baud
	transcript.Emit(serialtrace.Event{Kind: "session", Operation: "Native IPv4 qualification", Text: "Run native echo, malformed packet and memory guard checks"})
	cap, err := openRawCapture(capture)
	if err != nil {
		return rep, err
	}
	defer func() { failure = errors.Join(failure, cap.close()) }()
	if enabled {
		if _, err := c.Dashboard(a2mon.TopOn); err != nil {
			return rep, err
		}
	}
	in, err := c.NetStats()
	if err != nil || in.Address != appleIP {
		return rep, fmt.Errorf("IPv4 address %s, expected %s: %w", in.Address, appleIP, err)
	}
	snapshots := []struct {
		addr uint16
		data []byte
	}{{addr: 0x0100}, {addr: 0x5fc0}, {addr: 0x6000}, {addr: 0x7000}, {addr: 0x8fc0}, {addr: 0x9000}, {addr: 0xaf00}}
	for i := range snapshots {
		s := &snapshots[i]
		s.data, err = c.Peek(s.addr, 64, false)
		if err != nil || len(s.data) != 64 {
			return rep, fmt.Errorf("snapshot at $%04X: %w", s.addr, err)
		}
	}
	transfer := func(packet []byte, expected a2mon.IPDisposition) error {
		if err := cap.packet(packet); err != nil {
			return err
		}
		reply, result, err := c.IPv4(packet)
		if err != nil {
			return err
		}
		if result != expected {
			return fmt.Errorf("packet disposition %s, want %s", result, expected)
		}
		if expected != a2mon.IPReply {
			return nil
		}
		if err := cap.packet(reply); err != nil {
			return err
		}
		return checkEcho(packet, reply)
	}
	var management []time.Duration
	for _, size := range []int{0, 1, 31, 56, 147, 211, 212} {
		var samples []time.Duration
		for n := range count {
			start := time.Now()
			if err := transfer(testEcho(n+size, size), a2mon.IPReply); err != nil {
				return rep, err
			}
			samples = append(samples, time.Since(start))
			if n%4 == 0 {
				start := time.Now()
				if err := verifyBytes(c, snapshots[2].addr, snapshots[2].data); err != nil {
					return rep, err
				}
				management = append(management, time.Since(start))
			}
		}
		rep.Echo = append(rep.Echo, timing(samples, size))
	}
	rep.Management = timing(management, 64)
	for _, size := range []int{0, 17, 212} {
		var samples []time.Duration
		for n := range count {
			start := time.Now()
			if err := transfer(testUDP(n+size, size, (n+size)%2 != 0), a2mon.IPReply); err != nil {
				return rep, fmt.Errorf("UDP echo: %w", err)
			}
			samples = append(samples, time.Since(start))
		}
		rep.UDP = append(rep.UDP, timing(samples, size))
	}
	// Find a payload whose wire checksum is all ones, the RFC 768 encoding
	// for a computed zero. Both the receive and reply paths must accept it.
	zeroSum := testUDP(0, 2, false)
	clear(zeroSum[28:])
	setUDPChecksum(zeroSum)
	copy(zeroSum[28:], zeroSum[26:28])
	setUDPChecksum(zeroSum)
	if err := transfer(zeroSum, a2mon.IPReply); err != nil {
		return rep, fmt.Errorf("UDP computed-zero checksum: %w", err)
	}
	negative := []struct {
		name   string
		result a2mon.IPDisposition
		edit   func([]byte) []byte
	}{
		{"short", a2mon.IPLength, func(p []byte) []byte { return p[:27] }},
		{"oversized", a2mon.IPLength, func([]byte) []byte { return testEcho(3, 213) }},
		{"version", a2mon.IPHeader, func(p []byte) []byte { p[0] = 0x65; return p }},
		{"options", a2mon.IPHeader, func(p []byte) []byte { p[0] = 0x46; return p }},
		{"total length", a2mon.IPLength, func(p []byte) []byte { p[3]--; return p }},
		{"zero TTL", a2mon.IPHeader, func(p []byte) []byte { p[8] = 0; setSum(p[:20], 10); return p }},
		{"destination", a2mon.IPDestination, func(p []byte) []byte { p[19]++; setSum(p[:20], 10); return p }},
		{"IPv4 checksum", a2mon.IPHeaderChecksum, func(p []byte) []byte { p[10]++; return p }},
		{"ICMP checksum", a2mon.IPBodyChecksum, func(p []byte) []byte { p[22]++; return p }},
		{"ICMP type", a2mon.IPKind, func(p []byte) []byte { p[20] = 0; setSum(p[20:], 2); return p }},
		{"unsupported protocol", a2mon.IPProtocol, func(p []byte) []byte { p[9] = 99; setSum(p[:20], 10); return p }},
		{"fragment", a2mon.IPFragment, func(p []byte) []byte { p[6] = 0x20; setSum(p[:20], 10); return p }},
	}
	for _, n := range negative {
		if err := transfer(n.edit(testEcho(8, 9)), n.result); err != nil {
			return rep, fmt.Errorf("%s: %w", n.name, err)
		}
		rep.Negative = append(rep.Negative, n.name)
	}
	for _, n := range []struct {
		name   string
		at     int
		result a2mon.IPDisposition
	}{{"UDP length", 25, a2mon.IPLength}, {"UDP port", 23, a2mon.IPKind}, {"UDP checksum", 27, a2mon.IPBodyChecksum}} {
		p := testUDP(0, 7, true)
		p[n.at] ^= 1
		if err := transfer(p, n.result); err != nil {
			return rep, fmt.Errorf("%s: %w", n.name, err)
		}
		rep.Negative = append(rep.Negative, n.name)
	}
	partial := a2mon.Encode(0, a2mon.CmdIPv4, testEcho(3, 212))
	if _, err := wire.Write(partial[:20]); err != nil {
		return rep, err
	}
	if err := transfer(testEcho(9, 55), a2mon.IPReply); err != nil {
		return rep, fmt.Errorf("IPv4 frame after truncated serial request: %w", err)
	}
	rep.Recovery = "truncated serial frame resynchronized before the next echo"
	for _, s := range snapshots {
		if err := verifyBytes(c, s.addr, s.data); err != nil {
			return rep, err
		}
		rep.Guards = append(rep.Guards, fmt.Sprintf("$%04X–$%04X", s.addr, s.addr+63))
	}
	rep.Network, err = c.NetStats()
	if err != nil {
		return rep, err
	}
	icmp, udp := uint16(len(rep.Echo)*count+1), uint16(len(rep.UDP)*count+1)
	tx := icmp + udp
	drops := uint16(len(rep.Negative))
	if rep.Network.RXPackets-in.RXPackets != tx+drops || rep.Network.ICMPEchoes-in.ICMPEchoes != icmp ||
		rep.Network.UDPEchoes-in.UDPEchoes != udp ||
		rep.Network.TXPackets-in.TXPackets != tx || rep.Network.Drops-in.Drops != drops ||
		rep.Network.ChecksumFailures-in.ChecksumFailures != 3 {
		return rep, fmt.Errorf("incorrect native network counters: %+v after %+v", rep.Network, in)
	}
	rep.Monitor, err = c.Dashboard(a2mon.TopSnapshot)
	if err != nil || rep.Monitor.UART != 0 || rep.Monitor.Overruns != 0 || rep.Monitor.CRC != 0 || rep.Monitor.Replays != 0 {
		return rep, fmt.Errorf("invalid transport counters %+v: %w", rep.Monitor, err)
	}
	if enabled {
		time.Sleep(120 * time.Millisecond) // let the incremental display catch up
		rep.Screen, err = readTextPage(c)
		if err != nil || !bytes.Contains([]byte(rep.Screen), []byte("IP "+appleIP.String())) {
			return rep, fmt.Errorf("network A2TOP text missing: %w", err)
		}
	}
	return rep, nil
}
