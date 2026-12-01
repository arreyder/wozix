package a2mon

import (
	"encoding/binary"
	"fmt"

	"apple2-lab/internal/serialtrace"
)

const (
	CmdDatagramPut = 0x1a
	CmdDatagramGet = 0x1b
	LargeIPv4MTU   = 576
	DatagramChunk  = 192
)

// IPv4Datagram carries one datagram through one owned card buffer. Each
// chunk releases the A2MON request lock before the optional management
// callback runs. Any subsequent first chunk abandons an incomplete transfer.
func (c *Client) IPv4Datagram(p []byte, service func() error) ([]byte, IPDisposition, error) {
	if len(p) <= IPv4MTU {
		return c.IPv4(p)
	}
	if len(p) > LargeIPv4MTU {
		return nil, IPLength, fmt.Errorf("IPv4 datagram length %d exceeds %d", len(p), LargeIPv4MTU)
	}
	c.netMu.Lock()
	defer c.netMu.Unlock()
	c.netSequence++
	if c.netSequence == 0 {
		c.netSequence = 1
	}
	progress := func() error {
		if service == nil {
			return nil
		}
		return service()
	}
	var result IPDisposition
	for off := 0; off < len(p); {
		n := min(DatagramChunk, len(p)-off)
		req := binary.LittleEndian.AppendUint16([]byte{c.netSequence}, uint16(off))
		req = binary.LittleEndian.AppendUint16(req, uint16(len(p)))
		req = append(req, p[off:off+n]...)
		reply, err := c.Do(CmdDatagramPut, req)
		if err != nil {
			return nil, 0, err
		}
		if len(reply) != 3 || IPDisposition(reply[0]) > IPQuiet {
			return nil, 0, fmt.Errorf("invalid datagram status %x", reply)
		}
		result = IPDisposition(reply[0])
		returnLength := int(binary.LittleEndian.Uint16(reply[1:]))
		off += n
		if (off < len(p) && (result != IPQuiet || returnLength != 0)) ||
			(off == len(p) && ((result == IPReply && returnLength != len(p)) || (result != IPReply && returnLength != 0))) {
			return nil, result, fmt.Errorf("inconsistent datagram status %x at offset %d", reply, off)
		}
		if err := progress(); err != nil {
			return nil, result, err
		}
	}
	out := make([]byte, 0, len(p))
	if result == IPReply {
		for len(out) < len(p) {
			req := binary.LittleEndian.AppendUint16([]byte{c.netSequence}, uint16(len(out)))
			part, err := c.Do(CmdDatagramGet, req)
			if err != nil {
				return nil, 0, err
			}
			if len(part) != min(DatagramChunk, len(p)-len(out)) {
				return nil, 0, fmt.Errorf("invalid datagram chunk length %d at offset %d", len(part), len(out))
			}
			out = append(out, part...)
			if len(out) < len(p) {
				if err := progress(); err != nil {
					return nil, result, err
				}
			}
		}
	}
	c.trace.Emit(serialtrace.Event{Kind: "network", Operation: "Native IPv4 staged datagram",
		N: len(p), Total: len(out), Result: result.String()})
	return out, result, nil
}
