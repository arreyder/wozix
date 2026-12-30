package wpuhil

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

// Backend carries one request frame to the device and returns its response.
type Backend interface {
	Transact(req []byte, timeout time.Duration) (Frame, error)
	Close() error
}

// ErrTimeout is returned when no matching response frame arrived in time.
var ErrTimeout = errors.New("wpuhil: backend response timeout")

// StreamBackend speaks WPU frames over a raw byte-stream file descriptor
// (a /dev/ttyACM* CDC port or a host_cdc_daemon PTY).
type StreamBackend struct {
	f       *os.File
	lock    *os.File
	buf     []byte
	Dropped int // bytes skipped while resynchronising on the response stream
	Stray   int // complete frames that did not answer the request
}

// DeviceOpts controls the safety checks of OpenDevice.
type DeviceOpts struct {
	LockPath string // extra flock(2) file; "" means only the tty's own flock
	AllowPTY bool   // accept /dev/pts/N (the host_cdc_daemon twin)
}

// CheckDevicePath refuses everything but a USB-CDC port (and, with AllowPTY,
// a pseudo-terminal). /dev/ttyUSB* (the bench's FTDI serial console) is
// rejected by name.
func CheckDevicePath(p string, allowPTY bool) error {
	clean := filepath.Clean(p)
	switch {
	case strings.HasPrefix(clean, "/dev/ttyACM"):
		return nil
	case allowPTY && strings.HasPrefix(clean, "/dev/pts/"):
		return nil
	case strings.HasPrefix(clean, "/dev/ttyUSB"):
		return fmt.Errorf("wpuhil: %s is the bench serial console, never a HIL backend", clean)
	}
	return fmt.Errorf("wpuhil: refusing device %q (only /dev/ttyACM*%s)", clean,
		map[bool]string{true: " or /dev/pts/*", false: ""}[allowPTY])
}

