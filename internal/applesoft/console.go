// Package applesoft uploads raw binaries using the ROM BASIC immediate
// prompt. The SSC firmware's high-bit text encoding ends at this layer.
package applesoft

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"io"
	"strconv"
	"strings"
	"time"

	"apple2-lab/internal/serialtrace"
)

const (
	DefaultPace = 60 * time.Millisecond
	EntryBytes  = 32 // immutable prefix to check before re-entering an installed image
	prompt      = "\r\n]"
	maxResponse = 1024
	batchSize   = 6
)

type Console struct {
	port  io.Writer
	r     *bufio.Reader
	Pace  time.Duration
	Trace *serialtrace.Trace
}

func New(rw io.ReadWriter, pace time.Duration) *Console {
	return &Console{port: rw, r: bufio.NewReader(rw), Pace: pace}
}

func (c *Console) send(line string) error {
	wire := []byte(line + "\r")
	if c.Pace == 0 {
		n, err := c.port.Write(wire)
		if err == nil && n != len(wire) {
			return io.ErrShortWrite
		}
		return err
	}
	for i := range wire {
		n, err := c.port.Write(wire[i : i+1])
		if err != nil {
			return err
		}
		if n != 1 {
			return io.ErrShortWrite
		}
		if i+1 < len(wire) {
			time.Sleep(c.Pace)
		}
	}
	return nil
}

// exchange bounds each response. The underlying serial reader must have
// a finite read timeout, including when no bytes arrive.
func (c *Console) exchange(line, terminator string) (out string, failure error) {
	if c.Trace != nil {
		c.Trace.Emit(serialtrace.Event{Kind: "operation", Mode: "basic", Operation: "BASIC >", Text: line})
		defer func() {
			if failure != nil {
				c.Trace.Emit(serialtrace.Event{Kind: "operation", Mode: "basic", Operation: "BASIC", Result: "error", Text: failure.Error()})
			} else if out != "" {
				c.Trace.Emit(serialtrace.Event{Kind: "apple", Mode: "basic", Text: out})
			}
		}()
	}
	if err := c.send(line); err != nil {
		return "", err
	}
	var received []byte
	deadline := time.Now().Add(4 * time.Second)
	for len(received) < maxResponse && time.Now().Before(deadline) {
		b, err := c.r.ReadByte()
		if err != nil {
			if errors.Is(err, io.ErrNoProgress) {
				break
			}
			return "", err
		}
		received = append(received, b&0x7f)
		if !bytes.HasSuffix(received, []byte(terminator)) {
			continue
		}
		// The first prompt can already be queued when the port opens.
		// Ignore a prompt by itself while waiting for this command's echo.
		text := strings.TrimLeft(string(received), "\r\n]")
		if text == "" {
			received = received[:0]
			continue
		}
		if !strings.HasPrefix(text, line+"\r\n") {
			return "", fmt.Errorf("Applesoft echo mismatch for %q: received %q", line, text)
		}
		if terminator == "\r\n" {
			return "", nil
		}
		output := strings.TrimSuffix(strings.TrimPrefix(text, line+"\r\n"), "]")
		output = strings.TrimSpace(output)
		if strings.HasPrefix(output, "?") {
			return "", fmt.Errorf("Applesoft rejected %q: %s", line, output)
		}
		return output, nil
	}
	return "", fmt.Errorf("Applesoft response incomplete for %q: received %q", line, received)
}

// AwaitPrompt observes the serial stream without sending bytes. Use it
// after disconnecting a foreground monitor and waiting for its watchdog.
func (c *Console) AwaitPrompt(timeout time.Duration) (failure error) {
	start := time.Now()
	defer func() {
		result := "ok"
		if failure != nil {
			result = "error"
		}
		c.Trace.Emit(serialtrace.Event{Kind: "recovery", Mode: "basic", Operation: "Watchdog return", Result: result, Duration: time.Since(start)})
	}()
	var tail uint32
	for time.Since(start) < timeout {
		b, err := c.r.ReadByte()
		if errors.Is(err, io.ErrNoProgress) {
			continue
		}
		if err != nil {
			return err
		}
		tail = (tail<<8 | uint32(b&0x7f)) & 0xffffff
		if tail == 0x0d0a5d {
			c.Trace.Emit(serialtrace.Event{Kind: "apple", Mode: "basic", Text: "]"})
			return nil
		}
	}
	return errors.New("Applesoft prompt timed out")
}

// Line sends an immediate command and requires its exact echo and next prompt.
func (c *Console) Line(line string) (string, error) {
	return c.exchange(line, prompt)
}

