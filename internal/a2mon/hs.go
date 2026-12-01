package a2mon

// EXPERIMENTAL high-speed SSC extension (firmware/a2mon/hs.inc,
// docs/research/ssc-115200.md). Only monitors that set HELLO flag bit 6
// implement it; everything here is additive to protocol v1.

import (
	"errors"
	"fmt"
	"time"

	"apple2-lab/internal/serialtrace"
)

const (
	CmdHS = 0x11 // HIGHSPEED builds: INFO, streamed READ, REDRAW

	HSInfo   = 0
	HSRead   = 1
	HSRedraw = 2

	// 6551 control register values (1 stop bit, 8 data bits, receiver
	// clock from the baud generator). Ctrl115200 selects baud-rate
	// divisor 0000 ("16x external clock"): the transmitter then runs from
	// XTAL1 directly, 1.8432 MHz / 16 = 115200 on the SSC's crystal.
	Ctrl9600   = 0x1E
	Ctrl19200  = 0x1F
	Ctrl115200 = 0x10

	// Prepare v2 engine flags.
	HSEngine  = 0x01 // byte-time engine (mandatory, and forced, at 115200)
	HSRTSGate = 0x02 // deassert RTS around idle dashboard draws

	// HSChunk is the data carried by one streamed READ frame.
	HSChunk = 247

	// HelloHighSpeed is the HELLO flag bit for this extension.
	HelloHighSpeed = 0x40
)

// RateForControl maps a 6551 control value to its bit rate on the SSC.
func RateForControl(ctrl byte) (int, bool) {
	switch ctrl {
	case Ctrl9600:
		return 9600, true
	case Ctrl19200:
		return 19200, true
	case Ctrl115200:
		return 115200, true
	}
	return 0, false
}

// HelloHS sends HELLO and also reports the high-speed flag (bit 6), which
// the v1 Hello struct does not carry.
func (c *Client) HelloHS() (*Hello, bool, error) {
	p, err := c.Do(CmdHello, nil)
	if err != nil {
		return nil, false, err
	}
	if len(p) < 10 {
		return nil, false, fmt.Errorf("a2mon: short HELLO (%d bytes)", len(p))
	}
	f := p[9]
	h := &Hello{Proto: int(p[0]), MachineID: [2]int{int(p[1]), int(p[2])}, Slot: int(p[3]),
		Load: uint16(p[4]) | uint16(p[5])<<8, End: uint16(p[6]) | uint16(p[7])<<8, MaxLen: int(p[8]),
		Resident: f&1 != 0, Diskless: f&2 != 0, Dashboard: f&4 != 0, StreamCRC: f&8 != 0, BaudSwitch: f&16 != 0}
	return h, f&HelloHighSpeed != 0, nil
}

// BaudPrepareV2 asks the monitor to switch to ctrl (Ctrl19200 or
// Ctrl115200) with the given engine flags once its 9600 ACK has drained.
// Like Baud, it is sent once: the caller owns rollback.
func (c *Client) BaudPrepareV2(nonce [4]byte, ctrl, flags byte) (BaudState, error) {
	b := append([]byte{BaudPrepare}, nonce[:]...)
	b = append(b, ctrl, flags)
	d, err := c.do(CmdBaud, b, 0)
	if err != nil {
		return BaudState{}, err
	}
	if len(d) != 5 {
		return BaudState{}, fmt.Errorf("baud status length %d", len(d))
	}
	return BaudState{Command: d[0], Control: d[1], EntryCommand: d[2], EntryControl: d[3], State: d[4]}, nil
}

// HSStatus is the INFO reply.
type HSStatus struct {
	Version   byte   `json:"version"`
	Engine    bool   `json:"engine"`
	Flags     byte   `json:"flags"`
	Target    byte   `json:"target_control"`
	Control   byte   `json:"control"`
	Frames    uint16 `json:"engine_frames"`
	Errors    uint16 `json:"engine_errors"`
	ImageSize uint16 `json:"image_size"`
}

// HSInfo reads the engine state and counters.
func (c *Client) HSInfo() (*HSStatus, error) {
	d, err := c.Do(CmdHS, []byte{HSInfo})
	if err != nil {
		return nil, err
	}
	if len(d) != 11 {
		return nil, fmt.Errorf("hs info length %d", len(d))
	}
	return &HSStatus{Version: d[0], Engine: d[1] != 0, Flags: d[2], Target: d[3], Control: d[4],
		Frames: uint16(d[5]) | uint16(d[6])<<8, Errors: uint16(d[7]) | uint16(d[8])<<8,
		ImageSize: uint16(d[9]) | uint16(d[10])<<8}, nil
}

