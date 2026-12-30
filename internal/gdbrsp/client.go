// Package gdbrsp is a minimal GDB Remote Serial Protocol client for MAME's
// gdbstub debugger (-debug -debugger gdbstub), which supports the 6502
// family: registers a, x, y, p (8-bit), sp, pc (16-bit), memory, Z0
// breakpoints, Z2/Z3/Z4 watchpoints, continue, step and ^C halt.
//
// MAME quirk (0.285): register reads fail with E01 until the target
// description has been requested, so Dial does that first.
package gdbrsp

import (
	"bufio"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Client is one RSP connection. MAME accepts a single debugger connection
// per run; the session ends with the connection.
type Client struct {
	conn    net.Conn
	r       *bufio.Reader
	mu      sync.Mutex
	regs    []Reg // from target.xml, in g-packet order
	Timeout time.Duration
	running bool
}

// Reg is a register from the target description.
type Reg struct {
	Name string
	Bits int
}

// Stop is a stop reply.
type Stop struct {
	Signal    int
	PC        uint16
	SP        uint16
	WatchKind string // "watch", "rwatch", "awatch" or ""
	WatchAddr uint16
	Raw       string
}

// Dial connects, retrying until deadline (MAME takes a few seconds to
// start listening), and reads the target description.
func Dial(addr string, wait time.Duration) (*Client, error) {
	deadline := time.Now().Add(wait)
	var conn net.Conn
	var err error
	for {
		conn, err = net.DialTimeout("tcp", addr, 2*time.Second)
		if err == nil || time.Now().After(deadline) {
			break
		}
		time.Sleep(250 * time.Millisecond)
	}
	if err != nil {
		return nil, fmt.Errorf("gdbstub %s: %w", addr, err)
	}
	c := &Client{conn: conn, r: bufio.NewReader(conn), Timeout: 10 * time.Second}
	if _, err := c.Cmd("qSupported"); err != nil {
		conn.Close()
		return nil, err
	}
	xml, err := c.Cmd("qXfer:features:read:target.xml:0,fff")
	if err != nil {
		conn.Close()
		return nil, err
	}
	c.regs = parseRegs(xml)
	if len(c.regs) == 0 {
		conn.Close()
		return nil, fmt.Errorf("gdbstub: no registers in target description: %q", xml)
	}
	return c, nil
}

var regRE = regexp.MustCompile(`<reg name="([^"]+)" bitsize="(\d+)"`)

func parseRegs(xml string) []Reg {
	var out []Reg
	for _, m := range regRE.FindAllStringSubmatch(xml, -1) {
		b, _ := strconv.Atoi(m[2])
		out = append(out, Reg{Name: m[1], Bits: b})
	}
	return out
}

// Regs lists the registers in protocol order.
func (c *Client) Regs() []Reg { return c.regs }

// Close detaches and closes the connection.
func (c *Client) Close() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.conn.SetWriteDeadline(time.Now().Add(time.Second))
	c.conn.Write(frame("D"))
	return c.conn.Close()
}

func frame(d string) []byte {
	var sum byte
	for i := 0; i < len(d); i++ {
		sum += d[i]
	}
	return []byte(fmt.Sprintf("$%s#%02x", d, sum))
}

// read one packet, acknowledging it. Leading '+' acks are skipped.
func (c *Client) read(deadline time.Time) (string, error) {
	c.conn.SetReadDeadline(deadline)
	for {
		b, err := c.r.ReadByte()
		if err != nil {
			return "", err
		}
		switch b {
		case '+':
			continue
		case '-':
			return "", errors.New("gdbstub: packet rejected (checksum)")
		case '$':
		default:
			continue
		}
		body, err := c.r.ReadString('#')
		if err != nil {
			return "", err
		}
		body = body[:len(body)-1]
		var cs [2]byte
		if _, err := io.ReadFull(c.r, cs[:]); err != nil {
			return "", err
		}
		want, err := strconv.ParseUint(string(cs[:]), 16, 8)
		var sum byte
		for i := 0; i < len(body); i++ {
			sum += body[i]
		}
		if err != nil || byte(want) != sum {
			c.conn.Write([]byte("-"))
			continue
		}
		c.conn.Write([]byte("+"))
		return body, nil
	}
}

// Cmd sends a packet and returns the reply. "E.." replies become errors.
func (c *Client) Cmd(d string) (string, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.running {
		return "", errors.New("target is running")
	}
	return c.cmdLocked(d, time.Now().Add(c.Timeout))
}

func (c *Client) cmdLocked(d string, deadline time.Time) (string, error) {
	c.conn.SetWriteDeadline(time.Now().Add(c.Timeout))
	if _, err := c.conn.Write(frame(d)); err != nil {
		return "", err
	}
	r, err := c.read(deadline)
	if err != nil {
		return "", err
	}
	if len(r) == 3 && r[0] == 'E' {
		return r, fmt.Errorf("gdbstub: %s -> %s", strings.SplitN(d, ":", 2)[0], r)
	}
	return r, nil
}

func ok(r string, err error) error {
	if err != nil {
		return err
	}
	if r != "OK" {
		return fmt.Errorf("gdbstub: unexpected reply %q", r)
	}
	return nil
}

