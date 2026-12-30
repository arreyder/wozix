// Package emu runs headless MAME sessions through scripts/emu-run.sh and
// returns the harness results. It is the single execution path for the
// test runner and the MCP emulator target.
package emu

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"apple2-lab/internal/bench"
	"apple2-lab/internal/screen"
)

// ErrNoROMs means the MAME romset has not been installed (make roms).
var ErrNoROMs = errors.New("MAME ROMs not installed: run `make roms` (see docs/references/roms.md)")

// Options for one run.
type Options struct {
	Root     string // repository root
	Driver   string // optional "apple2e" for NMOS, default "apple2ee"
	Image    string // ProDOS image to boot (copied; never modified)
	OutDir   string
	Profile  string   // emulator/mame/profiles/<name>, default "target"
	Frames   int      // frames before capture (60 per emulated second)
	Keys     string   // typed after boot (natural keyboard)
	Seconds  int      // hard emulated-time limit
	MemDump  string   // "start:len,..." hex ranges
	RomPath  string   // MAME rompath override (';'-separated, repo-relative)
	Env      []string // extra harness variables, e.g. "A2_CAPS=off"
	Network  string   // docker network: "" / "none" or "host" (live serial socket)
	Port     int      // substituted for @PORT@ in the profile
	Name     string   // docker container name (for later cleanup)
	Speed    int      // >0: throttle at N x real time instead of -nothrottle
	GDBPort  int      // >0: MAME gdbstub on 127.0.0.1:GDBPort (Network must be "host"); CPU halts at reset
	Uthernet bool     // Uthernet in slot 3 on a container-private TAP network (emu-run -U)

	allowPartial bool // live sessions capture on demand, never "complete"
}

// Live returns a copy of o that accepts on-demand (incomplete) captures.
func (o Options) Live() Options { o.allowPartial = true; return o }

// Result mirrors harness.lua's result.json plus derived fields.
type Result struct {
	Complete   bool            `json:"complete"`
	Frames     int             `json:"frames"`
	EmuTime    float64         `json:"emu_time"`
	CPUClock   float64         `json:"cpu_clock"`
	PC         int             `json:"pc"`
	MailboxHex string          `json:"mailbox"`
	MarksRaw   [][2]float64    `json:"marks"`
	Switches   map[string]bool `json:"switches"`
	Text40     []string        `json:"text40"`
	Screen     []string        `json:"-"` // decoded from snap.png (40/80 col per switch)
	Mailbox    *bench.Mailbox  `json:"-"`
	Screenshot string          `json:"-"`
	OutDir     string          `json:"-"`
}

// Marks converts raw marks.
func (r *Result) Marks() []bench.Mark {
	out := make([]bench.Mark, 0, len(r.MarksRaw))
	for _, m := range r.MarksRaw {
		out = append(out, bench.Mark{Value: byte(m[0]), T: m[1]})
	}
	return out
}

// ScreenText returns the screen text: decoded from the snapshot when
// available (exact for 40 and 80 columns), else the 40-column text page.
func (r *Result) ScreenText() string {
	if len(r.Screen) > 0 {
		return strings.Join(r.Screen, "\n")
	}
	return strings.Join(r.Text40, "\n")
}

// ROMsInstalled reports whether the apple2ee set is present.
func ROMsInstalled(root string) bool {
	_, err := os.Stat(filepath.Join(root, "roms", "mame", "apple2ee", "342-0304-a.e10"))
	return err == nil
}

// Run executes one emulator session.
func Run(ctx context.Context, o Options) (*Result, error) {
	if !ROMsInstalled(o.Root) {
		return nil, ErrNoROMs
	}
	cmd := Command(ctx, o, BuildArgs(&o))
	if out, err := cmd.CombinedOutput(); err != nil {
		return nil, fmt.Errorf("emu-run: %v: %s", err, strings.TrimSpace(string(out)))
	}
	return Collect(o)
}

