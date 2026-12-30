package target

import (
	"context"
	"errors"
	"fmt"
	"os"
	"sync"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/applesoft"
	"apple2-lab/internal/serialtrace"
)

// Physical is the real Apple IIe. Memory and call operations go through
// A2MON over the Super Serial Card; they are reported supported only once
// the monitor has actually answered (the connection is attempted on first
// use when the serial device exists). Screenshots need the UVC capture
// pipeline, which does not exist yet.
type Physical struct {
	SerialDev string // e.g. /dev/ttyUSB0 (FTDI -> Super Serial Card)
	VideoDev  string // e.g. /dev/video0 (UVC capture of A2FPGA HDMI)
	Baud      int    // default 9600

	// With a pre-uploaded diskless image, enter and exit for each operation.
	// Verify the immutable executable prefix before issuing Applesoft CALL.
	DisklessHead  []byte
	ApplesoftPace time.Duration
	Trace         *serialtrace.Trace

	mu     sync.Mutex
	port   serial.Port
	client *a2mon.Client
	hello  *a2mon.Hello
	err    error
}

func (p *Physical) Name() string { return "physical" }
func (p *Physical) Kind() string { return "physical" }

func exists(path string) bool {
	if path == "" {
		return false
	}
	_, err := os.Stat(path)
	return err == nil
}

func (p *Physical) Status(context.Context) Status {
	p.mu.Lock()
	defer p.mu.Unlock()
	s := Status{Target: "physical", Kind: "physical", Facts: map[string]any{
		"serial_device": p.SerialDev, "serial_present": exists(p.SerialDev),
		"video_device": p.VideoDev, "video_present": exists(p.VideoDev),
		"diskless_bootstrap": len(p.DisklessHead) > 0}}
	switch {
	case p.err != nil:
		s.Detail = "last physical A2MON operation failed: " + p.err.Error()
	case p.client != nil:
		s.Available, s.Detail = true, "A2MON connected"
	case len(p.DisklessHead) > 0 && p.hello != nil && exists(p.SerialDev):
		s.Available, s.Detail = true, "diskless A2MON verified; enters via Applesoft per operation"
	case exists(p.SerialDev):
		s.Detail = "serial device present; A2MON not contacted yet (memory/call operations will try)"
	default:
		s.Detail = "not connected: no serial device"
	}
	if p.hello != nil {
		s.Facts["monitor"] = p.hello
		s.Facts["machine_id"] = p.hello.Machine()
	}
	return s
}

func (p *Physical) Capabilities() map[Capability]CapInfo {
	p.mu.Lock()
	diskless := len(p.DisklessHead) > 0
	connected := p.client != nil || (diskless && p.hello != nil && p.err == nil && exists(p.SerialDev))
	p.mu.Unlock()
	mon := CapInfo{Note: "needs A2MON running on the IIe with the SSC on " + p.SerialDev}
	if diskless {
		mon.Note = "needs the pre-uploaded A2MON image and a routed Applesoft prompt on " + p.SerialDev
	}
	if connected {
		mon = CapInfo{Supported: true, Note: "via A2MON over the Super Serial Card"}
	}
	c := map[Capability]CapInfo{}
	for _, k := range AllCapabilities {
		c[k] = CapInfo{Note: "not implemented for the physical machine"}
	}
	c[CapReadMemory], c[CapWriteMemory], c[CapCall], c[CapSerialConsole] = mon, mon, mon, mon
	if diskless {
		c[CapSerialConsole] = CapInfo{Note: "use a2upload on the serial device when MCP has returned to Applesoft"}
	}
	c[CapExecute] = CapInfo{Note: "booting images needs FujiNet/A2retroNET mount control (designed, not implemented)"}
	c[CapScreenshot] = CapInfo{Note: "requires the V4L2/UVC capture pipeline for A2FPGA HDMI (not yet written)"}
	c[CapScreenText] = CapInfo{Note: "requires capture + scaling calibration (not yet written)"}
	c[CapDiskMount] = CapInfo{Note: "requires FujiNet mount coordination (designed, not implemented)"}
	c[CapReset] = CapInfo{Note: "no remote reset line fitted"}
	c[CapPowerCycle] = CapInfo{Note: "no remote power/reset hardware fitted"}
	c[CapFirmwareFlash] = CapInfo{Note: "refused by policy: firmware is only ever flashed manually by the owner"}
	c[CapCaptureAudio] = CapInfo{Note: "no audio capture hardware"}
	c[CapRecordVideo] = CapInfo{Note: "requires the capture pipeline"}
	return c
}

