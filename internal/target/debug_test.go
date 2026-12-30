package target

import (
	"context"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// A2_E2E=1: real MAME gdbstub session on PROFTEST (needs ROMs + docker).
func TestDebugE2E(t *testing.T) {
	if os.Getenv("A2_E2E") == "" {
		t.Skip("set A2_E2E=1 (needs ROMs and docker)")
	}
	root, _ := filepath.Abs("../..")
	d := &Debug{Root: root}
	defer d.Stop()
	ctx := context.Background()
	si, err := d.Start(ctx, filepath.Join(root, "build", "disks", "proftest.po"), DebugOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if si.Reason != "reset" || si.PC != "$FA62" {
		t.Fatalf("start: %+v", si)
	}
	// $2000 first runs the ProDOS loader; only stop for PROFTEST (LDA #1; STA $037C)
	if err := d.SetBreakpoint(0x2000, []byte{0xA9, 0x01, 0x8D}); err != nil {
		t.Fatal(err)
	}
	si, err = d.Continue(ctx, 30*time.Second)
	if err != nil || si.Reason != "breakpoint" || si.PC != "$2000" || si.Insn != "lda #$01" {
		t.Fatalf("breakpoint: %+v %v", si, err)
	}
	bps, _ := d.Breakpoints()
	if bps[0].Hits != 1 || bps[0].Skip < 1 {
		t.Fatalf("expected the loader hit to be skipped: %+v", bps)
	}
	si, err = d.Step(2)
	if err != nil || len(si.Steps) != 2 || !strings.Contains(si.Steps[1], "sta $037C") || si.PC != "$2005" {
		t.Fatalf("step: %+v %v", si, err)
	}
	if err := d.SetWatch(Watch{Kind: "write", Addr: 0x0080, Len: 1}); err != nil {
		t.Fatal(err)
	}
	si, err = d.Continue(ctx, 10*time.Second)
	if err != nil || si.Reason != "watchpoint" || si.WatchAddr != "$0080" {
		t.Fatalf("watch: %+v %v", si, err)
	}
	if si, err = d.SetRegisters(map[string]uint16{"a": 0x42, "x": 7}); err != nil || si.Regs["a"] != "$42" || si.Regs["x"] != "$07" {
		t.Fatalf("set regs: %+v %v", si, err)
	}
	if err := d.WriteMemory(ctx, 0xC000, []byte{0}, false); err == nil {
		t.Fatal("I/O write without allow_io accepted")
	}
	b, err := d.ReadMemory(ctx, 0x2000, 3)
	if err != nil || b[0] != 0xA9 {
		t.Fatalf("read %x %v", b, err)
	}
	// nothing armed left that will fire soon: continue must halt on timeout
	d.ClearWatch(Watch{Kind: "write", Addr: 0x0080, Len: 1})
	d.ClearBreakpoint(0x2000)
	si, err = d.Continue(ctx, time.Second)
	if err != nil || si.Reason != "timeout" {
		t.Fatalf("timeout: %+v %v", si, err)
	}
}
