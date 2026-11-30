package target

import (
	"context"
	"os"
)

// Physical is the real Apple IIe. Until the resident management program
// (docs/architecture/serial-protocol.md) and the capture pipeline exist, it
// reports what hardware is attached and refuses every operation, so agents
// never mistake a plan for a capability.
type Physical struct {
	SerialDev string // e.g. /dev/ttyUSB0 (FTDI -> Super Serial Card)
	VideoDev  string // e.g. /dev/video0 (UVC capture of A2FPGA HDMI)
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
	s := Status{Target: "physical", Kind: "physical", Facts: map[string]any{
		"serial_device": p.SerialDev, "serial_present": exists(p.SerialDev),
		"video_device": p.VideoDev, "video_present": exists(p.VideoDev),
		"machine": "Apple IIe Rev B (planned), 65C02, RAMWorks IIII 4 MiB, ROMXe"}}
	s.Detail = "hardware not commissioned: no resident monitor, no capture pipeline (all operations unsupported)"
	return s
}

func (p *Physical) Capabilities() map[Capability]CapInfo {
	c := map[Capability]CapInfo{}
	for _, k := range AllCapabilities {
		c[k] = CapInfo{Note: "requires the resident 65C02 monitor over the SSC (not yet written)"}
	}
	c[CapScreenshot] = CapInfo{Note: "requires the V4L2/UVC capture pipeline for A2FPGA HDMI (not yet written)"}
	c[CapScreenText] = CapInfo{Note: "requires capture + scaling calibration (not yet written)"}
	c[CapDiskMount] = CapInfo{Note: "requires FujiNet mount coordination (designed, not implemented)"}
	c[CapPowerCycle] = CapInfo{Note: "no remote power/reset hardware fitted"}
	c[CapFirmwareFlash] = CapInfo{Note: "refused by policy: firmware is only ever flashed manually by the owner"}
	c[CapCaptureAudio] = CapInfo{Note: "no audio capture hardware"}
	c[CapRecordVideo] = CapInfo{Note: "requires the capture pipeline"}
	return c
}

func (p *Physical) Execute(context.Context, ExecRequest) (*ExecResult, error) {
	return nil, Unsupported(p, CapExecute)
}
func (p *Physical) ReadMemory(context.Context, uint16, int) ([]byte, error) {
	return nil, Unsupported(p, CapReadMemory)
}
func (p *Physical) WriteMemory(context.Context, uint16, []byte, bool) error {
	return Unsupported(p, CapWriteMemory)
}
func (p *Physical) Reset(context.Context) error { return Unsupported(p, CapReset) }
func (p *Physical) Screenshot(context.Context) ([]byte, error) {
	return nil, Unsupported(p, CapScreenshot)
}
