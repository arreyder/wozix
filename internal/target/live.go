package target

import (
	"context"
	"errors"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"sync"
	"time"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/emu"
)

// Live is a persistent MAME session running A2MON, driven through the same
// serial protocol as the physical machine. It starts lazily on first use and
// "reset" is a cold restart. MAME runs throttled (Speed x real time) on the
// host network namespace and connects its bitbanger to a 127.0.0.1 listener
// owned by this process; it opens no listening sockets itself.
type Live struct {
	Root  string
	Image string // default build/disks/a2mon.po
	Speed int    // default 8

	mu     sync.Mutex
	cmd    *exec.Cmd
	conn   net.Conn
	client *a2mon.Client
	hello  *a2mon.Hello
	out    string
	name   string
	exited chan error
}

func (l *Live) Name() string { return "emulator-live" }
func (l *Live) Kind() string { return "emulator" }

func (l *Live) Capabilities() map[Capability]CapInfo {
	no := func(n string) CapInfo { return CapInfo{Note: n} }
	return map[Capability]CapInfo{
		CapExecute:       no("boots A2MON only; use target 'emulator' to boot arbitrary images"),
		CapCall:          {Supported: true, Note: "JSR via A2MON; registers in/out"},
		CapScreenshot:    {Supported: true, Note: "on demand from the running session"},
		CapScreenText:    {Supported: true, Note: "exact 40/80-column decode of the on-demand screenshot"},
		CapReadMemory:    {Supported: true, Note: "live, via A2MON PEEK; $C000-$CFFF refused"},
		CapWriteMemory:   {Supported: true, Note: "live, via A2MON POKE; the monitor refuses to overwrite itself"},
		CapReset:         {Supported: true, Note: "cold restart of the MAME session"},
		CapRegisters:     {Supported: true, Note: "as returned by call"},
		CapBreakpoint:    no("not implemented (needs MAME debugger control)"),
		CapStep:          no("not implemented"),
		CapSerialConsole: {Supported: true, Note: "the A2MON link itself (SSC slot 2, emulated null modem over TCP)"},
		CapDiskMount:     no("not implemented"),
		CapPowerCycle:    no("use reset"),
		CapFirmwareFlash: no("never automated"),
		CapCaptureAudio:  no("sound disabled"),
		CapRecordVideo:   no("not implemented"),
	}
}

func (l *Live) Status(context.Context) Status {
	l.mu.Lock()
	defer l.mu.Unlock()
	s := Status{Target: l.Name(), Kind: "emulator", Facts: map[string]any{
		"mode": "persistent MAME + A2MON over emulated SSC", "speed": l.speed()}}
	switch {
	case !emu.ROMsInstalled(l.Root):
		s.Detail = emu.ErrNoROMs.Error()
	case l.client == nil:
		s.Available, s.Detail = true, "idle (starts on first use)"
	default:
		s.Available, s.Detail = true, "running"
		s.Facts["machine"] = l.hello.Machine()
		s.Facts["monitor"] = fmt.Sprintf("$%04X-$%04X", l.hello.Load, l.hello.End)
		s.Facts["out_dir"] = l.out
		s.Facts["container"] = l.name
	}
	return s
}

func (l *Live) speed() int {
	if l.Speed == 0 {
		return 8
	}
	return l.Speed
}

// ensure starts the session if needed. Caller holds l.mu.
func (l *Live) ensure(ctx context.Context) error {
	if l.client != nil {
		select {
		case err := <-l.exited:
			l.client = nil
			return fmt.Errorf("live session ended unexpectedly: %v (see %s/mame.log)", err, l.out)
		default:
			return nil
		}
	}
	if !emu.ROMsInstalled(l.Root) {
		return emu.ErrNoROMs
	}
	img := l.Image
	if img == "" {
		img = filepath.Join(l.Root, "build", "disks", "a2mon.po")
	}
	if _, err := os.Stat(img); err != nil {
		return fmt.Errorf("live image missing (%v): run make disks", err)
	}
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return err
	}
	defer ln.Close()
	port := ln.Addr().(*net.TCPAddr).Port
	session, err := emulatorSessionDir(l.Root, "live")
	if err != nil {
		return err
	}
	// The script recreates the capture directory, so put the synthetic
	// SSC fixture beside it inside the same session directory.
	romDir := filepath.Join(session, "romtest")
	if err := os.MkdirAll(filepath.Join(romDir, "a2ssc"), 0o755); err != nil {
		return err
	}
	if err := os.WriteFile(filepath.Join(romDir, "a2ssc", "341-0065-a.bin"), make([]byte, 2048), 0o644); err != nil {
		return err
	}
	romPath, err := filepath.Rel(l.Root, romDir)
	if err != nil {
		return err
	}
	l.name = "a2lab-live-" + filepath.Base(session)
	l.out = filepath.Join(session, "capture")
	o := emu.Options{Root: l.Root, Image: img, OutDir: l.out, Profile: "live", RomPath: "roms/mame;" + romPath,
		Frames: 1 << 30, Seconds: 7 * 24 * 3600, Network: "host", Port: port, Name: l.name, Speed: l.speed(),
		Env: []string{"A2_LIVE=1"}}
	l.cmd = emu.Command(context.Background(), o, emu.BuildArgs(&o))
	if err := l.cmd.Start(); err != nil {
		return err
	}
	l.exited = make(chan error, 1)
	go func(c *exec.Cmd, ch chan error) { ch <- c.Wait() }(l.cmd, l.exited)

	ln.(*net.TCPListener).SetDeadline(time.Now().Add(90 * time.Second))
	conn, err := ln.Accept()
	if err != nil {
		l.stopLocked()
		return fmt.Errorf("MAME did not connect: %w", err)
	}
	l.conn = conn
	l.client = a2mon.NewClient(conn)
	l.client.Timeout = 3 * time.Second
	l.client.Retries = 0
	deadline := time.Now().Add(90 * time.Second)
	for {
		l.hello, err = l.client.Hello()
		if err == nil {
			break
		}
		if time.Now().After(deadline) || ctx.Err() != nil {
			l.stopLocked()
			return fmt.Errorf("A2MON did not answer: %w", err)
		}
	}
	l.client.Retries = 4
	return nil
}