// BuildArgs fills defaults in o and returns the emu-run.sh arguments.
func BuildArgs(o *Options) []string {
	if o.Profile == "" {
		o.Profile = "target"
	}
	if o.Frames == 0 {
		o.Frames = 300
	}
	if o.Seconds == 0 {
		// Budget for the harness's real target: with typed keys it waits
		// A2_KEY_DELAY + A2_POST_FRAMES (defaults 120 + 300) beyond Frames.
		target := o.Frames
		if o.Keys != "" {
			delay, post := 120, 300
			for _, e := range o.Env {
				if v, ok := strings.CutPrefix(e, "A2_KEY_DELAY="); ok {
					delay, _ = strconv.Atoi(v)
				}
				if v, ok := strings.CutPrefix(e, "A2_POST_FRAMES="); ok {
					post, _ = strconv.Atoi(v)
				}
			}
			// typing itself: natural keyboard posts a few chars per frame
			target = max(target, delay+post+2*len(o.Keys))
		}
		o.Seconds = target/60 + 30
	}
	args := []string{"-i", o.Image, "-o", o.OutDir, "-p", o.Profile,
		"-f", strconv.Itoa(o.Frames), "-t", strconv.Itoa(o.Seconds)}
	if o.Driver != "" {
		args = append(args, "-d", o.Driver)
	}
	if o.Keys != "" {
		args = append(args, "-k", o.Keys)
	}
	if o.MemDump != "" {
		args = append(args, "-m", o.MemDump)
	}
	for _, e := range o.Env {
		args = append(args, "-e", e)
	}
	if o.Network != "" {
		args = append(args, "-N", o.Network)
	}
	if o.Port != 0 {
		args = append(args, "-P", strconv.Itoa(o.Port))
	}
	if o.Name != "" {
		args = append(args, "-n", o.Name)
	}
	if o.GDBPort > 0 {
		args = append(args, "-G", strconv.Itoa(o.GDBPort))
	}
	if o.Uthernet {
		args = append(args, "-U")
	}
	if o.Speed > 0 {
		args = append(args, "-T", strconv.Itoa(o.Speed))
	}
	return args
}

// Collect reads the harness outputs in o.OutDir (result.json, snap.png).
func Collect(o Options) (*Result, error) {
	b, err := os.ReadFile(filepath.Join(o.OutDir, "result.json"))
	if err != nil {
		return nil, err
	}
	var r Result
	if err := json.Unmarshal(b, &r); err != nil {
		return nil, fmt.Errorf("parse result.json: %w", err)
	}
	r.OutDir = o.OutDir
	if !r.Complete && !o.allowPartial {
		return &r, fmt.Errorf("MAME stopped at frame %d before the harness target (time budget %ds too short?)", r.Frames, o.Seconds)
	}
	if snap := FindSnapshot(o.OutDir); snap != "" {
		r.Screenshot = snap
		if f, err := screen.LoadFont(filepath.Join(o.Root, "roms", "mame", "apple2ee", "342-0265-a.chr")); err == nil {
			cols := 40
			if r.Switches["80col"] {
				cols = 80
			}
			if lines, err := f.DecodeFile(r.Screenshot, cols); err == nil {
				r.Screen = lines
				os.WriteFile(filepath.Join(o.OutDir, "screen-decoded.txt"), []byte(strings.Join(lines, "\n")+"\n"), 0o644)
			}
		}
	}
	if r.Mailbox, err = bench.DecodeMailbox(r.MailboxHex); err != nil {
		return nil, err
	}
	return &r, nil
}

// Command builds the emu-run.sh invocation for o (args from BuildArgs).
func Command(ctx context.Context, o Options, args []string) *exec.Cmd {
	cmd := exec.CommandContext(ctx, filepath.Join(o.Root, "scripts", "emu-run.sh"), args...)
	cmd.Dir = o.Root
	if o.RomPath != "" {
		cmd.Env = append(os.Environ(), "MAME_ROMPATH="+o.RomPath)
	}
	return cmd
}

// FindSnapshot returns the newest PNG MAME wrote under dir ("" if none).
// Batch runs get it renamed to dir/snap.png by emu-run.sh; live sessions
// leave it wherever MAME's -snapname put it.
func FindSnapshot(dir string) string {
	var best string
	var bt time.Time
	for _, pat := range []string{"*.png", "*/*.png"} {
		m, _ := filepath.Glob(filepath.Join(dir, pat))
		for _, f := range m {
			if st, err := os.Stat(f); err == nil && st.ModTime().After(bt) {
				best, bt = f, st.ModTime()
			}
		}
	}
	return best
}
