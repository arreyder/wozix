package main

import (
	"errors"
	"syscall"
	"testing"

	"go.bug.st/serial"
)

type interruptedDrain struct {
	drains int
	mode   *serial.Mode
	result error
}

func (p *interruptedDrain) Drain() error {
	p.drains++
	if p.drains == 1 {
		return syscall.EINTR
	}
	return p.result
}

func (p *interruptedDrain) SetMode(mode *serial.Mode) error {
	p.mode = mode
	return nil
}

func TestChangeBaudRetriesInterruptedDrain(t *testing.T) {
	p := &interruptedDrain{}
	if err := changeBaud(p, 9600); err != nil {
		t.Fatal(err)
	}
	if p.drains != 2 || p.mode == nil || p.mode.BaudRate != 9600 {
		t.Fatalf("drains = %d, mode = %+v", p.drains, p.mode)
	}

	p = &interruptedDrain{result: syscall.EIO}
	if err := changeBaud(p, 9600); !errors.Is(err, syscall.EIO) || p.mode != nil {
		t.Fatalf("err = %v, mode = %+v", err, p.mode)
	}
}