func (l *Live) stopLocked() {
	if l.out != "" {
		os.MkdirAll(filepath.Join(l.out, "ctl"), 0o755)
		os.WriteFile(filepath.Join(l.out, "ctl", "exit"), nil, 0o644)
	}
	if l.name != "" {
		exec.Command("docker", "rm", "-f", l.name).Run()
	}
	if l.conn != nil {
		l.conn.Close()
	}
	if l.cmd != nil && l.cmd.Process != nil {
		l.cmd.Process.Kill()
	}
	l.client, l.conn, l.cmd = nil, nil, nil
}

// Stop ends the session (also called on server shutdown).
func (l *Live) Stop() {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.stopLocked()
}

func (l *Live) ops(ctx context.Context) (monitorOps, error) {
	if err := l.ensure(ctx); err != nil {
		return monitorOps{}, err
	}
	return monitorOps{c: l.client}, nil
}

func (l *Live) Execute(context.Context, ExecRequest) (*ExecResult, error) {
	return nil, Unsupported(l, CapExecute)
}

func (l *Live) ReadMemory(ctx context.Context, addr uint16, n int) ([]byte, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return nil, err
	}
	return m.read(addr, n)
}

func (l *Live) WriteMemory(ctx context.Context, addr uint16, data []byte, allowIO bool) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return err
	}
	return m.write(addr, data, allowIO)
}

func (l *Live) Call(ctx context.Context, addr uint16, in Regs) (Regs, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	m, err := l.ops(ctx)
	if err != nil {
		return Regs{}, err
	}
	return m.call(addr, in)
}

func (l *Live) Reset(ctx context.Context) error {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.stopLocked()
	return l.ensure(ctx)
}

// Screenshot asks the harness for a capture and waits for it.
func (l *Live) Screenshot(ctx context.Context) ([]byte, error) {
	png, _, err := l.Capture(ctx)
	return png, err
}

// Capture returns a PNG plus the exact decoded screen text.
func (l *Live) Capture(ctx context.Context) ([]byte, []string, error) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if err := l.ensure(ctx); err != nil {
		return nil, nil, err
	}
	ctl := filepath.Join(l.out, "ctl")
	os.MkdirAll(ctl, 0o755)
	os.Remove(filepath.Join(ctl, "snap.done"))
	if err := os.WriteFile(filepath.Join(ctl, "snap"), nil, 0o644); err != nil {
		return nil, nil, err
	}
	deadline := time.Now().Add(20 * time.Second)
	for {
		if _, err := os.Stat(filepath.Join(ctl, "snap.done")); err == nil {
			break
		}
		if time.Now().After(deadline) {
			return nil, nil, errors.New("live session did not produce a snapshot")
		}
		time.Sleep(50 * time.Millisecond)
	}
	time.Sleep(100 * time.Millisecond) // let MAME finish writing the PNG
	r, err := emu.Collect(emu.Options{Root: l.Root, OutDir: l.out}.Live())
	if err != nil {
		return nil, nil, err
	}
	if r.Screenshot == "" {
		return nil, nil, errors.New("live session wrote no PNG")
	}
	png, err := os.ReadFile(r.Screenshot)
	if err != nil {
		return nil, nil, err
	}
	text := r.Screen
	if len(text) == 0 {
		text = r.Text40
	}
	return png, text, nil
}