// Enter starts a foreground program through CALL and returns once Applesoft
// has echoed the command. The program may own the serial stream after this.
func (c *Console) Enter(addr uint16) error {
	_, err := c.exchange(fmt.Sprintf("CALL %d", addr), "\r\n")
	return err
}

func byteList(s string, n int) ([]byte, error) {
	fields := strings.Split(strings.TrimSuffix(s, ","), ",")
	if len(fields) != n {
		return nil, fmt.Errorf("expected %d Applesoft values, received %q", n, s)
	}
	data := make([]byte, n)
	for i, field := range fields {
		b, err := strconv.ParseUint(strings.TrimSpace(field), 10, 8)
		if err != nil {
			return nil, fmt.Errorf("invalid Applesoft byte %q: %w", field, err)
		}
		data[i] = byte(b)
	}
	return data, nil
}

// FreeRange reports the current end of BASIC variables/arrays and the
// start of the string heap. Both can move once BASIC allocates again.
func (c *Console) FreeRange() (int, int, error) {
	s, err := c.Line(`PRINT PEEK(109);",";PEEK(110);",";PEEK(111);",";PEEK(112)`)
	if err != nil {
		return 0, 0, err
	}
	b, err := byteList(s, 4)
	if err != nil {
		return 0, 0, err
	}
	return int(b[0]) | int(b[1])<<8, int(b[2]) | int(b[3])<<8, nil
}

// Peek reads main-memory bytes in batches. The direct-mode FOR loop uses
// Applesoft variable I.
func (c *Console) Peek(addr uint16, n int) ([]byte, error) {
	if n < 0 || n > 0x10000-int(addr) {
		return nil, errors.New("Applesoft PEEK range wraps")
	}
	data := make([]byte, 0, n)
	for len(data) < n {
		start := int(addr) + len(data)
		count := min(32, n-len(data))
		s, err := c.Line(fmt.Sprintf(`FOR I=%d TO %d:PRINT PEEK(I);",";:NEXT:PRINT`, start, start+count-1))
		if err != nil {
			return nil, err
		}
		b, err := byteList(s, count)
		if err != nil {
			return nil, err
		}
		data = append(data, b...)
	}
	return data, nil
}

// Upload writes a binary into main RAM and checks every byte by PEEK.
func (c *Console) Upload(addr uint16, data []byte) error {
	if addr < 0x0200 || len(data) == 0 || len(data) > 0xc000-int(addr) {
		return errors.New("upload must fit in $0200-$BFFF main RAM")
	}
	c.Trace.Emit(serialtrace.Event{Kind: "operation", Mode: "basic", Operation: "Upload", Address: fmt.Sprintf("$%04X", addr), N: len(data)})
	for offset := 0; offset < len(data); offset += batchSize {
		var commands []string
		for i, b := range data[offset:min(offset+batchSize, len(data))] {
			commands = append(commands, fmt.Sprintf("POKE %d,%d", int(addr)+offset+i, b))
		}
		line := strings.Join(commands, ":")
		out, err := c.Line(line)
		if err != nil {
			return fmt.Errorf("upload at $%04X: %w", int(addr)+offset, err)
		}
		if out != "" {
			return fmt.Errorf("upload at $%04X: unexpected response %q", int(addr)+offset, out)
		}
		c.Trace.Emit(serialtrace.Event{Kind: "progress", Mode: "basic", Operation: "Upload", Address: fmt.Sprintf("$%04X", addr), N: min(offset+batchSize, len(data)), Total: len(data)})
	}
	return c.Verify(addr, data)
}

// Verify compares bytes in RAM against the supplied image or its prefix.
func (c *Console) Verify(addr uint16, data []byte) (failure error) {
	if c.Trace != nil {
		event := serialtrace.Event{Kind: "operation", Mode: "basic", Operation: "Verify RAM", Address: fmt.Sprintf("$%04X", addr), N: len(data)}
		c.Trace.Emit(event)
		defer func() {
			event.Result = "ok"
			if failure != nil {
				event.Result, event.Text = "error", failure.Error()
			}
			c.Trace.Emit(event)
		}()
	}
	readback, err := c.Peek(addr, len(data))
	if err != nil {
		return fmt.Errorf("read back RAM: %w", err)
	}
	for i, b := range data {
		if readback[i] != b {
			return fmt.Errorf("verify $%04X: wrote $%02X, read $%02X", int(addr)+i, b, readback[i])
		}
	}
	return nil
}
