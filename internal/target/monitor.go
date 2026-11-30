package target

import (
	"context"
	"fmt"

	"apple2-lab/internal/a2mon"
)

// Regs are 6502 registers for Call.
type Regs = a2mon.Regs

// Caller is implemented by targets that can run code at an address and
// return the registers (A2MON CALL).
type Caller interface {
	Call(ctx context.Context, addr uint16, in Regs) (Regs, error)
}

// CapCall is the capability name for Caller.
const CapCall Capability = "call"

func init() {
	// Keep CapCall next to execute in listings.
	out := []Capability{}
	for _, c := range AllCapabilities {
		out = append(out, c)
		if c == CapExecute {
			out = append(out, CapCall)
		}
	}
	AllCapabilities = out
}

// monitorOps implements memory and call operations over an A2MON link.
// The read policy matches the write policy: $C000-$CFFF is refused for
// reads too (reads there have side effects), the monitor enforces it again.
type monitorOps struct {
	c *a2mon.Client
}

func (m monitorOps) read(addr uint16, n int) ([]byte, error) {
	if n <= 0 || int(addr)+n > 0x10000 {
		return nil, fmt.Errorf("bad range $%04X+%d", addr, n)
	}
	if int(addr) <= IOEnd && int(addr)+n-1 >= IOStart {
		return nil, fmt.Errorf("read $%04X+%d touches $C000-$CFFF: reads there have side effects", addr, n)
	}
	return m.c.Peek(addr, n, false)
}

func (m monitorOps) write(addr uint16, data []byte, allowIO bool) error {
	if err := CheckWrite(addr, len(data), allowIO); err != nil {
		return err
	}
	return m.c.Poke(addr, data, allowIO)
}

func (m monitorOps) call(addr uint16, in Regs) (Regs, error) {
	if int(addr) >= IOStart && int(addr) <= IOEnd {
		return Regs{}, fmt.Errorf("refusing to CALL into $C000-$CFFF ($%04X)", addr)
	}
	return m.c.Call(addr, in)
}
