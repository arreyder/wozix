package target

import (
	"context"
	"fmt"
	"os"
	"sync"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/a2mon"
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
		"machine": "Apple IIe Rev B (planned), 65C02, RAMWorks IIII 4 MiB, ROMXe"}}
	switch {
	case p.client != nil:
		s.Available, s.Detail = true, "A2MON connected"
		s.Facts["monitor"] = p.hello
		s.Facts["machine_id"] = p.hello.Machine()
	case p.err != nil:
		s.Detail = "last A2MON connect failed: " + p.err.Error()
	case exists(p.SerialDev):
		s.Detail = "serial device present; A2MON not contacted yet (memory/call operations will try)"
	default:
		s.Detail = "not connected: no serial device"
	}
	return s
}

func (p *Physical) Capabilities() map[Capability]CapInfo {
	p.mu.Lock()
	connected := p.client != nil
	p.mu.Unlock()
	mon := CapInfo{Note: "needs A2MON running on the IIe (boot A2MON.SYSTEM) with the SSC on " + p.SerialDev}
	if connected {
		mon = CapInfo{Supported: true, Note: "via A2MON over the Super Serial Card"}
	}
	c := map[Capability]CapInfo{}
	for _, k := range AllCapabilities {
		c[k] = CapInfo{Note: "not implemented for the physical machine"}
	}
	c[CapReadMemory], c[CapWriteMemory], c[CapCall], c[CapSerialConsole] = mon, mon, mon, mon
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
	port.SetReadTimeout(100 * time.Millisecond)
	c := a2mon.NewClient(port)
	c.Timeout = 2 * time.Second
	h, err := c.Hello()
	if err != nil {
		port.Close()
		p.err = fmt.Errorf("no A2MON answer on %s: %w", p.SerialDev, err)
		return monitorOps{}, p.err
	}
	p.port, p.client, p.hello, p.err = port, c, h, nil
	return monitorOps{c: c}, nil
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
	return m.read(addr, n)
}

func (p *Physical) WriteMemory(_ context.Context, addr uint16, data []byte, allowIO bool) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connect()
	if err != nil {
		return err
	}
	return m.write(addr, data, allowIO)
}

func (p *Physical) Call(_ context.Context, addr uint16, in Regs) (Regs, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	m, err := p.connect()
	if err != nil {
		return Regs{}, err
	}
	return m.call(addr, in)
}

func (p *Physical) Reset(context.Context) error { return Unsupported(p, CapReset) }
func (p *Physical) Screenshot(context.Context) ([]byte, error) {
	return nil, Unsupported(p, CapScreenshot)
}