// OpenDevice opens a CDC port for exclusive HIL use. It takes a non-blocking
// flock on the optional lock file and on the tty itself, sets TIOCEXCL, and
// puts the line in raw 8N1 at 115200 with HUPCL cleared, so closing never
// toggles DTR. No code path ever selects 1200 baud (the RP2350 BOOTSEL
// "touch"), opens a mass-storage volume or writes flash.
func OpenDevice(path string, o DeviceOpts) (*StreamBackend, error) {
	if err := CheckDevicePath(path, o.AllowPTY); err != nil {
		return nil, err
	}
	b := &StreamBackend{}
	if o.LockPath != "" {
		lf, err := os.OpenFile(o.LockPath, os.O_RDWR|os.O_CREATE, 0o644)
		if err != nil {
			return nil, err
		}
		if err := syscall.Flock(int(lf.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
			lf.Close()
			return nil, fmt.Errorf("wpuhil: lock %s is held by another owner: %w", o.LockPath, err)
		}
		b.lock = lf
	}
	f, err := os.OpenFile(path, os.O_RDWR|syscall.O_NOCTTY|syscall.O_NONBLOCK, 0)
	if err != nil {
		b.Close()
		return nil, err
	}
	b.f = f
	fd := f.Fd()
	if err := syscall.Flock(int(fd), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		b.Close()
		return nil, fmt.Errorf("wpuhil: %s is already owned (flock): %w", path, err)
	}
	if err := ioctl(fd, syscall.TIOCEXCL, 0); err != nil {
		b.Close()
		return nil, fmt.Errorf("wpuhil: TIOCEXCL on %s: %w", path, err)
	}
	if err := setRaw(fd); err != nil {
		b.Close()
		return nil, err
	}
	return b, nil
}

// NewStreamBackend wraps an already-open stream (tests).
func NewStreamBackend(f *os.File) *StreamBackend { return &StreamBackend{f: f} }

func ioctl(fd uintptr, req uintptr, arg uintptr) error {
	if _, _, e := syscall.Syscall(syscall.SYS_IOCTL, fd, req, arg); e != 0 {
		return e
	}
	return nil
}

// hilBaud is the only rate this package ever programs. A CDC device ignores
// it; it exists so a line left at 1200 by some other tool is moved away from
// the BOOTSEL trigger rate, never toward it.
const hilBaud = syscall.B115200

func setRaw(fd uintptr) error {
	var t syscall.Termios
	if err := ioctl(fd, syscall.TCGETS, uintptr(unsafe.Pointer(&t))); err != nil {
		return fmt.Errorf("wpuhil: TCGETS: %w", err)
	}
	t.Iflag = 0
	t.Oflag = 0
	t.Lflag = 0
	t.Cflag = syscall.CS8 | syscall.CREAD | syscall.CLOCAL | hilBaud // HUPCL cleared
	t.Ispeed, t.Ospeed = hilBaud, hilBaud
	t.Cc[syscall.VMIN] = 1 // with O_NONBLOCK: EAGAIN, not a 0-byte EOF, when idle
	t.Cc[syscall.VTIME] = 0
	if err := ioctl(fd, syscall.TCSETS, uintptr(unsafe.Pointer(&t))); err != nil {
		return fmt.Errorf("wpuhil: TCSETS: %w", err)
	}
	return nil
}

// Close releases the tty, its flock and the lock file.
func (b *StreamBackend) Close() error {
	var err error
	if b.f != nil {
		err = b.f.Close()
		b.f = nil
	}
	if b.lock != nil {
		b.lock.Close()
		b.lock = nil
	}
	return err
}

// Transact writes req and returns the first well-formed frame that answers it:
// same sequence number, with the response bit set, or a FAULT.
func (b *StreamBackend) Transact(req []byte, timeout time.Duration) (Frame, error) {
	nw, err := b.f.Write(req)
	if err != nil {
		return Frame{}, err
	}
	if nw != len(req) {
		return Frame{}, io.ErrShortWrite
	}
	var seq byte
	if len(req) > 4 {
		seq = req[4]
	}
	deadline := time.Now().Add(timeout)
	chunk := make([]byte, 512)
	for {
		for {
			f, used, ok := b.next()
			if !ok {
				break
			}
			b.buf = b.buf[used:]
			if f.Seq == seq && (f.Type&RspBit != 0) {
				return f, nil
			}
			b.Stray++
		}
		if time.Now().After(deadline) {
			return Frame{}, ErrTimeout
		}
		_ = b.f.SetReadDeadline(deadline)
		n, err := b.f.Read(chunk)
		if n > 0 {
			b.buf = append(b.buf, chunk[:n]...)
			continue
		}
		if err != nil && !errors.Is(err, syscall.EAGAIN) && !errors.Is(err, os.ErrDeadlineExceeded) {
			if errors.Is(err, syscall.EIO) || errors.Is(err, io.EOF) { // PTY peer not yet/no longer open
				time.Sleep(time.Millisecond)
				continue
			}
			return Frame{}, err
		}
		time.Sleep(200 * time.Microsecond)
	}
}

// next extracts one frame from the receive buffer, resynchronising on magic.
func (b *StreamBackend) next() (Frame, int, bool) {
	for len(b.buf) > 0 {
		if b.buf[0] != Magic0 || (len(b.buf) > 1 && b.buf[1] != Magic1) {
			b.buf = b.buf[1:]
			b.Dropped++
			continue
		}
		n := FrameLen(b.buf)
		if n > FrameMax {
			b.buf = b.buf[1:]
			b.Dropped++
			continue
		}
		if n == 0 || len(b.buf) < n {
			return Frame{}, 0, false
		}
		f, used, err := Parse(b.buf)
		if err != nil {
			b.buf = b.buf[1:]
			b.Dropped++
			continue
		}
		return f, used, true
	}
	return Frame{}, 0, false
}