// HSRedraw paints every dashboard field while the line is quiet.
func (c *Client) HSRedraw() error {
	_, err := c.Do(CmdHS, []byte{HSRedraw})
	return err
}

// ReadStream reads n bytes (1-65535) from addr with one request per
// attempt; the monitor answers with back-to-back frames of HSChunk bytes,
// each carrying its offset. A missing or damaged frame ends the attempt
// and the next request (a new sequence number) asks for the remainder.
func (c *Client) ReadStream(addr uint16, n int, allowIO bool) ([]byte, error) {
	if n < 1 || n > 0xFFFF || int(addr)+n-1 > 0xFFFF {
		return nil, fmt.Errorf("read stream %d bytes at $%04X out of range", n, addr)
	}
	flags := byte(0)
	if allowIO {
		flags = 1
	}
	out := make([]byte, 0, n)
	for attempt := 0; attempt <= c.Retries && len(out) < n; attempt++ {
		got, err := c.readStreamOnce(addr+uint16(len(out)), n-len(out), flags)
		out = append(out, got...)
		var se *StatusError
		if errors.As(err, &se) {
			return out, err
		}
		if err != nil && len(got) == 0 {
			c.Log("a2mon: stream read at $%04X: %v", addr+uint16(len(out)), err)
		}
	}
	if len(out) != n {
		return out, fmt.Errorf("a2mon: stream read stopped at %d of %d bytes", len(out), n)
	}
	return out, nil
}

// readStreamOnce returns the in-order prefix it received.
func (c *Client) readStreamOnce(addr uint16, n int, flags byte) (got []byte, failure error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.seq++
	if c.seq == 0 {
		c.seq = 1
	}
	pkt := Encode(c.seq, CmdHS, []byte{HSRead, byte(addr), byte(addr >> 8), byte(n), byte(n >> 8), flags})
	if c.trace != nil {
		event := serialtrace.Event{Kind: "operation", Mode: "a2mon", Operation: "Stream read", Address: fmt.Sprintf("$%04X", addr), N: n}
		c.trace.Emit(event)
		start := time.Now()
		defer func() {
			event.Kind, event.Duration, event.Result, event.Total = "reply", time.Since(start), "ok", len(got)
			if failure != nil {
				event.Result, event.Text = "error", failure.Error()
			}
			c.trace.Emit(event)
		}()
	}
	if w, err := c.w.Write(pkt); err != nil {
		return nil, err
	} else if w != len(pkt) {
		return nil, fmt.Errorf("short write")
	}
	got = make([]byte, 0, n)
	// Each frame is at most ~520 wire bytes; allow the normal timeout per
	// frame, which also covers a slow 9600 link.
	for len(got) < n {
		select {
		case f, ok := <-c.frames:
			if !ok {
				return got, fmt.Errorf("a2mon: link closed: %w", c.readErr)
			}
			if f.Seq != c.seq || f.Cmd != CmdHS|0x80 {
				continue
			}
			if len(f.Payload) == 0 {
				return got, errors.New("a2mon: empty stream frame")
			}
			if f.Payload[0] != StOK {
				return got, &StatusError{Cmd: CmdHS, Status: f.Payload[0], Data: f.Payload[1:]}
			}
			if len(f.Payload) < 4 {
				return got, fmt.Errorf("a2mon: stream frame length %d", len(f.Payload))
			}
			off := int(f.Payload[1]) | int(f.Payload[2])<<8
			data := f.Payload[3:]
			if off != len(got) || len(data) > n-len(got) || (len(data) != HSChunk && off+len(data) != n) {
				return got, fmt.Errorf("a2mon: stream frame at offset %d (%d bytes), expected %d", off, len(data), len(got))
			}
			got = append(got, data...)
		case <-time.After(c.Timeout):
			return got, fmt.Errorf("a2mon: stream stalled at %d of %d bytes", len(got), n)
		}
	}
	return got, nil
}

// RawWrite sends bytes outside the request/reply discipline (fault
// injection: a damaged frame the monitor must drop).
func (c *Client) RawWrite(b []byte) (int, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.w.Write(b)
}
