// Package a2mon is the host side of the A2MON v1 serial management protocol
// (firmware/a2mon/a2mon.s, docs/architecture/serial-protocol.md).
//
// The same client drives the physical IIe (serial port) and a live MAME
// session (TCP bitbanger), so emulator tests exercise the hardware path.
package a2mon

import (
	"errors"
	"fmt"
	"io"
	"sync"
	"sync/atomic"
	"time"

	"apple2-lab/internal/serialtrace"
)

// Commands.
const (
	CmdHello  = 0x01
	CmdPeek   = 0x02
	CmdPoke   = 0x03
	CmdCall   = 0x04
	CmdStatus = 0x05
	CmdEcho   = 0x06
	CmdAux    = 0x07 // foreground build only
	CmdMLI    = 0x08 // foreground build only
	CmdBoot   = 0x09 // foreground build only
	CmdFault  = 0x0A // resident build only
	CmdResume = 0x0B // resident build only, while parked
	CmdExit   = 0x0C // diskless build only, return to caller
)

// Status codes.
const (
	StOK      = 0
	StBadLen  = 1
	StIOProt  = 2
	StSelf    = 3
	StBadCmd  = 4
	StFault   = 5 // CALLed code hit BRK; data = fault record
	StUnavail = 6 // command not available in this build (resident)
)

// MaxPayload is the largest payload in either direction.
const MaxPayload = 250

// MaxPeek is the largest single PEEK (status + data <= MaxPayload).
const MaxPeek = MaxPayload - 1

// StatusError is a non-OK reply.
type StatusError struct {
	Cmd    byte
	Status byte
	Data   []byte // reply bytes after the status
}

var statusNames = map[byte]string{StBadLen: "bad length", StIOProt: "range touches $C000-$CFFF (set allow_io)",
	StSelf: "write would overwrite the monitor", StBadCmd: "unknown command",
	StFault: "BRK in called code", StUnavail: "not available in this build or state"}

// Fault is a BRK reported by CALL: registers as the ROM's BREAK routine
// saved them. PC is the Monitor's PCL/PCH (the BRK's address + 2).
type Fault struct {
	PC            uint16
	A, X, Y, P, S byte
}

func (f *Fault) Error() string {
	return fmt.Sprintf("a2mon: BRK in called code: PC=$%04X A=$%02X X=$%02X Y=$%02X P=$%02X S=$%02X",
		f.PC, f.A, f.X, f.Y, f.P, f.S)
}

func (e *StatusError) Error() string {
	return fmt.Sprintf("a2mon cmd %#02x: status %d (%s)", e.Cmd, e.Status, statusNames[e.Status])
}

