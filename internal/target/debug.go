package target

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"sync"
	"time"

	"apple2-lab/internal/emu"
	"apple2-lab/internal/gdbrsp"
	"apple2-lab/internal/prof"
)

// Debug is an interactive MAME session driven through MAME's gdbstub:
// breakpoints (optionally conditioned on the bytes at the address, since
// e.g. the ProDOS loader and the program both run at $2000), watchpoints,
// continue with timeout, single-step, registers, memory. The CPU is halted
// at reset when a session starts. One session at a time.
type Debug struct {
	Root string

	mu      sync.Mutex
	cmd     *exec.Cmd
	c       *gdbrsp.Client
	exited  chan error
	name    string
	out     string
	image   string
	opts    DebugOptions
	bps     map[uint16]*Breakpoint
	watches map[string]Watch
}

// Breakpoint stops execution at Addr; with If set, only when memory at
// Addr holds those bytes (other hits are continued transparently).
type Breakpoint struct {
	Addr uint16 `json:"addr"`
	If   []byte `json:"if_bytes,omitempty"`
	Hits int    `json:"hits"`
	Skip int    `json:"skipped"` // hits whose bytes did not match
}

// Watch is a data watchpoint.
type Watch struct {
	Kind string `json:"kind"` // write | read | access
	Addr uint16 `json:"addr"`
	Len  int    `json:"len"`
}

// StopInfo describes where the CPU stopped.
type StopInfo struct {
	Reason    string            `json:"reason"` // reset | breakpoint | watchpoint | step | timeout
	PC        string            `json:"pc"`
	Insn      string            `json:"instruction"`
	Regs      map[string]string `json:"registers"`
	WatchKind string            `json:"watch_kind,omitempty"`
	WatchAddr string            `json:"watch_addr,omitempty"`
	Steps     []string          `json:"steps,omitempty"` // for multi-step: "PC: insn" executed
}

func (d *Debug) Name() string { return "emulator-debug" }
func (d *Debug) Kind() string { return "emulator" }

func (d *Debug) Capabilities() map[Capability]CapInfo {
	no := func(n string) CapInfo { return CapInfo{Note: n} }
	return map[Capability]CapInfo{
		CapExecute:       no("use apple2_debug_start to boot an image halted at reset"),
		CapScreenshot:    no("MAME draws no frames while halted in the debugger; use target 'emulator' or 'emulator-live'"),
		CapScreenText:    no("not implemented for debug sessions (read $0400-$07FF)"),
		CapReadMemory:    {Supported: true, Note: "debugger reads: no soft-switch side effects; sees the CPU's current memory map"},
		CapWriteMemory:   {Supported: true, Note: "debugger writes; $C000-$CFFF needs allow_io"},
		CapReset:         {Supported: true, Note: "restarts the session on the same image, halted at reset; breakpoints are re-armed"},
		CapRegisters:     {Supported: true, Note: "A X Y P SP PC, read and write while halted"},
		CapBreakpoint:    {Supported: true, Note: "execution breakpoints, optional byte condition; watchpoints read/write/access"},
		CapStep:          {Supported: true, Note: "single instruction (an interrupt may be taken: MAME steps into the handler)"},
		CapSerialConsole: no("no serial card in the debug profile"),
		CapDiskMount:     no("not implemented"),
		CapPowerCycle:    no("use reset"),
		CapFirmwareFlash: no("never automated"),
		CapCaptureAudio:  no("sound disabled"),
		CapRecordVideo:   no("not implemented"),
	}
}

func (d *Debug) Status(context.Context) Status {
	d.mu.Lock()
	defer d.mu.Unlock()
	s := Status{Target: d.Name(), Kind: "emulator", Facts: map[string]any{"mode": "MAME gdbstub (halted between commands)"}}
	switch {
	case !emu.ROMsInstalled(d.Root):
		s.Detail = emu.ErrNoROMs.Error()
	case d.c == nil:
		s.Available, s.Detail = true, "no session (apple2_debug_start)"
	default:
		s.Available, s.Detail = true, "session halted"
		s.Facts["image"], s.Facts["out_dir"] = d.image, d.out
		s.Facts["breakpoints"], s.Facts["watchpoints"] = d.bpList(), d.watchList()
	}
	return s
}

