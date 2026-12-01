package main

import (
	"bytes"
	"errors"
	"fmt"
	"time"

	"apple2-lab/internal/a2mon"
)

func disklessSelftest(c *a2mon.Client, h *a2mon.Hello, exit func() error) report {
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
		if h.Proto != 1 || h.Machine() != "Apple IIe (unenhanced)" || h.Load != 0x6000 || h.End <= h.Load || h.Resident {
			return fmt.Errorf("unexpected diskless HELLO: %+v", h)
		}
		return nil
	})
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
