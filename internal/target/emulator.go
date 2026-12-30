package target

import (
	"context"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"sync"

	"apple2-lab/internal/emu"
)

// Emulator drives MAME in batch sessions: each Execute is a cold boot of
// a scratch copy of the image, run for N frames, then observed. There is no
// persistent session yet, so live memory writes, reset and debugging are
// reported unsupported rather than faked. Memory reads serve the snapshot
// captured at the end of the most recent Execute.
type Emulator struct {
	Root    string
	Profile string

	mu   sync.Mutex
	last *ExecResult
	mem  map[uint16][]byte
}

func emulatorSessionDir(root, mode string) (string, error) {
	base := filepath.Join(root, "build", "mcp", mode)
	if err := os.MkdirAll(base, 0o755); err != nil {
		return "", err
	}
	return os.MkdirTemp(base, "run-")
}

func (e *Emulator) Name() string { return "emulator" }
func (e *Emulator) Kind() string { return "emulator" }

func (e *Emulator) Status(context.Context) Status {
	s := Status{Target: "emulator", Kind: "emulator", Facts: map[string]any{
		"engine": "MAME 0.285 (container apple2-lab:dev)", "machine": "apple2ee",
		"profile": e.profile(), "mode": "batch (cold boot per execute)"}}
	switch {
	case !emu.ROMsInstalled(e.Root):
		s.Detail = emu.ErrNoROMs.Error()
	default:
		s.Available = true
		s.Detail = "ready"
	}
	e.mu.Lock()
	if e.last != nil {
		s.Facts["last_out_dir"] = e.last.OutDir
	}
	e.mu.Unlock()
	return s
}

func (e *Emulator) profile() string {
	if e.Profile == "" {
		return "target"
	}
	return e.Profile
}

func (e *Emulator) Capabilities() map[Capability]CapInfo {
	no := func(n string) CapInfo { return CapInfo{Note: n} }
	return map[Capability]CapInfo{
		CapExecute:       {Supported: true, Note: "cold-boots a scratch copy of a ProDOS image; the image is never modified"},
		CapScreenshot:    {Supported: true, Note: "560x192 PNG from the last execute"},
		CapScreenText:    {Supported: true, Note: "exact 40/80-column text decoded with the video ROM glyphs"},
		CapReadMemory:    {Supported: true, Note: "post-run snapshot of ranges captured by the last execute (default $0300-$037F)"},
		CapWriteMemory:   no("batch sessions have no live memory; build the data into the image instead"),
		CapReset:         no("every execute is already a cold boot"),
		CapRegisters:     {Supported: true, Note: "PC only, at end of run"},
		CapBreakpoint:    no("needs a persistent MAME session (planned)"),
		CapStep:          no("needs a persistent MAME session (planned)"),
		CapSerialConsole: no("SSC ROM not dumped yet; romdump-test profile only"),
		CapDiskMount:     no("one image per execute"),
		CapPowerCycle:    no("not meaningful for batch sessions"),
		CapFirmwareFlash: no("never automated"),
		CapCaptureAudio:  no("sound disabled in headless runs"),
		CapRecordVideo:   no("not implemented"),
	}
}

func (e *Emulator) Execute(ctx context.Context, req ExecRequest) (*ExecResult, error) {
	if req.Frames <= 0 {
		req.Frames = 600
	}
	if req.Frames > 60*600 {
		return nil, fmt.Errorf("frames %d exceeds the 10-minute emulated limit", req.Frames)
	}
	if len(req.Capture) == 0 {
		req.Capture = []MemRange{{Addr: 0x0300, Len: 0x80}}
	}
	var dumps []string
	for _, r := range req.Capture {
		if r.Len <= 0 || int(r.Addr)+r.Len > 0x10000 {
			return nil, fmt.Errorf("bad capture range $%04X+%d", r.Addr, r.Len)
		}
		if int(r.Addr) <= IOEnd && int(r.Addr)+r.Len-1 >= IOStart {
			return nil, fmt.Errorf("capture $%04X+%d touches $C000-$CFFF: reading I/O has side effects", r.Addr, r.Len)
		}
		dumps = append(dumps, fmt.Sprintf("%04x:%x", r.Addr, r.Len))
	}
	out, err := emulatorSessionDir(e.Root, "emulator")
	if err != nil {
		return nil, err
	}

	var env []string
	if req.CapsOff {
		env = append(env, "A2_CAPS=off")
	}
	if req.KeyWait > 0 {
		env = append(env, fmt.Sprintf("A2_KEY_DELAY=%d", req.KeyWait))
	}
	r, err := emu.Run(ctx, emu.Options{Root: e.Root, Image: req.Image, OutDir: out, Profile: e.profile(),
		Frames: req.Frames, Keys: req.Keys, MemDump: strings.Join(dumps, ","), Env: env})
	if err != nil {
		return nil, err
	}
	res := &ExecResult{Screen: r.Screen, Columns: 40, Mailbox: r.Mailbox, Switches: r.Switches, PC: r.PC,
		EmuSeconds: r.EmuTime, Memory: map[string]string{}, OutDir: out}
	if r.Switches["80col"] {
		res.Columns = 80
	}
	if len(res.Screen) == 0 {
		res.Screen = r.Text40
	}
	mem := map[uint16][]byte{}
	for _, c := range req.Capture {
		b, err := os.ReadFile(filepath.Join(out, fmt.Sprintf("mem_%04x.bin", c.Addr)))
		if err == nil {
			mem[c.Addr] = b
			res.Memory[fmt.Sprintf("$%04X", c.Addr)] = hex.EncodeToString(b)
		}
	}
	if r.Screenshot != "" {
		res.PNG, _ = os.ReadFile(r.Screenshot)
	}
	e.mu.Lock()
	e.last, e.mem = res, mem
	e.mu.Unlock()
	return res, nil
}

func (e *Emulator) ReadMemory(_ context.Context, addr uint16, n int) ([]byte, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.last == nil {
		return nil, fmt.Errorf("no execute has run yet: memory reads serve the post-run snapshot")
	}
	for start, b := range e.mem {
		if addr >= start && int(addr)+n <= int(start)+len(b) {
			off := int(addr - start)
			return append([]byte(nil), b[off:off+n]...), nil
		}
	}
	return nil, fmt.Errorf("$%04X+%d was not captured by the last execute; pass it in capture", addr, n)
}

func (e *Emulator) WriteMemory(context.Context, uint16, []byte, bool) error {
	return Unsupported(e, CapWriteMemory)
}

func (e *Emulator) Reset(context.Context) error { return Unsupported(e, CapReset) }

func (e *Emulator) Screenshot(context.Context) ([]byte, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.last == nil || len(e.last.PNG) == 0 {
		return nil, fmt.Errorf("no screenshot yet: run apple2_execute first")
	}
	return e.last.PNG, nil
}
