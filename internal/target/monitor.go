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

// Monitor is implemented by targets driven through A2MON (foreground
// build): ProDOS MLI pass-through and booting a slot.
type Monitor interface {
	MLI(ctx context.Context, call byte, parm []byte) (mliErr byte, out []byte, err error)
	Boot(ctx context.Context, slot int) error
	// AuxRead/AuxWrite access auxiliary memory ($0200-$BFFF) in a RamWorks
	// bank; bank 0 is selected afterwards.
	AuxRead(ctx context.Context, bank byte, addr uint16, n int) ([]byte, error)
	AuxWrite(ctx context.Context, bank byte, addr uint16, data []byte) error
	// Fault reads the resident monitor's last fault record; Resume
	// releases a machine parked after a fault (a2mon.ResumeWarm or
	// a2mon.ResumeJump to addr). Resident monitor (A2MONR) only.
	Fault(ctx context.Context) (*a2mon.FaultRecord, error)
	Resume(ctx context.Context, mode int, addr uint16) error
}

func (m monitorOps) mli(call byte, parm []byte) (byte, []byte, error) {
	return m.c.MLI(call, parm)
}

func (m monitorOps) boot(slot int) error { return m.c.Boot(slot) }

func (l *Live) MLI(ctx context.Context, call byte, parm []byte) (byte, []byte, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return 0, nil, err
	}
	return m.mli(call, parm)
}

// Boot reboots the session's machine from slot; the a2mon image autostarts
// the monitor again, so the session stays usable.
func (l *Live) Boot(ctx context.Context, slot int) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return err
	}
	return m.boot(slot)
}

func (p *Physical) connectFull() (monitorOps, error) {
	if len(p.DisklessHead) != 0 {
		return monitorOps{}, fmt.Errorf("%w: this command needs a ProDOS A2MON build", ErrUnsupported)
	}
	return p.connect()
}

func (p *Physical) MLI(_ context.Context, call byte, parm []byte) (byte, []byte, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connectFull()
	if err != nil {
		return 0, nil, err
	}
	return m.mli(call, parm)
}

// Boot hands the real machine to a slot's boot ROM. The monitor link is
// gone until whatever boots starts A2MON again.
func (p *Physical) Boot(_ context.Context, slot int) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connectFull()
	if err != nil {
		return err
	}
	return m.boot(slot)
}

func (l *Live) AuxRead(ctx context.Context, bank byte, addr uint16, n int) ([]byte, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return nil, err
	}
	return m.c.AuxRead(bank, addr, n)
}

func (l *Live) AuxWrite(ctx context.Context, bank byte, addr uint16, data []byte) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return err
	}
	return m.c.AuxWrite(bank, addr, data)
}

func (p *Physical) AuxRead(_ context.Context, bank byte, addr uint16, n int) ([]byte, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connectFull()
	if err != nil {
		return nil, err
	}
	return m.c.AuxRead(bank, addr, n)
}

func (p *Physical) AuxWrite(_ context.Context, bank byte, addr uint16, data []byte) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connectFull()
	if err != nil {
		return err
	}
	return m.c.AuxWrite(bank, addr, data)
}

func (l *Live) Fault(ctx context.Context) (*a2mon.FaultRecord, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return nil, err
	}
	return m.c.Fault()
}

func (l *Live) Resume(ctx context.Context, mode int, addr uint16) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return err
	}
	return m.c.Resume(mode, addr)
}

func (p *Physical) Fault(_ context.Context) (*a2mon.FaultRecord, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connectFull()
	if err != nil {
		return nil, err
	}
	return m.c.Fault()
}

func (p *Physical) Resume(_ context.Context, mode int, addr uint16) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connectFull()
	if err != nil {
		return err
	}
	return m.c.Resume(mode, addr)
}