func (p *Physical) connect() (monitorOps, error) {
	if p.client != nil {
		return monitorOps{c: p.client}, nil
	}
	if !exists(p.SerialDev) {
		return monitorOps{}, fmt.Errorf("%w: serial device %q not present", ErrUnsupported, p.SerialDev)
	}
	baud := p.Baud
	if baud == 0 {
		baud = 9600
	}
	port, err := serial.Open(p.SerialDev, &serial.Mode{BaudRate: baud, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit})
	if err != nil {
		p.err = err
		return monitorOps{}, err
	}
	fail := func(err error) (monitorOps, error) {
		p.Trace.Emit(serialtrace.Event{Kind: "failure", Operation: "Physical connection", Result: "error", Text: err.Error()})
		port.Close()
		p.err = err
		return monitorOps{}, err
	}
	if err := port.SetReadTimeout(100 * time.Millisecond); err != nil {
		return fail(err)
	}
	const disklessLoad = 0x6000
	diskless := len(p.DisklessHead) != 0
	entryStart := time.Now()
	if diskless {
		basic := applesoft.New(p.Trace.Wrap(port, "basic"), p.ApplesoftPace)
		basic.Trace = p.Trace
		if err := basic.Verify(disklessLoad, p.DisklessHead); err != nil {
			return fail(fmt.Errorf("diskless bootstrap needs a routed Applesoft prompt and the matching uploaded image: %w", err))
		}
		if err := basic.Enter(disklessLoad); err != nil {
			return fail(err)
		}
		// The CR/LF is BASIC's input echo. CALL still has to enter the
		// monitor and switch the UART from firmware to polled mode.
		time.Sleep(50 * time.Millisecond)
	}
	c := a2mon.NewObservedClient(p.Trace.Wrap(port, "a2mon"), p.Trace)
	if diskless {
		c.Retries = 1
	}
	h, err := c.Hello()
	if err != nil {
		return fail(fmt.Errorf("no A2MON answer on %s: %w", p.SerialDev, err))
	}
	if diskless && (!h.Diskless || h.Load != disklessLoad) {
		return fail(fmt.Errorf("unexpected diskless monitor HELLO: %+v", h))
	}
	if diskless {
		c.Retries = 4
		p.Trace.Emit(serialtrace.Event{Kind: "session", Mode: "basic", Operation: "Monitor entry", Result: "ok", Duration: time.Since(entryStart)})
	}
	p.port, p.client, p.hello, p.err = port, c, h, nil
	return monitorOps{c: c}, nil
}

// finish returns the diskless port to ROM BASIC, even when a tool command
// received an error. The user can retry from the verified Applesoft prompt.
func (p *Physical) finish(opErr error) error {
	if len(p.DisklessHead) == 0 {
		return opErr
	}
	err := p.client.ExitToApplesoft()
	p.close()
	if err != nil {
		p.err = fmt.Errorf("diskless return to Applesoft unconfirmed: %w", err)
		p.Trace.Emit(serialtrace.Event{Kind: "failure", Operation: "Return to Applesoft", Result: "error", Text: p.err.Error()})
	}
	return errors.Join(opErr, p.err)
}

func (p *Physical) close() {
	if p.port != nil {
		p.port.Close()
	}
	p.port, p.client = nil, nil
}

func (p *Physical) Close() {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.close()
}

func (p *Physical) Execute(context.Context, ExecRequest) (*ExecResult, error) {
	return nil, Unsupported(p, CapExecute)
}

func (p *Physical) ReadMemory(_ context.Context, addr uint16, n int) ([]byte, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connect()
	if err != nil {
		return nil, err
	}
	data, err := m.read(addr, n)
	return data, p.finish(err)
}

func (p *Physical) WriteMemory(_ context.Context, addr uint16, data []byte, allowIO bool) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connect()
	if err != nil {
		return err
	}
	return p.finish(m.write(addr, data, allowIO))
}

func (p *Physical) Call(_ context.Context, addr uint16, in Regs) (Regs, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connect()
	if err != nil {
		return Regs{}, err
	}
	regs, err := m.call(addr, in)
	return regs, p.finish(err)
}

func (p *Physical) Reset(context.Context) error { return Unsupported(p, CapReset) }
func (p *Physical) Screenshot(context.Context) ([]byte, error) {
	return nil, Unsupported(p, CapScreenshot)
}