// CRC16 is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF).
func CRC16(b []byte) uint16 {
	crc := uint16(0xFFFF)
	for _, c := range b {
		crc ^= uint16(c) << 8
		for i := 0; i < 8; i++ {
			if crc&0x8000 != 0 {
				crc = crc<<1 ^ 0x1021
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

// Encode builds a complete wire frame.
func Encode(seq, cmd byte, payload []byte) []byte {
	body := append([]byte{seq, cmd, byte(len(payload))}, payload...)
	c := CRC16(body)
	body = append(body, byte(c), byte(c>>8))
	out := []byte{0x7E}
	for _, b := range body {
		if b == 0x7E || b == 0x7D {
			out = append(out, 0x7D, b^0x20)
		} else {
			out = append(out, b)
		}
	}
	return out
}

// Frame is a decoded frame.
type Frame struct {
	Seq, Cmd byte
	Payload  []byte
}

// Decoder turns a byte stream into frames, resynchronising on $7E and
// dropping frames with bad CRC (as the firmware does).
type Decoder struct {
	buf     []byte
	inFrame bool
	esc     bool
	Bad     int
	BadCRC  int
}

// Feed consumes one byte and returns a frame when one completes.
func (d *Decoder) Feed(b byte) *Frame {
	if b == 0x7E {
		d.buf, d.inFrame, d.esc = d.buf[:0], true, false
		return nil
	}
	if !d.inFrame {
		return nil
	}
	if b == 0x7D {
		d.esc = true
		return nil
	}
	if d.esc {
		b ^= 0x20
		d.esc = false
	}
	d.buf = append(d.buf, b)
	if len(d.buf) >= 3 {
		n := int(d.buf[2])
		if n > MaxPayload+1 { // replies may carry status + MaxPayload-1... allow one extra
			d.inFrame, d.Bad = false, d.Bad+1
			return nil
		}
		if len(d.buf) == n+5 {
			d.inFrame = false
			body := d.buf[:n+3]
			if CRC16(body) != uint16(d.buf[n+3])|uint16(d.buf[n+4])<<8 {
				d.Bad++
				d.BadCRC++
				return nil
			}
			return &Frame{Seq: body[0], Cmd: body[1], Payload: append([]byte(nil), body[3:]...)}
		}
	}
	return nil
}

// Client talks to one monitor.
type Client struct {
	w           io.Writer
	frames      chan *Frame
	readErr     error // set before frames is closed
	basicPrompt chan struct{}
	watchPrompt atomic.Bool
	mu          sync.Mutex
	netMu       sync.Mutex
	netSequence byte
	seq         byte
	Timeout     time.Duration
	Retries     int
	Log         func(format string, a ...any)
	trace       *serialtrace.Trace
}

// NewClient starts a reader goroutine on rw.
func NewClient(rw io.ReadWriter) *Client { return NewObservedClient(rw, nil) }

// NewObservedClient records protocol operations. The owner may wrap rw
// to record raw bytes at the physical read/write boundary.
func NewObservedClient(rw io.ReadWriter, trace *serialtrace.Trace) *Client {
	c := &Client{trace: trace, w: rw, frames: make(chan *Frame, 16), basicPrompt: make(chan struct{}),
		Timeout: 2 * time.Second, Retries: 4, Log: func(string, ...any) {}}
	go func() {
		defer close(c.frames)
		var d Decoder
		var afterExit bool
		var promptTail uint32
		buf := make([]byte, 512)
		for {
			n, err := rw.Read(buf)
			for _, b := range buf[:n] {
				if afterExit || c.watchPrompt.Load() {
					promptTail = (promptTail<<8 | uint32(b)) & 0xffffff
					if promptTail == 0x8d8add || (afterExit && promptTail&0x7f7f7f == 0x0d0a5d) { // CR LF ] through the SSC firmware
						trace.Emit(serialtrace.Event{Kind: "apple", Mode: "basic", Text: "]"})
						close(c.basicPrompt)
						c.readErr = io.EOF
						return
					}
					continue
				}
				bad, badCRC := d.Bad, d.BadCRC
				if f := d.Feed(b); f != nil {
					trace.Emit(serialtrace.Event{Kind: "frame", Mode: "a2mon", Direction: "rx"})
					afterExit = f.Cmd == CmdExit|0x80 && len(f.Payload) == 1 && f.Payload[0] == StOK
					c.frames <- f
				}
				if bad != d.Bad {
					reason := "length"
					if d.BadCRC != badCRC {
						reason = "crc"
					}
					trace.Emit(serialtrace.Event{Kind: "failure", Mode: "a2mon", Operation: "Invalid reply frame", Result: reason})
				}
			}
			if err != nil && !isTimeout(err) {
				c.readErr = err // happens-before close: safe to read after !ok
				return
			}
		}
	}()
	return c
}

func isTimeout(err error) bool {
	var t interface{ Timeout() bool }
	return errors.As(err, &t) && t.Timeout()
}

// Do sends one request and waits for its reply, retrying with the same
// sequence number (the monitor replays, never re-executes).
func (c *Client) Do(cmd byte, payload []byte) ([]byte, error) {
	return c.do(cmd, payload, c.Retries)
}

// Exit returns a diskless monitor to its caller. Send it once because a
// missing ACK may mean the serial stream has already returned to BASIC.
func (c *Client) Exit() error {
	_, err := c.do(CmdExit, nil, 0)
	return err
}

// ExitToApplesoft waits for the firmware console prompt before the host
// closes the UART. The CALL must have come from a serial Applesoft console.
func (c *Client) ExitToApplesoft() error { return c.ExitAndRestore(nil) }

// ExitAndRestore applies the host's original baud after the terminal ACK.
func (c *Client) ExitAndRestore(restore func() error) (failure error) {
	if c.trace != nil {
		start := time.Now()
		defer func() {
			result := "ok"
			if failure != nil {
				result = "error"
			}
			c.trace.Emit(serialtrace.Event{Kind: "session", Mode: "basic", Operation: "Monitor exit", Result: result, Duration: time.Since(start)})
		}()
	}
	if err := c.Exit(); err != nil {
		return err
	}
	if restore != nil {
		if err := restore(); err != nil {
			return err
		}
	}
	return c.WaitForApplesoft(c.Timeout)
}

// ExpectApplesoft switches the reader to passive recovery. All outstanding
// framed requests must have returned before it is called.
func (c *Client) ExpectApplesoft() { c.watchPrompt.Store(true) }

func (c *Client) WaitForApplesoft(timeout time.Duration) error {
	select {
	case <-c.basicPrompt:
		return nil
	case <-time.After(timeout):
		return errors.New("a2mon: Applesoft prompt missing")
	}
}

func (c *Client) do(cmd byte, payload []byte, retries int) (response []byte, failure error) {
	if len(payload) > MaxPayload {
		return nil, fmt.Errorf("payload %d > %d", len(payload), MaxPayload)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	c.seq++
	if c.seq == 0 {
		c.seq = 1
	}
	pkt := Encode(c.seq, cmd, payload)
	var event serialtrace.Event
	if c.trace != nil {
		event = describeRequest(cmd, payload)
		c.trace.Emit(event)
		start := time.Now()
		defer func() {
			event.Kind, event.Duration, event.Result = "reply", time.Since(start), "ok"
			if failure != nil {
				event.Result, event.Text = "error", failure.Error()
			}
			c.trace.Emit(event)
		}()
	}
	for attempt := 0; attempt <= retries; attempt++ {
		if attempt > 0 {
			event.Kind, event.Result = "retry", "retry"
			c.trace.Emit(event)
			c.Log("a2mon: retry %d seq %d cmd %#02x", attempt, c.seq, cmd)
		}
		if n, err := c.w.Write(pkt); err != nil {
			return nil, err
		} else if n != len(pkt) {
			return nil, io.ErrShortWrite
		}
		c.trace.Emit(serialtrace.Event{Kind: "frame", Mode: "a2mon", Direction: "tx"})
		deadline := time.After(c.Timeout)
	wait:
		for {
			select {
			case f, ok := <-c.frames:
				if !ok {
					return nil, fmt.Errorf("a2mon: link closed: %w", c.readErr)
				}
				if f.Seq != c.seq || f.Cmd != cmd|0x80 {
					continue // stale reply from an earlier retry
				}
				if len(f.Payload) == 0 {
					return nil, errors.New("a2mon: empty reply")
				}
				if f.Payload[0] != StOK {
					return nil, &StatusError{Cmd: cmd, Status: f.Payload[0], Data: f.Payload[1:]}
				}
				return f.Payload[1:], nil
			case <-deadline:
				break wait
			}
		}
	}
	return nil, fmt.Errorf("a2mon: no reply to cmd %#02x after %d attempts", cmd, retries+1)
}

var operationNames = map[byte]string{
	CmdHello: "Enter monitor", CmdPeek: "Read memory", CmdPoke: "Write memory",
	CmdCall: "Execute native code", CmdStatus: "Read monitor counters", CmdEcho: "Binary echo",
	CmdAux: "Access auxiliary memory", CmdMLI: "ProDOS call", CmdBoot: "Boot slot",
	CmdFault: "Read fault", CmdResume: "Resume", CmdExit: "Return to Applesoft", CmdTop: "Dashboard", CmdBaud: "Baud negotiation",
	CmdIPv4: "Exchange IPv4 packet", CmdNetStats: "Read IPv4 counters",
	CmdTCPPoll: "Poll native TCP", CmdTCPStats: "Read TCP state",
	CmdDatagramPut: "Upload IP datagram chunk", CmdDatagramGet: "Read IP datagram chunk",
}

func describeRequest(cmd byte, p []byte) serialtrace.Event {
	e := serialtrace.Event{Kind: "request", Mode: "a2mon", Operation: operationNames[cmd]}
	if e.Operation == "" {
		e.Operation = fmt.Sprintf("Command $%02X", cmd)
	}
	switch cmd {
	case CmdPeek, CmdPoke, CmdCall:
		if len(p) >= 2 {
			e.Address = fmt.Sprintf("$%04X", uint16(p[0])|uint16(p[1])<<8)
		}
		if len(p) >= 3 {
			if cmd == CmdPeek {
				e.N = int(p[2])
			}
			if cmd == CmdPoke {
				e.N = len(p) - 3
			}
		}
	case CmdEcho, CmdIPv4:
		e.N = len(p)
	}
	return e
}

// Hello describes the monitor.
type Hello struct {
	Proto      int    `json:"proto"`
	MachineID  [2]int `json:"machine_id"` // $FBB3, $FBC0 (enhanced IIe: $06, $E0)
	Slot       int    `json:"slot"`
	Load       uint16 `json:"load"`
	End        uint16 `json:"end"`
	MaxLen     int    `json:"max_payload"`
	BaudSwitch bool   `json:"baud_switch,omitempty"`
	HighSpeed  bool   `json:"high_speed,omitempty"`
	NativeIPv4 bool   `json:"native_ipv4,omitempty"`
	NativeTCP  bool   `json:"native_tcp,omitempty"`
	LargeIPv4  bool   `json:"large_ipv4,omitempty"`
	StreamCRC  bool   `json:"stream_crc,omitempty"`
	Dashboard  bool   `json:"dashboard,omitempty"`
	Diskless   bool   `json:"diskless,omitempty"`
	Resident   bool   `json:"resident"` // IRQ-context monitor: $D000-$FFFF reads see ProDOS LC RAM
}

// Machine names the model from the ID bytes (Apple II Misc. Tech Note #7).
func (h *Hello) Machine() string {
	switch {
	case h.MachineID[0] == 0x06 && h.MachineID[1] == 0xE0:
		return "Apple IIe (enhanced)"
	case h.MachineID[0] == 0x06 && h.MachineID[1] == 0xEA:
		return "Apple IIe (unenhanced)"
	case h.MachineID[0] == 0x06 && h.MachineID[1] == 0x00:
		return "Apple IIc"
	}
	return fmt.Sprintf("unknown ($FBB3=%02X $FBC0=%02X)", h.MachineID[0], h.MachineID[1])
}

func (c *Client) Hello() (*Hello, error) {
	p, err := c.Do(CmdHello, nil)
	if err != nil {
		return nil, err
	}
	if len(p) < 9 {
		return nil, fmt.Errorf("a2mon: short HELLO (%d bytes)", len(p))
	}
	return &Hello{Proto: int(p[0]), MachineID: [2]int{int(p[1]), int(p[2])}, Slot: int(p[3]),
		Load: uint16(p[4]) | uint16(p[5])<<8, End: uint16(p[6]) | uint16(p[7])<<8, MaxLen: int(p[8]),
		HighSpeed:  len(p) > 9 && p[9]&64 != 0,
		NativeIPv4: len(p) > 9 && p[9]&32 != 0,
		NativeTCP:  len(p) > 10 && p[10]&1 != 0,
		LargeIPv4:  len(p) > 10 && p[10]&2 != 0,
		Resident:   len(p) > 9 && p[9]&1 != 0, Diskless: len(p) > 9 && p[9]&2 != 0, Dashboard: len(p) > 9 && p[9]&4 != 0, StreamCRC: len(p) > 9 && p[9]&8 != 0, BaudSwitch: len(p) > 9 && p[9]&16 != 0}, nil
}

// Peek reads n bytes (chunked).
func (c *Client) Peek(addr uint16, n int, allowIO bool) ([]byte, error) {
	var out []byte
	for n > 0 {
		k := min(n, MaxPeek)
		var fl byte
		if allowIO {
			fl = 1
		}
		p, err := c.Do(CmdPeek, []byte{byte(addr), byte(addr >> 8), byte(k), fl})
		if err != nil {
			return nil, err
		}
		if len(p) != k {
			return nil, fmt.Errorf("a2mon: PEEK returned %d bytes, want %d", len(p), k)
		}
		out = append(out, p...)
		addr += uint16(k)
		n -= k
	}
	return out, nil
}

// Poke writes data (chunked).
func (c *Client) Poke(addr uint16, data []byte, allowIO bool) error {
	for len(data) > 0 {
		k := min(len(data), MaxPayload-3)
		var fl byte
		if allowIO {
			fl = 1
		}
		if _, err := c.Do(CmdPoke, append([]byte{byte(addr), byte(addr >> 8), fl}, data[:k]...)); err != nil {
			return err
		}
		addr += uint16(k)
		data = data[k:]
	}
	return nil
}

// Regs are 6502 registers.
type Regs struct {
	A, X, Y, P, S byte
}

// Call JSRs to addr with the given registers and returns them after RTS.
func (c *Client) Call(addr uint16, in Regs) (Regs, error) {
	p, err := c.Do(CmdCall, []byte{byte(addr), byte(addr >> 8), in.A, in.X, in.Y, in.P})
	var se *StatusError
	if errors.As(err, &se) && se.Status == StFault && len(se.Data) >= 7 {
		d := se.Data
		return Regs{}, &Fault{PC: uint16(d[0]) | uint16(d[1])<<8, A: d[2], X: d[3], Y: d[4], P: d[5], S: d[6]}
	}
	if err != nil {
		return Regs{}, err
	}
	if len(p) < 5 {
		return Regs{}, errors.New("a2mon: short CALL reply")
	}
	return Regs{A: p[0], X: p[1], Y: p[2], P: p[3], S: p[4]}, nil
}

// Stats are link counters kept by the monitor.
type Stats struct {
	FramesOK  int `json:"frames_ok"`
	FramesBad int `json:"frames_bad"`
	SP        int `json:"sp"`
	LastSeq   int `json:"last_seq"`
}

func (c *Client) Status() (*Stats, error) {
	p, err := c.Do(CmdStatus, nil)
	if err != nil {
		return nil, err
	}
	if len(p) < 6 {
		return nil, errors.New("a2mon: short STATUS reply")
	}
	return &Stats{FramesOK: int(p[0]) | int(p[1])<<8, FramesBad: int(p[2]) | int(p[3])<<8, SP: int(p[4]), LastSeq: int(p[5])}, nil
}

func (c *Client) Echo(b []byte) ([]byte, error) { return c.Do(CmdEcho, b) }

// MLI runs a ProDOS MLI call with the given parameter list (1-64 bytes) on
// the target and returns the MLI error code (0 = success) and the
// parameter list as the MLI left it. Pointers inside parm address target
// memory: Poke buffers first, Peek results after. Foreground build only.
func (c *Client) MLI(call byte, parm []byte) (byte, []byte, error) {
	if len(parm) < 1 || len(parm) > 64 {
		return 0, nil, errors.New("a2mon: MLI parameter list must be 1-64 bytes")
	}
	p, err := c.Do(CmdMLI, append([]byte{call}, parm...))
	if err != nil {
		return 0, nil, err
	}
	if len(p) != len(parm)+1 {
		return 0, nil, fmt.Errorf("a2mon: MLI reply has %d bytes, want %d", len(p), len(parm)+1)
	}
	return p[0], p[1:], nil
}

// Boot hands the machine to slot's boot ROM ($Cn00) after acknowledging.
// The monitor is gone afterwards. Foreground build only.
func (c *Client) Boot(slot int) error {
	if slot < 1 || slot > 7 {
		return errors.New("a2mon: slot must be 1-7")
	}
	_, err := c.Do(CmdBoot, []byte{byte(slot)})
	return err
}

// FaultRecord is what the resident monitor recorded at the last BRK
// outside a CALL (CmdFault). While Parked, the machine waits in the
// monitor's BRK hook with interrupts on, so the monitor still answers.
type FaultRecord struct {
	Count    int    `json:"count"` // faults since install (8-bit)
	Parked   bool   `json:"parked"`
	PC       uint16 `json:"pc"` // the BRK's address + 2, as the ROM's BREAK saved it
	A        byte   `json:"a"`
	X        byte   `json:"x"`
	Y        byte   `json:"y"`
	P        byte   `json:"p"`
	S        byte   `json:"s"`
	Switches byte   `json:"switches"` // bit 7..0: LCBNK2 LCRAM RAMRD RAMWRT INTCXROM ALTZP SLOTC3ROM 80STORE
	Stack    []byte `json:"stack"`    // 8 bytes from $0101+S
}

// Fault reads the resident monitor's fault record.
func (c *Client) Fault() (*FaultRecord, error) {
	p, err := c.Do(CmdFault, nil)
	if err != nil {
		return nil, err
	}
	if len(p) < 18 {
		return nil, fmt.Errorf("a2mon: short FAULT reply (%d bytes)", len(p))
	}
	return &FaultRecord{Count: int(p[0]), Parked: p[1] != 0, PC: uint16(p[2]) | uint16(p[3])<<8,
		A: p[4], X: p[5], Y: p[6], P: p[7], S: p[8], Switches: p[9], Stack: append([]byte(nil), p[10:18]...)}, nil
}

// Resume modes for a parked machine (CmdResume).
const (
	ResumeWarm = 1 // BASIC.SYSTEM warm start ($03D0)
	ResumeJump = 2 // jump to an address (e.g. $C700 to boot slot 7)
)

// Resume releases a machine parked after a fault: both modes start on a
// fresh stack with main memory, ROM and slot ROMs mapped. Status
// StUnavail if nothing is parked.
func (c *Client) Resume(mode int, addr uint16) error {
	var p []byte
	switch mode {
	case ResumeWarm:
		p = []byte{ResumeWarm}
	case ResumeJump:
		p = []byte{ResumeJump, byte(addr), byte(addr >> 8)}
	default:
		return fmt.Errorf("a2mon: resume mode %d", mode)
	}
	_, err := c.Do(CmdResume, p)
	return err
}

// Aux memory reachable by CmdAux (the IIe firmware's AUXMOVE).
const (
	AuxLo = 0x0200
	AuxHi = 0xBFFF
)

func auxRange(addr uint16, n int) error {
	if n < 0 || int(addr) < AuxLo || int(addr)+n-1 > AuxHi {
		return fmt.Errorf("a2mon: aux range $%04X+%d outside $%04X-$%04X", addr, n, AuxLo, AuxHi)
	}
	return nil
}

// AuxRead reads n bytes of auxiliary memory in RamWorks bank `bank`
// ($0200-$BFFF; chunked). The monitor selects the bank, copies with the
// IIe firmware's AUXMOVE and then selects bank 0: the bank register is
// write-only, so whatever bank was selected before is not restored.
// Foreground build only.
func (c *Client) AuxRead(bank byte, addr uint16, n int) ([]byte, error) {
	if err := auxRange(addr, n); err != nil {
		return nil, err
	}
	var out []byte
	for n > 0 {
		k := min(n, MaxPeek)
		p, err := c.Do(CmdAux, []byte{0, bank, byte(addr), byte(addr >> 8), byte(k)})
		if err != nil {
			return nil, err
		}
		if len(p) != k {
			return nil, fmt.Errorf("a2mon: AUX read returned %d bytes, want %d", len(p), k)
		}
		out = append(out, p...)
		addr += uint16(k)
		n -= k
	}
	return out, nil
}

// AuxWrite writes data to auxiliary memory in RamWorks bank `bank`
// ($0200-$BFFF; chunked; bank 0 is selected afterwards, as for AuxRead).
// Foreground build only.
func (c *Client) AuxWrite(bank byte, addr uint16, data []byte) error {
	if err := auxRange(addr, len(data)); err != nil {
		return err
	}
	for len(data) > 0 {
		k := min(len(data), MaxPayload-5)
		if _, err := c.Do(CmdAux, append([]byte{1, bank, byte(addr), byte(addr >> 8), byte(k)}, data[:k]...)); err != nil {
			return err
		}
		addr += uint16(k)
		data = data[k:]
	}
	return nil
}
