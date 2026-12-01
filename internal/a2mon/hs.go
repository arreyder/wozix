package a2mon

// EXPERIMENTAL high-speed SSC extension (firmware/a2mon/hs.inc,
// docs/research/ssc-115200.md). Only monitors that set HELLO flag bit 6
// implement it; everything here is additive to protocol v1.

import (
	"bytes"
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
	// FlagOverruns counts overruns between frames where a flag was lost to
	// a flag (the guard after a data frame doing its job).
	FlagOverruns uint16 `json:"flag_overruns"`
}

// HSInfo reads the engine state and counters.
func (c *Client) HSInfo() (*HSStatus, error) {
	d, err := c.Do(CmdHS, []byte{HSInfo})
	if err != nil {
		return nil, err
	}
	if len(d) != 11 && len(d) != 13 {
		return nil, fmt.Errorf("hs info length %d", len(d))
	}
	var flagOvr uint16
	if len(d) == 13 {
		flagOvr = uint16(d[11]) | uint16(d[12])<<8
	}
	return &HSStatus{FlagOverruns: flagOvr, Version: d[0], Engine: d[1] != 0, Flags: d[2], Target: d[3], Control: d[4],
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

const (
	HSWBegin = 3
	HSWAck   = 4
	HSWEnd   = 5
	HSVerify = 6

	// CmdHSData is a streamed WRITE data frame: offset(2), pad(1), data.
	// The monitor sends no reply to it.
	CmdHSData = 0x12
)

// EncodeData builds a streamed WRITE data frame. The pad byte (payload
// index 2) is outside the CRC so the receiver can skip it cheaply while
// it validates the offset; the CRC covers SEQ CMD LEN offset data.
func EncodeData(seq byte, off uint16, data []byte) []byte { return encodeData(seq, off, data, 0) }

// EncodeDataBadCRC is EncodeData with a damaged CRC (fault injection).
func EncodeDataBadCRC(seq byte, off uint16, data []byte) []byte {
	return encodeData(seq, off, data, 0x0101)
}

func encodeData(seq byte, off uint16, data []byte, damage uint16) []byte {
	n := byte(len(data) + 3)
	// The pad (payload index 2) is a header check: LEN + offlo + offhi + $5A.
	body := []byte{seq, CmdHSData, n, byte(off), byte(off >> 8), n + byte(off) + byte(off>>8) + 0x5A}
	body = append(body, data...)
	hashed := append(append([]byte(nil), body[:5]...), body[6:]...)
	crc := CRC16(hashed) ^ damage
	out := []byte{0x7E}
	for _, b := range append(body, byte(crc), byte(crc>>8)) {
		if b == 0x7E || b == 0x7D {
			out = append(out, 0x7D, b^0x20)
		} else {
			out = append(out, b)
		}
	}
	return out
}

// Range is a half-open address range [Start, End).
type Range struct{ Start, End int }

// WriteResult reports a streamed WRITE. Verified is the range the final
// VERIFY CRC matched. Possibly is what may have changed: the frames sent,
// or the whole range if any frame was rejected (see WriteStream).
type WriteResult struct {
	Bursts, Frames, Resent, Acked int
	BadFrames, Refused, Repaired  int
	Possibly, Verified            []Range
	DiffRanges                    []Range // frames found wrong after VERIFY (repaired)
	CRC                           uint16
	BurstTime, VerifyTime         time.Duration
	Elapsed                       time.Duration
}

// WriteStream writes data at addr with receiver-sized bursts of data
// frames, one WACK round trip per burst, and selective resend of frames
// the monitor did not acknowledge. VERIFY then checks the whole range;
// on a mismatch the range is read back and the differing frames are
// resent (up to Retries rounds). Frames are stored before their CRC is
// known, so a frame damaged on the line can write inside the declared
// range at the wrong place: whenever any frame was rejected, Possibly is
// the whole declared range. wire is the bit rate (reply deadlines only).
func (c *Client) WriteStream(addr uint16, data []byte, wire int, burst int) (*WriteResult, error) {
	return c.writeStream(addr, data, wire, burst, true)
}

// writeStream with verify=false skips the final VERIFY (the caller checks
// the result another way, e.g. a decoded block's CRC).
func (c *Client) writeStream(addr uint16, data []byte, wire int, burst int, verify bool) (*WriteResult, error) {
	n := len(data)
	if n < 1 || n > 0xFFFF || int(addr)+n > 0x10000 {
		return nil, fmt.Errorf("write stream %d bytes at $%04X out of range", n, addr)
	}
	r := &WriteResult{}
	start := time.Now()
	b, err := c.Do(CmdHS, []byte{HSWBegin, byte(addr), byte(addr >> 8), byte(n), byte(n >> 8)})
	if err != nil {
		return r, err
	}
	if len(b) != 3 || b[1] < 1 || b[1] > HSChunk {
		return r, fmt.Errorf("WBEGIN reply % X", b)
	}
	credits, chunk, guard := int(b[0]), int(b[1]), int(b[2])
	if burst <= 0 || burst > credits {
		burst = credits
	}
	saved := c.Timeout
	defer func() { c.Timeout = saved }()
	sent := map[int]bool{}
	var all []int
	for off := 0; off < n; off += chunk {
		all = append(all, off)
	}
	// send transmits the frames at the given offsets until each is acked.
	send := func(pending []int) error {
		acked := map[int]bool{}
		stall := 0
		for len(pending) > 0 {
			k := min(burst, len(pending))
			var wireBytes int
			t0 := time.Now()
			for _, off := range pending[:k] {
				end := min(off+chunk, n)
				f := EncodeData(byte(off), uint16(off), data[off:end])
				f = append(f, bytes.Repeat([]byte{0x7E}, guard)...) // receiver-requested guard flags
				if _, err := c.RawWrite(f); err != nil {
					return err
				}
				wireBytes += len(f)
				if sent[off] {
					r.Resent++
				}
				sent[off] = true
				r.Frames++
			}
			r.Bursts++
			// The WACK reply follows the whole burst on the wire.
			c.Timeout = saved + time.Duration(wireBytes*10*1500/max(wire, 1))*time.Millisecond // 1.5x the wire time, in ms
			a, err := c.Do(CmdHS, []byte{HSWAck})
			c.Timeout = saved
			r.BurstTime += time.Since(t0)
			if err != nil {
				return fmt.Errorf("WACK after burst %d: %w", r.Bursts, err)
			}
			if len(a) < 3 || len(a) != 3+2*int(a[0]) {
				return fmt.Errorf("WACK reply % X", a)
			}
			r.BadFrames += int(a[1])
			r.Refused += int(a[2])
			progress := 0
			for i := 0; i < int(a[0]); i++ {
				off := int(a[3+2*i]) | int(a[4+2*i])<<8
				if sent[off] && !acked[off] {
					acked[off] = true
					progress++
					r.Acked++
				}
			}
			var next []int
			for _, off := range pending {
				if !acked[off] {
					next = append(next, off)
				}
			}
			pending = next
			if progress == 0 {
				if stall++; stall > c.Retries {
					return fmt.Errorf("streamed write made no progress for %d bursts (%d frames left)", stall, len(pending))
				}
			} else {
				stall = 0
			}
		}
		return nil
	}
	if err := send(all); err != nil {
		return r, err
	}
	want := CRC16(data)
	for round := 0; verify; round++ {
		t0 := time.Now()
		crc, err := c.Verify(addr, n)
		r.VerifyTime += time.Since(t0)
		if err != nil {
			return r, err
		}
		r.CRC = crc
		if crc == want {
			break
		}
		if round >= c.Retries {
			return r, fmt.Errorf("VERIFY CRC %04X, expected %04X after %d repair rounds", crc, want, round)
		}
		// Find and resend the frames whose bytes differ.
		got, err := c.ReadStream(addr, n, false)
		if err != nil {
			return r, fmt.Errorf("VERIFY CRC %04X, expected %04X; read-back for repair: %w", crc, want, err)
		}
		var bad []int
		for _, off := range all {
			end := min(off+chunk, n)
			if !bytes.Equal(got[off:end], data[off:end]) {
				bad = append(bad, off)
				r.DiffRanges = append(r.DiffRanges, Range{int(addr) + off, int(addr) + end})
			}
		}
		if len(bad) == 0 {
			return r, fmt.Errorf("VERIFY CRC %04X, expected %04X, but the read-back matches", crc, want)
		}
		r.Repaired += len(bad)
		if err := send(bad); err != nil {
			return r, err
		}
	}
	if _, err := c.Do(CmdHS, []byte{HSWEnd}); err != nil {
		return r, err
	}
	whole := []Range{{int(addr), int(addr) + n}}
	r.Verified = whole
	if r.BadFrames > 0 || r.Refused > 0 || r.Repaired > 0 {
		r.Possibly = whole // a damaged frame may have stored anywhere in range
	} else {
		for _, off := range all {
			r.Possibly = append(r.Possibly, Range{int(addr) + off, int(addr) + min(off+chunk, n)})
		}
		r.Possibly = mergeRanges(r.Possibly)
	}
	r.Elapsed = time.Since(start)
	return r, nil
}

// Verify asks the monitor for CRC-16/CCITT-FALSE over [addr, addr+n).
func (c *Client) Verify(addr uint16, n int) (uint16, error) {
	saved := c.Timeout
	c.Timeout += time.Duration(n) * 40 * time.Microsecond // ~30 cycles per byte
	defer func() { c.Timeout = saved }()
	b, err := c.Do(CmdHS, []byte{HSVerify, byte(addr), byte(addr >> 8), byte(n), byte(n >> 8), 0})
	if err != nil {
		return 0, err
	}
	if len(b) != 2 {
		return 0, fmt.Errorf("VERIFY reply % X", b)
	}
	return uint16(b[0]) | uint16(b[1])<<8, nil
}

func containsRange(rs []Range, a int) bool {
	for _, r := range rs {
		if a >= r.Start && a < r.End {
			return true
		}
	}
	return false
}

func mergeRanges(rs []Range) []Range {
	if len(rs) == 0 {
		return rs
	}
	sorted := append([]Range(nil), rs...)
	for i := 1; i < len(sorted); i++ {
		for j := i; j > 0 && sorted[j].Start < sorted[j-1].Start; j-- {
			sorted[j], sorted[j-1] = sorted[j-1], sorted[j]
		}
	}
	out := []Range{sorted[0]}
	for _, r := range sorted[1:] {
		last := &out[len(out)-1]
		if r.Start <= last.End {
			last.End = max(last.End, r.End)
		} else {
			out = append(out, r)
		}
	}
	return out
}

// HSDecomp is the DECOMP subcommand (bounded ZX02, firmware/zcodec/zx02b.s).
const HSDecomp = 7

// Compressor turns a block into a ZX02 stream (host side).
type Compressor func([]byte) ([]byte, error)

// CompressedResult reports a CompressedWrite.
type CompressedResult struct {
	Blocks, RawBlocks, Retries int
	WireBytes, PayloadBytes    int // data bytes sent (compressed or raw) vs written
	DecodeTime, SendTime       time.Duration
	Elapsed                    time.Duration
	CRC                        uint16
}

// Decomp asks the monitor to decode slen bytes at src into dst (dlen
// expected) and returns the output length and its CRC-16.
func (c *Client) Decomp(src uint16, slen int, dst uint16, dlen int) (int, uint16, error) {
	saved := c.Timeout
	c.Timeout += time.Duration(dlen) * 100 * time.Microsecond // ~92 cycles per byte with the CRC
	defer func() { c.Timeout = saved }()
	b, err := c.Do(CmdHS, []byte{HSDecomp, byte(src), byte(src >> 8), byte(slen), byte(slen >> 8),
		byte(dst), byte(dst >> 8), byte(dlen), byte(dlen >> 8)})
	var se *StatusError
	if errors.As(err, &se) && se.Status == StBadLen && len(se.Data) == 2 && se.Data[1] == 1 {
		reason := map[byte]string{1: "output bound", 2: "input bound", 3: "bad back-reference"}[se.Data[0]]
		return 0, 0, fmt.Errorf("%w: decoder refused the stream (%s)", err, reason)
	}
	if err != nil {
		return 0, 0, err
	}
	if len(b) != 4 {
		return 0, 0, fmt.Errorf("DECOMP reply % X", b)
	}
	return int(b[0]) | int(b[1])<<8, uint16(b[2]) | uint16(b[3])<<8, nil
}

// CompressedWrite writes data at addr block by block: a block that
// compresses (and fits the staging buffer) is streamed to staging and
// decoded in place by DECOMP, whose output length and CRC must match;
// otherwise, or after repeated failures, the block is sent raw. The
// whole range is verified at the end. Blocks are sequential: the monitor
// decodes while the host waits (no hardware flow control on this link).
func (c *Client) CompressedWrite(addr uint16, data []byte, wire, block int, staging uint16, stagingLen int, comp Compressor) (*CompressedResult, error) {
	r := &CompressedResult{}
	start := time.Now()
	for off := 0; off < len(data); off += block {
		blk := data[off:min(off+block, len(data))]
		dst := addr + uint16(off)
		r.Blocks++
		r.PayloadBytes += len(blk)
		z, err := comp(blk)
		if err != nil {
			return r, err
		}
		done := false
		if len(z) < len(blk) && len(z) <= stagingLen {
			for attempt := 0; attempt <= c.Retries && !done; attempt++ {
				t0 := time.Now()
				if _, err := c.writeStream(staging, z, wire, 0, false); err != nil {
					return r, fmt.Errorf("block %d to staging: %w", r.Blocks, err)
				}
				r.SendTime += time.Since(t0)
				r.WireBytes += len(z)
				t1 := time.Now()
				n, crc, err := c.Decomp(staging, len(z), dst, len(blk))
				r.DecodeTime += time.Since(t1)
				if err == nil && n == len(blk) && crc == CRC16(blk) {
					done = true
					break
				}
				r.Retries++
				c.Log("a2mon: block %d decode: n=%d crc=%04X want %d/%04X err=%v", r.Blocks, n, crc, len(blk), CRC16(blk), err)
			}
		}
		if !done {
			t0 := time.Now()
			if _, err := c.writeStream(dst, blk, wire, 0, false); err != nil {
				return r, fmt.Errorf("block %d raw: %w", r.Blocks, err)
			}
			r.SendTime += time.Since(t0)
			r.RawBlocks++
			r.WireBytes += len(blk)
		}
	}
	crc, err := c.Verify(addr, len(data))
	if err != nil {
		return r, err
	}
	r.CRC = crc
	r.Elapsed = time.Since(start)
	if crc != CRC16(data) {
		return r, fmt.Errorf("compressed write VERIFY CRC %04X, expected %04X", crc, CRC16(data))
	}
	return r, nil
}
