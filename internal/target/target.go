// Package target abstracts the machines apple2-mcp can drive: the MAME
// emulator, the physical Apple IIe, and a mock used in unit tests.
//
// Capabilities are explicit. An operation a target cannot perform returns
// an error wrapping ErrUnsupported with the reason, rather than pretending
// to work. The MCP layer never talks to serial ports or MAME directly.
package target

import (
	"context"
	"errors"
	"fmt"

	"apple2-lab/internal/bench"
)

// Capability names (stable: they appear in MCP responses).
type Capability string

const (
	CapExecute       Capability = "execute"        // boot an image and observe the result
	CapScreenshot    Capability = "screenshot"     // PNG of the display
	CapScreenText    Capability = "screen_text"    // exact text of the display
	CapReadMemory    Capability = "read_memory"    // CPU address space reads
	CapWriteMemory   Capability = "write_memory"   // CPU address space writes
	CapReset         Capability = "reset"          // warm/cold reset
	CapRegisters     Capability = "registers"      // CPU register snapshot
	CapBreakpoint    Capability = "breakpoint"     // debugger breakpoints
	CapStep          Capability = "step"           // single-step
	CapSerialConsole Capability = "serial_console" // SSC management link
	CapDiskMount     Capability = "disk_mount"     // swap mounted images
	CapPowerCycle    Capability = "power_cycle"    // remote power
	CapFirmwareFlash Capability = "firmware_flash" // never automated
	CapCaptureAudio  Capability = "capture_audio"
	CapRecordVideo   Capability = "record_video"
)

// AllCapabilities lists every capability in display order.
var AllCapabilities = []Capability{CapExecute, CapScreenshot, CapScreenText, CapReadMemory,
	CapWriteMemory, CapReset, CapRegisters, CapBreakpoint, CapStep, CapSerialConsole,
	CapDiskMount, CapPowerCycle, CapFirmwareFlash, CapCaptureAudio, CapRecordVideo}

// CapInfo says whether, and with what semantics, a capability exists.
type CapInfo struct {
	Supported bool   `json:"supported"`
	Note      string `json:"note,omitempty"`
}

// Status is a point-in-time health report.
type Status struct {
	Target    string         `json:"target"`
	Kind      string         `json:"kind"`
	Available bool           `json:"available"`
	Detail    string         `json:"detail,omitempty"`
	Facts     map[string]any `json:"facts,omitempty"`
}

// MemRange is an address range to capture.
type MemRange struct {
	Addr uint16 `json:"addr"`
	Len  int    `json:"len"`
}

// ExecRequest boots Image and observes the machine after Frames.
type ExecRequest struct {
	Image   string     // ProDOS image path
	Frames  int        // 60 per emulated second
	Keys    string     // typed after KeyDelay frames
	KeyWait int        // frames before typing (0 = harness default)
	CapsOff bool       // release Caps Lock first
	Capture []MemRange // memory captured at the end
}

// ExecResult is what an agent gets back.
type ExecResult struct {
	Screen     []string          `json:"screen"`
	Columns    int               `json:"columns"`
	Mailbox    *bench.Mailbox    `json:"mailbox,omitempty"`
	Switches   map[string]bool   `json:"switches"`
	PC         int               `json:"pc"`
	EmuSeconds float64           `json:"emu_seconds"`
	Memory     map[string]string `json:"memory,omitempty"` // "$0300" -> hex
	PNG        []byte            `json:"-"`
	OutDir     string            `json:"out_dir,omitempty"`
}

// Target is one controllable machine.
type Target interface {
	Name() string
	Kind() string
	Status(ctx context.Context) Status
	Capabilities() map[Capability]CapInfo
	Execute(ctx context.Context, req ExecRequest) (*ExecResult, error)
	ReadMemory(ctx context.Context, addr uint16, n int) ([]byte, error)
	WriteMemory(ctx context.Context, addr uint16, data []byte, allowIO bool) error
	Reset(ctx context.Context) error
	Screenshot(ctx context.Context) ([]byte, error)
}

// ErrUnsupported marks operations a target does not provide.
var ErrUnsupported = errors.New("unsupported")

// Unsupported builds the standard error for capability c on t.
func Unsupported(t Target, c Capability) error {
	note := t.Capabilities()[c].Note
	return fmt.Errorf("%w: %s is not available on target %q: %s", ErrUnsupported, c, t.Name(), note)
}

// IO range: $C000-$CFFF holds soft switches (including ROM/LC/aux banking),
// slot I/O ($C080-$C0FF: SSC ACIA, Mockingboard is $Cn00 slot space,
// RAMWorks bank register $C073), and slot/expansion ROM windows. A stray
// write there can switch the CPU's view of memory mid-instruction stream,
// start disk motors or change serial settings.
const (
	IOStart = 0xC000
	IOEnd   = 0xCFFF
)

// CheckWrite enforces the memory-write policy shared by all targets.
func CheckWrite(addr uint16, n int, allowIO bool) error {
	if n <= 0 || n > 0x10000 {
		return fmt.Errorf("bad length %d", n)
	}
	end := int(addr) + n - 1
	if end > 0xFFFF {
		return fmt.Errorf("write $%04X+%d wraps past $FFFF", addr, n)
	}
	if !allowIO && int(addr) <= IOEnd && end >= IOStart {
		return fmt.Errorf("write $%04X-$%04X overlaps the I/O and soft-switch page $C000-$CFFF; "+
			"pass allow_io=true only if you mean to touch soft switches or card registers", addr, end)
	}
	return nil
}
