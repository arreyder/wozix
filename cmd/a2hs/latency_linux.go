//go:build linux

package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"unsafe"

	"golang.org/x/sys/unix"
)

// serial_struct (linux/serial.h) is 72 bytes on 64-bit; flags is the int
// at offset 16. ASYNC_LOW_LATENCY is in ASYNC_USR_MASK, so the device's
// owner may set it without CAP_SYS_ADMIN. ftdi_sio then programs the
// FT232R latency timer to 1 ms; clearing it restores the stored value.
const (
	serialStructSize = 72
	serialFlagsOff   = 16
	asyncLowLatency  = 1 << 13
)

func ftdiLatency(device, action string) error {
	f, err := os.OpenFile(device, os.O_RDWR|unix.O_NOCTTY|unix.O_NONBLOCK, 0)
	if err != nil {
		return err
	}
	defer f.Close()
	var ss [serialStructSize]byte
	ioctl := func(req uintptr) error {
		if _, _, e := unix.Syscall(unix.SYS_IOCTL, f.Fd(), req, uintptr(unsafe.Pointer(&ss[0]))); e != 0 {
			return e
		}
		return nil
	}
	if err := ioctl(unix.TIOCGSERIAL); err != nil {
		return fmt.Errorf("TIOCGSERIAL: %w", err)
	}
	flags := (*int32)(unsafe.Pointer(&ss[serialFlagsOff]))
	switch action {
	case "on":
		*flags |= asyncLowLatency
	case "off":
		*flags &^= asyncLowLatency
	case "show":
	default:
		return fmt.Errorf("latency on|off|show")
	}
	if action != "show" {
		if err := ioctl(unix.TIOCSSERIAL); err != nil {
			return fmt.Errorf("TIOCSSERIAL: %w", err)
		}
		if err := ioctl(unix.TIOCGSERIAL); err != nil {
			return err
		}
	}
	real, _ := filepath.EvalSymlinks(device)
	timer, _ := os.ReadFile(filepath.Join("/sys/bus/usb-serial/devices", filepath.Base(real), "latency_timer"))
	fmt.Printf("%s: ASYNC_LOW_LATENCY=%v latency_timer=%s ms\n", device, *flags&asyncLowLatency != 0, strings.TrimSpace(string(timer)))
	return nil
}