func (d *Debug) bpList() []Breakpoint {
	var out []Breakpoint
	for _, b := range d.bps {
		out = append(out, *b)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Addr < out[j].Addr })
	return out
}

func (d *Debug) watchList() []Watch {
	var out []Watch
	for _, w := range d.watches {
		out = append(out, w)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Addr < out[j].Addr })
	return out
}

// DebugOptions are optional session settings.
type DebugOptions struct {
	Speed    int    // run at N x real time while continuing (default 1)
	Keys     string // typed by the harness once KeyDelay frames have run
	KeyDelay int    // frames (default 120)
	CapsOff  bool   // release Caps Lock first (maux, A2osX)
}

// Start boots image (repository path) halted at reset, replacing any session.
func (d *Debug) Start(ctx context.Context, image string, o DebugOptions) (*StopInfo, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.stopLocked()
	d.bps, d.watches = map[uint16]*Breakpoint{}, map[string]Watch{}
	return d.startLocked(ctx, image, o)
}

func (d *Debug) startLocked(ctx context.Context, image string, do DebugOptions) (*StopInfo, error) {
	speed := do.Speed
	if !emu.ROMsInstalled(d.Root) {
		return nil, emu.ErrNoROMs
	}
	if _, err := os.Stat(image); err != nil {
		return nil, fmt.Errorf("image: %w", err)
	}
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return nil, err
	}
	port := ln.Addr().(*net.TCPAddr).Port
	ln.Close()
	if speed <= 0 {
		speed = 1
	}
	out, err := emulatorSessionDir(d.Root, "debug")
	if err != nil {
		return nil, err
	}
	d.image, d.opts = image, do
	d.name = "a2lab-debug-" + filepath.Base(out)
	d.out = out
	env := []string{"A2_LIVE=1"}
	if do.Keys != "" {
		kd := do.KeyDelay
		if kd <= 0 {
			kd = 120
		}
		env = append(env, fmt.Sprintf("A2_KEY_DELAY=%d", kd))
	}
	if do.CapsOff {
		env = append(env, "A2_CAPS=off")
	}
	o := emu.Options{Root: d.Root, Image: image, OutDir: d.out, Frames: 1 << 30, Seconds: 7 * 24 * 3600,
		Network: "host", Name: d.name, Speed: speed, GDBPort: port, Env: env, Keys: do.Keys}
	d.cmd = emu.Command(context.Background(), o, emu.BuildArgs(&o))
	if err := d.cmd.Start(); err != nil {
		return nil, err
	}
	d.exited = make(chan error, 1)
	go func(c *exec.Cmd, ch chan error) { ch <- c.Wait() }(d.cmd, d.exited)
	c, err := gdbrsp.Dial(fmt.Sprintf("127.0.0.1:%d", port), 90*time.Second)
	if err != nil {
		d.stopLocked()
		return nil, fmt.Errorf("MAME gdbstub did not answer: %w (see %s/mame.log)", err, d.out)
	}
	d.c = c
	return d.stopInfo("reset", nil)
}

// Stop ends the session.
func (d *Debug) Stop() {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.stopLocked()
}

func (d *Debug) stopLocked() {
	if d.c != nil {
		d.c.Close()
	}
	if d.name != "" {
		exec.Command("docker", "rm", "-f", d.name).Run()
	}
	if d.cmd != nil && d.cmd.Process != nil {
		d.cmd.Process.Kill()
	}
	d.c, d.cmd = nil, nil
}

func (d *Debug) client() (*gdbrsp.Client, error) {
	if d.c == nil {
		return nil, errors.New("no debug session: call apple2_debug_start first")
	}
	select {
	case err := <-d.exited:
		d.c = nil
		return nil, fmt.Errorf("debug session ended: %v (see %s/mame.log)", err, d.out)
	default:
	}
	return d.c, nil
}

