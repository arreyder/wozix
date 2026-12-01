//go:build linux

package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"golang.org/x/sys/unix"
)

// FTDI latency management.
//
// ftdi_sio programs the FT232R receive latency timer from sysfs
// latency_timer (root to change) or, while the tty's ASYNC_LOW_LATENCY
// flag is set, 1 ms. That flag is in ASYNC_USR_MASK, so the device owner
// may change it with TIOCSSERIAL: no root and no system-wide state, and it
// is lost when the adapter is unplugged. a2hs changes it only while it
// holds the device lock, records the original in a state file first and
// restores it on exit and on SIGINT/SIGTERM. After an abnormal end
// (SIGKILL, crash, power loss of the host process) run
//   a2hs -port DEV latency restore
// which applies the recorded original and removes the state file; or
// unplug and replug the adapter, which also resets the flag.

// serial_struct (linux/serial.h) is 72 bytes on 64-bit; flags is the int
// at offset 16.
const (
	serialStructSize = 72
	serialFlagsOff   = 16
	asyncLowLatency  = 1 << 13
)

type latencyState struct {
	Device     string    `json:"device"`
	LowLatency bool      `json:"original_low_latency"`
	TimerMS    string    `json:"original_latency_timer_ms"`
	PID        int       `json:"pid"`
	At         time.Time `json:"changed_at"`
}

func stateFile(device string) string {
	real, _ := filepath.EvalSymlinks(device)
	return filepath.Join("build", "run", "a2hs-latency-"+filepath.Base(real)+".json")
}

func sysfsTimer(device string) string {
	real, _ := filepath.EvalSymlinks(device)
	b, _ := os.ReadFile(filepath.Join("/sys/bus/usb-serial/devices", filepath.Base(real), "latency_timer"))
	return strings.TrimSpace(string(b))
}

// lowLatency reads (set == nil) or sets the flag; returns the value now in effect.
func lowLatency(device string, set *bool) (bool, error) {
	f, err := os.OpenFile(device, os.O_RDWR|unix.O_NOCTTY|unix.O_NONBLOCK, 0)
	if err != nil {
		return false, err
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
		return false, fmt.Errorf("TIOCGSERIAL: %w", err)
	}
	flags := (*int32)(unsafe.Pointer(&ss[serialFlagsOff]))
	if set != nil {
		if *set {
			*flags |= asyncLowLatency
		} else {
			*flags &^= asyncLowLatency
		}
		if err := ioctl(unix.TIOCSSERIAL); err != nil {
			return false, fmt.Errorf("TIOCSSERIAL: %w", err)
		}
		if err := ioctl(unix.TIOCGSERIAL); err != nil {
			return false, err
		}
	}
	return *flags&asyncLowLatency != 0, nil
}

// acquireLock takes an exclusive, non-blocking flock for the session.
// A2_SERIAL_LOCK_HELD=1 means a wrapping script already holds it.
func acquireLock(path string) (func(), error) {
	if os.Getenv("A2_SERIAL_LOCK_HELD") == "1" || path == "none" {
		return func() {}, nil
	}
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return nil, err
	}
	f, err := os.OpenFile(path, os.O_RDONLY|os.O_CREATE, 0o644)
	if err != nil {
		return nil, err
	}
	if err := unix.Flock(int(f.Fd()), unix.LOCK_EX|unix.LOCK_NB); err != nil {
		f.Close()
		return nil, fmt.Errorf("serial device is owned by another session (%s): %w", path, err)
	}
	return func() { f.Close() }, nil
}

// onSignal runs the process cleanups (set by main).
var onSignal = func() {}

