package main

import (
	"crypto/rand"
	"errors"
	"fmt"
	"syscall"
	"time"

	"go.bug.st/serial"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/serialtrace"
)

type serialMode interface {
	SetMode(*serial.Mode) error
	Drain() error
}

func changeBaud(port serialMode, rate int) error {
	for {
		err := port.Drain()
		if errors.Is(err, syscall.EINTR) {
			continue
		}
		if err != nil {
			return fmt.Errorf("drain before setting %d baud: %w", rate, err)
		}
		break
	}
	return port.SetMode(&serial.Mode{BaudRate: rate, DataBits: 8, Parity: serial.NoParity, StopBits: serial.OneStopBit})
}

func passiveRecovery(c *a2mon.Client, port serialMode) error {
	start := time.Now()
	c.ExpectApplesoft()
	err := changeBaud(port, 9600)
	if err == nil {
		err = c.WaitForApplesoft(40 * time.Second)
	}
	result := "ok"
	if err != nil {
		result = "error"
	}
	transcript.Emit(serialtrace.Event{Kind: "recovery", Operation: "Baud watchdog return", Result: result, Duration: time.Since(start)})
	if err == nil {
		fmt.Printf("9600-baud Applesoft prompt after %s\n", time.Since(start).Round(time.Millisecond))
	}
	return err
}

func negotiate(c *a2mon.Client, port serialMode, fault string, rate int, engine bool) (bool, error) {
	ctrl := byte(a2mon.Ctrl19200)
	if rate == 115200 {
		ctrl = a2mon.Ctrl115200
	}
	label := fmt.Sprintf("%d baud", rate)
	var nonce [4]byte
	before, err := c.Baud(a2mon.BaudQuery, nonce)
	if err != nil {
		return false, err
	}
	if before.Control != 0x1e || before.EntryControl != 0x1e || before.Command != 0x0b || before.State != 0 {
		return false, fmt.Errorf("unexpected 9600 UART state: %+v", before)
	}
	if _, err := rand.Read(nonce[:]); err != nil {
		return false, err
	}
	transcript.Emit(serialtrace.Event{Kind: "operation", Operation: label, Text: "Prepare at 9600, synchronize and confirm"})
	start := time.Now()
	var prepared a2mon.BaudState
	if engine {
		prepared, err = c.BaudPrepareV2(nonce, ctrl, a2mon.HSEngine)
	} else {
		prepared, err = c.Baud(a2mon.BaudPrepare, nonce)
	}
	if err != nil {
		return false, errors.Join(err, passiveRecovery(c, port))
	}
	if prepared != before {
		return false, errors.Join(fmt.Errorf("prepare state changed before acknowledgement: %+v", prepared), passiveRecovery(c, port))
	}
	if fault == "abandon" {
		return false, passiveRecovery(c, port)
	}
	if err := changeBaud(port, rate); err != nil {
		return false, errors.Join(err, passiveRecovery(c, port))
	}
	time.Sleep(125 * time.Millisecond)
	if fault == "bad-token" {
		nonce[0] ^= 1
		_, err := c.Baud(a2mon.BaudConfirm, nonce)
		if wantStatus(err, a2mon.StUnavail) != nil {
			err = fmt.Errorf("wrong confirmation token: %v", err)
		} else {
			err = nil
		}
		return false, errors.Join(err, passiveRecovery(c, port))
	}
	confirmed, err := c.Baud(a2mon.BaudConfirm, nonce)
	if err != nil {
		return false, errors.Join(err, passiveRecovery(c, port))
	}
	if confirmed.State != 2 || confirmed.Control != ctrl || confirmed.Command != 0x0b ||
		confirmed.EntryCommand != before.EntryCommand || confirmed.EntryControl != before.EntryControl {
		return false, errors.Join(fmt.Errorf("unexpected %d UART state: %+v", rate, confirmed), passiveRecovery(c, port))
	}
	transcript.Emit(serialtrace.Event{Kind: "session", Operation: label + " confirmed", Result: "ok", Duration: time.Since(start)})
	fmt.Printf("UART command $%02X/$%02X, control $%02X->$%02X, %d confirmed in %s\n",
		before.Command, confirmed.Command, before.Control, confirmed.Control, rate, time.Since(start).Round(time.Millisecond))
	return true, nil
}