func (d *Debug) stopInfo(reason string, st *gdbrsp.Stop) (*StopInfo, error) {
	regs, err := d.c.ReadRegs()
	if err != nil {
		return nil, err
	}
	si := &StopInfo{Reason: reason, Regs: map[string]string{}}
	for k, v := range regs {
		if k == "sp" || k == "pc" {
			si.Regs[k] = fmt.Sprintf("$%04X", v)
		} else {
			si.Regs[k] = fmt.Sprintf("$%02X", v)
		}
	}
	pc := regs["pc"]
	si.PC = fmt.Sprintf("$%04X", pc)
	si.Insn = d.insnAt(pc)
	if st != nil && st.WatchKind != "" {
		si.WatchKind, si.WatchAddr = st.WatchKind, fmt.Sprintf("$%04X", st.WatchAddr)
	}
	return si, nil
}

func (d *Debug) insnAt(pc uint16) string {
	if pc >= 0xC000 && pc < 0xC100 {
		return "(I/O page)"
	}
	b, err := d.c.ReadMem(pc, 3)
	if err != nil {
		return ""
	}
	s, _ := prof.Disasm(b, pc)
	return s
}

// SetBreakpoint arms an execution breakpoint.
func (d *Debug) SetBreakpoint(addr uint16, ifBytes []byte) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return err
	}
	if _, ok := d.bps[addr]; !ok {
		if err := c.SetBreak(addr); err != nil {
			return err
		}
	}
	d.bps[addr] = &Breakpoint{Addr: addr, If: ifBytes}
	return nil
}

// ClearBreakpoint removes one.
func (d *Debug) ClearBreakpoint(addr uint16) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return err
	}
	if _, ok := d.bps[addr]; !ok {
		return fmt.Errorf("no breakpoint at $%04X", addr)
	}
	delete(d.bps, addr)
	return c.ClearBreak(addr)
}

var watchKinds = map[string]int{"write": gdbrsp.WatchWrite, "read": gdbrsp.WatchRead, "access": gdbrsp.WatchAccess}

func wkey(w Watch) string { return fmt.Sprintf("%s/%04X/%d", w.Kind, w.Addr, w.Len) }

// SetWatch arms a watchpoint.
func (d *Debug) SetWatch(w Watch) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return err
	}
	k, ok := watchKinds[w.Kind]
	if !ok || w.Len < 1 {
		return fmt.Errorf("watch kind must be write, read or access, len >= 1")
	}
	if err := c.SetWatch(k, w.Addr, w.Len); err != nil {
		return err
	}
	d.watches[wkey(w)] = w
	return nil
}

// ClearWatch removes one.
func (d *Debug) ClearWatch(w Watch) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return err
	}
	if _, ok := d.watches[wkey(w)]; !ok {
		return fmt.Errorf("no such watchpoint")
	}
	delete(d.watches, wkey(w))
	return c.ClearWatch(watchKinds[w.Kind], w.Addr, w.Len)
}

// Breakpoints lists armed breakpoints and watchpoints.
func (d *Debug) Breakpoints() ([]Breakpoint, []Watch) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.bpList(), d.watchList()
}

// Continue runs until a breakpoint (whose condition matches) or watchpoint
// stops the CPU, or timeout passes (then the CPU is halted: reason timeout).
func (d *Debug) Continue(ctx context.Context, timeout time.Duration) (*StopInfo, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return nil, err
	}
	deadline := time.Now().Add(timeout)
	for {
		left := time.Until(deadline)
		if left < 10*time.Millisecond {
			left = 10 * time.Millisecond
		}
		st, err := c.Continue(left)
		if errors.Is(err, gdbrsp.ErrTimeout) {
			return d.stopInfo("timeout", st)
		}
		if err != nil {
			return nil, err
		}
		if st.WatchKind != "" {
			return d.stopInfo("watchpoint", st)
		}
		regs, err := c.ReadRegs()
		if err != nil {
			return nil, err
		}
		bp := d.bps[regs["pc"]]
		if bp == nil {
			return d.stopInfo("stopped", st) // e.g. a stop we did not request
		}
		if len(bp.If) > 0 {
			mem, err := c.ReadMem(bp.Addr, len(bp.If))
			if err != nil {
				return nil, err
			}
			if !bytes.Equal(mem, bp.If) {
				bp.Skip++
				if ctx.Err() != nil || time.Now().After(deadline) {
					return d.stopInfo("timeout", st)
				}
				continue
			}
		}
		bp.Hits++
		return d.stopInfo("breakpoint", st)
	}
}