// applyLatency switches the adapter to 1 ms ("1") or the driver's stored
// timer ("default") after recording the original; the returned function
// restores it. "keep" changes nothing.
func applyLatency(device, mode string) (restore func() error, err error) {
	if mode == "" || mode == "keep" {
		return func() error { return nil }, nil
	}
	want := mode == "1"
	if !want && mode != "default" {
		return nil, fmt.Errorf("-latency keep|1|default, got %q", mode)
	}
	orig, err := lowLatency(device, nil)
	if err != nil {
		return nil, err
	}
	st := latencyState{Device: device, LowLatency: orig, TimerMS: sysfsTimer(device), PID: os.Getpid(), At: time.Now()}
	if _, err := os.Stat(stateFile(device)); err == nil {
		return nil, fmt.Errorf("%s exists: an earlier session did not restore the adapter; run `a2hs -port %s latency restore` first", stateFile(device), device)
	}
	b, _ := json.MarshalIndent(st, "", "  ")
	if err := os.MkdirAll(filepath.Dir(stateFile(device)), 0o755); err != nil {
		return nil, err
	}
	if err := os.WriteFile(stateFile(device), b, 0o644); err != nil {
		return nil, err
	}
	if _, err := lowLatency(device, &want); err != nil {
		return nil, err
	}
	fmt.Printf("adapter latency: low_latency %v -> %v, latency_timer %s -> %s ms (original recorded in %s)\n",
		orig, want, st.TimerMS, sysfsTimer(device), stateFile(device))
	done := false
	restore = func() error {
		if done {
			return nil
		}
		done = true
		return restoreLatency(device)
	}
	sig := make(chan os.Signal, 1)
	signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM, syscall.SIGHUP)
	go func() {
		s := <-sig
		fmt.Fprintf(os.Stderr, "a2hs: %v: closing the port and restoring the adapter\n", s)
		onSignal() // newest first: the open port closes before the restore
		os.Exit(130)
	}()
	return restore, nil
}

// restoreLatency applies the recorded original and removes the state file.
func restoreLatency(device string) error {
	b, err := os.ReadFile(stateFile(device))
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	var st latencyState
	if err := json.Unmarshal(b, &st); err != nil {
		return err
	}
	if _, err := lowLatency(device, &st.LowLatency); err != nil {
		return err
	}
	if got := sysfsTimer(device); got != st.TimerMS {
		return fmt.Errorf("latency_timer %s ms after restore, recorded %s ms", got, st.TimerMS)
	}
	fmt.Printf("adapter latency restored: low_latency %v, latency_timer %s ms\n", st.LowLatency, st.TimerMS)
	return os.Remove(stateFile(device))
}

func ftdiLatency(device, action string) error {
	switch action {
	case "show":
	case "restore":
		return restoreLatency(device)
	case "on", "off":
		v := action == "on"
		if _, err := lowLatency(device, &v); err != nil {
			return err
		}
	default:
		return errors.New("latency on|off|show|restore")
	}
	v, err := lowLatency(device, nil)
	if err != nil {
		return err
	}
	fmt.Printf("%s: ASYNC_LOW_LATENCY=%v latency_timer=%s ms\n", device, v, sysfsTimer(device))
	return nil
}

// ---- host cost sampling: own CPU time and the adapter's USB host
// controller interrupts (/proc/interrupts is world-readable; the
// controller is shared, so callers compare against an idle baseline).

type hostSample struct {
	cpu  time.Duration
	irqs uint64
	at   time.Time
}

func usbIRQName(device string) string {
	real, _ := filepath.EvalSymlinks(device)
	p, _ := filepath.EvalSymlinks(filepath.Join("/sys/class/tty", filepath.Base(real), "device"))
	for ; p != "/" && p != "."; p = filepath.Dir(p) {
		if strings.HasPrefix(filepath.Base(p), "usb") {
			return filepath.Base(filepath.Dir(p)) // PCI address of the controller
		}
	}
	return ""
}

func sampleHost(pci string) hostSample {
	var ru unix.Rusage
	unix.Getrusage(unix.RUSAGE_SELF, &ru)
	s := hostSample{at: time.Now(), cpu: time.Duration(ru.Utime.Nano() + ru.Stime.Nano())}
	if pci == "" {
		return s
	}
	b, _ := os.ReadFile("/proc/interrupts")
	for _, line := range strings.Split(string(b), "\n") {
		if !strings.Contains(line, pci) || !strings.Contains(line, "xhci") {
			continue
		}
		for _, f := range strings.Fields(line)[1:] {
			if n, err := strconv.ParseUint(f, 10, 64); err == nil {
				s.irqs += n
			} else {
				break
			}
		}
	}
	return s
}

type hostCost struct {
	Seconds    float64 `json:"seconds"`
	CPUms      float64 `json:"host_cpu_ms"`
	CPUPercent float64 `json:"host_cpu_percent"`
	IRQs       uint64  `json:"usb_controller_irqs"`
	IRQPerSec  float64 `json:"usb_controller_irqs_per_second"`
}

func (a hostSample) to(b hostSample) hostCost {
	s := b.at.Sub(a.at).Seconds()
	c := b.cpu - a.cpu
	return hostCost{Seconds: s, CPUms: float64(c.Microseconds()) / 1000, CPUPercent: 100 * c.Seconds() / s,
		IRQs: b.irqs - a.irqs, IRQPerSec: float64(b.irqs-a.irqs) / s}
}
