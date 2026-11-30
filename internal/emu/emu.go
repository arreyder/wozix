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

	"apple2-lab/internal/bench"
	"apple2-lab/internal/screen"
)

// ErrNoROMs means the MAME romset has not been installed (make roms).
var ErrNoROMs = errors.New("MAME ROMs not installed: run `make roms` (see docs/references/roms.md)")

// Options for one run.
type Options struct {
	Root    string // repository root
	Image   string // ProDOS image to boot (copied; never modified)
	OutDir  string
	Profile string   // emulator/mame/profiles/<name>, default "target"
	Frames  int      // frames before capture (60 per emulated second)
	Keys    string   // typed after boot (natural keyboard)
	Seconds int      // hard emulated-time limit
	MemDump string   // "start:len,..." hex ranges
	RomPath string   // MAME rompath override (';'-separated, repo-relative)
	Env     []string // extra harness variables, e.g. "A2_CAPS=off"
}

// Result mirrors harness.lua's result.json plus derived fields.
type Result struct {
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
	if o.Profile == "" {
		o.Profile = "target"
	}
	if o.Frames == 0 {
		o.Frames = 300
	}
	if o.Seconds == 0 {
		o.Seconds = o.Frames/60 + 30
	}
	args := []string{"-i", o.Image, "-o", o.OutDir, "-p", o.Profile,
		"-f", strconv.Itoa(o.Frames), "-t", strconv.Itoa(o.Seconds)}
	if o.Keys != "" {
		args = append(args, "-k", o.Keys)
	}
	if o.MemDump != "" {
		args = append(args, "-m", o.MemDump)
	}
	for _, e := range o.Env {
		args = append(args, "-e", e)
	}
	cmd := exec.CommandContext(ctx, filepath.Join(o.Root, "scripts", "emu-run.sh"), args...)
	cmd.Dir = o.Root
	if o.RomPath != "" {
		cmd.Env = append(os.Environ(), "MAME_ROMPATH="+o.RomPath)
	}
	if out, err := cmd.CombinedOutput(); err != nil {
		return nil, fmt.Errorf("emu-run: %v: %s", err, strings.TrimSpace(string(out)))
	}
	b, err := os.ReadFile(filepath.Join(o.OutDir, "result.json"))
	if err != nil {
		return nil, err
	}
	var r Result
	if err := json.Unmarshal(b, &r); err != nil {
		return nil, fmt.Errorf("parse result.json: %w", err)
	}
	r.OutDir = o.OutDir
	if _, err := os.Stat(filepath.Join(o.OutDir, "snap.png")); err == nil {
		r.Screenshot = filepath.Join(o.OutDir, "snap.png")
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