// Step executes n instructions (1..256), returning the executed trace.
func (d *Debug) Step(n int) (*StopInfo, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return nil, err
	}
	if n < 1 || n > 256 {
		return nil, fmt.Errorf("count must be 1..256")
	}
	var steps []string
	for i := 0; i < n; i++ {
		regs, err := c.ReadRegs()
		if err != nil {
			return nil, err
		}
		steps = append(steps, fmt.Sprintf("%04X: %s", regs["pc"], d.insnAt(regs["pc"])))
		if _, err := c.Step(); err != nil {
			return nil, err
		}
	}
	si, err := d.stopInfo("step", nil)
	if err == nil {
		si.Steps = steps
	}
	return si, err
}

// Registers returns the current registers.
func (d *Debug) Registers() (*StopInfo, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if _, err := d.client(); err != nil {
		return nil, err
	}
	return d.stopInfo("halted", nil)
}

// SetRegisters writes registers (a, x, y, p, sp, pc).
func (d *Debug) SetRegisters(set map[string]uint16) (*StopInfo, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return nil, err
	}
	names := make([]string, 0, len(set))
	for k := range set {
		names = append(names, k)
	}
	sort.Strings(names)
	for _, k := range names {
		v := set[k]
		switch k {
		case "a", "x", "y", "p":
			if v > 0xFF {
				return nil, fmt.Errorf("%s is 8-bit", k)
			}
		case "sp":
			if v < 0x100 || v > 0x1FF {
				return nil, fmt.Errorf("sp must be $0100-$01FF")
			}
		case "pc":
		default:
			return nil, fmt.Errorf("unknown register %q", k)
		}
		if err := c.WriteReg(k, v); err != nil {
			return nil, err
		}
	}
	return d.stopInfo("halted", nil)
}

func (d *Debug) Execute(context.Context, ExecRequest) (*ExecResult, error) {
	return nil, Unsupported(d, CapExecute)
}

func (d *Debug) ReadMemory(_ context.Context, addr uint16, n int) ([]byte, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return nil, err
	}
	if n < 1 || int(addr)+n > 0x10000 {
		return nil, fmt.Errorf("bad range")
	}
	return c.ReadMem(addr, n)
}

func (d *Debug) WriteMemory(_ context.Context, addr uint16, data []byte, allowIO bool) error {
	if err := CheckWrite(addr, len(data), allowIO); err != nil {
		return err
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	c, err := d.client()
	if err != nil {
		return err
	}
	return c.WriteMem(addr, data)
}

// Reset restarts the session on the same image and re-arms breakpoints.
func (d *Debug) Reset(ctx context.Context) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.image == "" {
		return errors.New("no debug session to reset")
	}
	bps, ws := d.bps, d.watches
	d.stopLocked()
	if _, err := d.startLocked(ctx, d.image, d.opts); err != nil {
		return err
	}
	for a := range bps {
		if err := d.c.SetBreak(a); err != nil {
			return err
		}
	}
	for _, w := range ws {
		if err := d.c.SetWatch(watchKinds[w.Kind], w.Addr, w.Len); err != nil {
			return err
		}
	}
	d.bps, d.watches = bps, ws
	return nil
}

func (d *Debug) Screenshot(context.Context) ([]byte, error) {
	return nil, Unsupported(d, CapScreenshot)
}
