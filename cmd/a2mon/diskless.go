package main

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"strings"
	"time"

	"apple2-lab/internal/a2mon"
)

func disklessSelftest(c *a2mon.Client, h *a2mon.Hello, exit func() error, wire io.Writer) report {
	rep := report{Hello: h, Machine: h.Machine(), Pass: true}
	run := func(name string, fn func() error) {
		start := time.Now()
		err := fn()
		s := step{Name: name, Pass: err == nil, Millis: time.Since(start).Milliseconds()}
		if err != nil {
			s.Detail = err.Error()
			rep.Pass = false
		}
		rep.Steps = append(rep.Steps, s)
	}
	run("NMOS HELLO", func() error {
		loadOK := h.Load == 0x6000
		if h.Dashboard {
			loadOK = h.Load == 0x7000 || h.Load == 0x9000 || (h.NativeTCP && h.Load == 0x8400) ||
				(h.NativeTCP && h.HighSpeed && h.Load == 0x8100)
		}
		if h.Proto != 1 || h.Machine() != "Apple IIe (unenhanced)" || !loadOK || h.End <= h.Load || h.Resident {
			return fmt.Errorf("unexpected diskless HELLO: %+v", h)
		}
		return nil
	})
	if h.BaudSwitch {
		run("9600 UART entry readback", func() error {
			b, err := c.Baud(a2mon.BaudQuery, [4]byte{})
			if err != nil {
				return err
			}
			if b.Command != 0x0b || b.EntryControl != 0x1e || !((b.Control == 0x1e && b.State == 0) || (b.Control == 0x1f && b.State == 2)) {
				return fmt.Errorf("entry UART state %+v", b)
			}
			return nil
		})
	}
	run("escaped binary ECHO", func() error {
		data := make([]byte, a2mon.MaxPeek)
		for i := range data {
			data[i] = byte(i + 7)
		}
		for range 5 {
			got, err := c.Do(a2mon.CmdEcho, data)
			if err != nil {
				return err
			}
			if !bytes.Equal(got, data) {
				return errors.New("binary reply differs")
			}
		}
		return nil
	})
	run("PEEK POKE CALL restore", func() (err error) {
		const scratch = 0x0300
		code := []byte{0xa9, 0x5a, 0x8d, 0x08, 0x03, 0x60}
		old, err := c.Peek(scratch, 9, false)
		if err != nil {
			return err
		}
		defer func() {
			restore := c.Poke(scratch, old, false)
			if restore == nil {
				restore = verifyBytes(c, scratch, old)
			}
			err = errors.Join(err, restore)
		}()
		if err := c.Poke(scratch, code, false); err != nil {
			return err
		}
		if err := verifyBytes(c, scratch, code); err != nil {
			return err
		}
		if _, err := c.Call(scratch, a2mon.Regs{}); err != nil {
			return err
		}
		return verifyBytes(c, scratch+8, []byte{0x5a})
	})
	run("I/O and write protection", func() error {
		_, err := c.Peek(0xc000, 1, false)
		if err := wantStatus(err, a2mon.StIOProt); err != nil {
			return err
		}
		if err := wantStatus(c.Poke(h.Load, []byte{0}, false), a2mon.StSelf); err != nil {
			return err
		}
		return wantStatus(c.Poke(0x01ff, []byte{0}, false), a2mon.StSelf)
	})
	run("no ProDOS commands", func() error {
		for _, cmd := range []byte{a2mon.CmdAux, a2mon.CmdMLI, a2mon.CmdBoot, a2mon.CmdFault, a2mon.CmdResume} {
			if _, err := c.Do(cmd, nil); wantStatus(err, a2mon.StUnavail) != nil {
				return fmt.Errorf("cmd $%02X: %v", cmd, err)
			}
		}
		return nil
	})
	run("monitor STATUS", func() error {
		s, err := c.Status()
		if err == nil && (s.FramesOK == 0 || s.FramesBad != 0) {
			return fmt.Errorf("unexpected frame counters: %+v", s)
		}
		return err
	})
	if h.Dashboard {
		run("A2TOP screen and restoration", func() error {
			if _, err := c.Dashboard(a2mon.TopOff); err != nil {
				return err
			}
			page, err := c.Peek(0x0400, 1024, false)
			if err != nil {
				return err
			}
			before, err := c.Dashboard(a2mon.TopOn)
			if err != nil {
				return err
			}
			if !before.Enabled {
				return errors.New("A2TOP stayed disabled")
			}
			screen, err := readTextPage(c)
			if err != nil {
				return err
			}
			for _, label := range []string{"A2TOP   APPLE IIE", "UART RX BYTES", "VBL EDGES OBSERVED", "IMAGE BYTES"} {
				if !strings.Contains(screen, label) {
					return fmt.Errorf("A2TOP text missing %q", label)
				}
			}
			data := binaryPattern(249, 25)
			for range 3 {
				got, err := c.Echo(data)
				if err != nil {
					return err
				}
				if !bytes.Equal(data, got) {
					return errors.New("A2TOP echo mismatch")
				}
			}
			idleStart, err := c.Dashboard(a2mon.TopSnapshot)
			if err != nil {
				return err
			}
			time.Sleep(120 * time.Millisecond)
			after, err := c.Dashboard(a2mon.TopOff)
			if err != nil {
				return err
			}
			// Physical runs at wall time and this MAME fixture is
			// throttled at 3x. A one-edge-per-frame count fits below 35.
			if idle := after.VBL - idleStart.VBL; idle == 0 || idle > 35 {
				return fmt.Errorf("unexpected VBL count during idle sample: %d", idle)
			}
			if after.Enabled || after.Draws == 0 || after.VBL == 0 || after.UART != 0 || after.Overruns != 0 || after.CRC != 0 || after.RX <= before.RX || after.TX <= before.TX {
				return fmt.Errorf("unexpected A2TOP counters: %+v", after)
			}
			return verifyBytes(c, 0x0400, page)
		})
		if h.NativeIPv4 {
			run("native IPv4 exact echo, rejection and guards", func() error {
				_, err := runIPTest(c, wire, true, 9600, 1, "")
				return err
			})
		}
		if h.NativeTCP {
			run("native TCP loss, zero window, HTTP, active open and reset", func() error { return nativeTCPTest(c) })
			run("two concurrent native TCP peers and fair retry", func() error { return nativeTCPConcurrentTest(c) })
		}
		if h.LargeIPv4 {
			run("bounded IPv4 datagram staging and management turns", func() error { return nativeDatagramTest(c, wire) })
		}
		run("A2TOP invalid frame recovery", func() error { return faultCheck(c, wire, false) })
	}
	run("EXIT acknowledged", exit)
	return rep
}

func verifyBytes(c *a2mon.Client, addr uint16, want []byte) error {
	got, err := c.Peek(addr, len(want), false)
	if err != nil {
		return err
	}
	if !bytes.Equal(got, want) {
		return fmt.Errorf("at $%04X got % X, want % X", addr, got, want)
	}
	return nil
}

func wantStatus(err error, want byte) error {
	var status *a2mon.StatusError
	if !errors.As(err, &status) || status.Status != want {
		return fmt.Errorf("expected A2MON status %d, got %v", want, err)
	}
	return nil
}