// ReadRegs returns all registers by name.
func (c *Client) ReadRegs() (map[string]uint16, error) {
	r, err := c.Cmd("g")
	if err != nil {
		return nil, err
	}
	b, err := hex.DecodeString(r)
	if err != nil {
		return nil, fmt.Errorf("gdbstub: g reply %q: %w", r, err)
	}
	out := map[string]uint16{}
	off := 0
	for _, rg := range c.regs {
		n := rg.Bits / 8
		if off+n > len(b) {
			return nil, fmt.Errorf("gdbstub: g reply too short for %s", rg.Name)
		}
		var v uint16
		for i := n - 1; i >= 0; i-- { // little-endian
			v = v<<8 | uint16(b[off+i])
		}
		out[rg.Name] = v
		off += n
	}
	return out, nil
}

// WriteReg sets one register.
func (c *Client) WriteReg(name string, v uint16) error {
	for i, rg := range c.regs {
		if rg.Name != name {
			continue
		}
		var s string
		if rg.Bits == 8 {
			s = fmt.Sprintf("%02x", byte(v))
		} else {
			s = fmt.Sprintf("%02x%02x", byte(v), byte(v>>8))
		}
		return ok(c.Cmd(fmt.Sprintf("P%x=%s", i, s)))
	}
	return fmt.Errorf("gdbstub: no register %q", name)
}

// ReadMem reads n bytes (debugger access: no soft-switch side effects).
func (c *Client) ReadMem(addr uint16, n int) ([]byte, error) {
	var out []byte
	for n > 0 {
		k := min(n, 0x400)
		r, err := c.Cmd(fmt.Sprintf("m%x,%x", addr, k))
		if err != nil {
			return nil, err
		}
		b, err := hex.DecodeString(r)
		if err != nil || len(b) != k {
			return nil, fmt.Errorf("gdbstub: m reply %q", r)
		}
		out = append(out, b...)
		addr += uint16(k)
		n -= k
	}
	return out, nil
}

// WriteMem writes bytes.
func (c *Client) WriteMem(addr uint16, data []byte) error {
	for len(data) > 0 {
		k := min(len(data), 0x400)
		if err := ok(c.Cmd(fmt.Sprintf("M%x,%x:%s", addr, k, hex.EncodeToString(data[:k])))); err != nil {
			return err
		}
		addr += uint16(k)
		data = data[k:]
	}
	return nil
}

// Watch kinds for SetWatch.
const (
	WatchWrite  = 2
	WatchRead   = 3
	WatchAccess = 4
)

// SetBreak / ClearBreak manage execution breakpoints.
func (c *Client) SetBreak(addr uint16) error   { return ok(c.Cmd(fmt.Sprintf("Z0,%x,1", addr))) }
func (c *Client) ClearBreak(addr uint16) error { return ok(c.Cmd(fmt.Sprintf("z0,%x,1", addr))) }

// SetWatch / ClearWatch manage watchpoints (kind WatchWrite/Read/Access).
func (c *Client) SetWatch(kind int, addr uint16, n int) error {
	return ok(c.Cmd(fmt.Sprintf("Z%d,%x,%x", kind, addr, n)))
}
func (c *Client) ClearWatch(kind int, addr uint16, n int) error {
	return ok(c.Cmd(fmt.Sprintf("z%d,%x,%x", kind, addr, n)))
}

// ParseStop decodes a T/S stop reply.
func ParseStop(r string) (*Stop, error) {
	if len(r) < 3 || (r[0] != 'T' && r[0] != 'S') {
		return nil, fmt.Errorf("gdbstub: not a stop reply: %q", r)
	}
	sig, err := strconv.ParseUint(r[1:3], 16, 8)
	if err != nil {
		return nil, fmt.Errorf("gdbstub: stop reply %q", r)
	}
	st := &Stop{Signal: int(sig), Raw: r}
	for _, kv := range strings.Split(r[3:], ";") {
		k, v, found := strings.Cut(kv, ":")
		if !found {
			continue
		}
		switch k {
		case "watch", "rwatch", "awatch":
			a, _ := strconv.ParseUint(v, 16, 16)
			st.WatchKind, st.WatchAddr = k, uint16(a)
		case "04", "05": // sp, pc (little-endian hex)
			b, err := hex.DecodeString(v)
			if err != nil || len(b) != 2 {
				continue
			}
			x := uint16(b[0]) | uint16(b[1])<<8
			if k == "04" {
				st.SP = x
			} else {
				st.PC = x
			}
		}
	}
	return st, nil
}

// Step executes one instruction.
func (c *Client) Step() (*Stop, error) {
	r, err := c.Cmd("s")
	if err != nil {
		return nil, err
	}
	return ParseStop(r)
}

// ErrTimeout is returned by Continue when it had to halt the target.
var ErrTimeout = errors.New("timeout: target halted")

// Continue resumes until a breakpoint/watchpoint stops the CPU or timeout
// passes; then it sends ^C and returns the halt's stop reply with
// ErrTimeout.
func (c *Client) Continue(timeout time.Duration) (*Stop, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.conn.SetWriteDeadline(time.Now().Add(c.Timeout))
	if _, err := c.conn.Write(frame("c")); err != nil {
		return nil, err
	}
	c.running = true
	defer func() { c.running = false }()
	r, err := c.read(time.Now().Add(timeout))
	if err == nil {
		return ParseStop(r)
	}
	var ne net.Error
	if !errors.As(err, &ne) || !ne.Timeout() {
		return nil, err
	}
	c.conn.SetWriteDeadline(time.Now().Add(c.Timeout))
	if _, err := c.conn.Write([]byte{0x03}); err != nil {
		return nil, err
	}
	r, err = c.read(time.Now().Add(c.Timeout))
	if err != nil {
		return nil, fmt.Errorf("gdbstub: no stop after halt: %w", err)
	}
	st, err := ParseStop(r)
	if err != nil {
		return nil, err
	}
	return st, ErrTimeout
}
