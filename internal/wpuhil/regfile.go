package wpuhil

import (
	"errors"
	"fmt"
	"io"
	"sync"
	"time"
)

// Register offsets inside the 16-byte slot window (wpu_abi.h WPU_REG_*).
const (
	RegID0     = 0x0
	RegID1     = 0x1
	RegABILo   = 0x2
	RegABIHi   = 0x3
	RegStatus  = 0x4
	RegCtrl    = 0x5
	RegTX      = 0x6
	RegRX      = 0x7
	RegRXCnt   = 0x8
	RegTXFree  = 0x9
	RegIRQ     = 0xA
	RegScratch = 0xF

	CtrlSoftReset = 0x01
	CtrlIRQEnable = 0x02
)

// Counters are the bridge's own fault and traffic counters.
type Counters struct {
	Reads, Writes           uint64
	FramesForwarded         uint64
	FramesRefused           uint64 // type not on the allowlist (not forwarded)
	FramesMalformedLocal    uint64 // bad magic/version/length rejected before forwarding
	Timeouts, IOErrors      uint64
	RXUnderflow, TXOverflow uint64
	SoftResets              uint64
}

// RegFile is the emulated WPU v0.1 register window. All methods are safe for
// concurrent use; accesses are serialised, as on the slot bus.
type RegFile struct {
	mu      sync.Mutex
	be      Backend
	timeout time.Duration
	allow   [256]bool
	abi     uint16
	status  byte
	irq     byte
	scratch byte
	tx      []byte
	rx      []byte
	skip    int  // bytes still to discard from a frame rejected at its header
	junk    bool // inside a run of non-frame bytes (counted once)
	C       Counters
	Log     io.Writer // optional per-access trace: "R off val" / "W off val"
}

// NewRegFile builds the register file over be. abi is reported at +2/+3
// (taken from the device's CAPS answer at start-up).
func NewRegFile(be Backend, abi uint16, timeout time.Duration) *RegFile {
	return &RegFile{be: be, abi: abi, timeout: timeout, allow: DefaultAllow}
}

// SetAllow replaces the frame-type allowlist.
func (r *RegFile) SetAllow(a [256]bool) { r.mu.Lock(); r.allow = a; r.mu.Unlock() }

func sat(n int) byte {
	if n > 255 {
		return 255
	}
	return byte(n)
}

// Read returns the value the 65C02 sees at window offset off.
func (r *RegFile) Read(off byte) byte {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.C.Reads++
	var v byte
	switch off & 0x0F {
	case RegID0:
		v = Magic0
	case RegID1:
		v = Magic1
	case RegABILo:
		v = byte(r.abi)
	case RegABIHi:
		v = byte(r.abi >> 8)
	case RegStatus:
		v = r.status
	case RegCtrl:
		v = 0
	case RegTX:
		v = 0xFF
	case RegRX:
		if len(r.rx) == 0 {
			r.C.RXUnderflow++
			v = 0
		} else {
			v = r.rx[0]
			r.rx = r.rx[1:]
		}
	case RegRXCnt:
		v = sat(len(r.rx))
	case RegTXFree:
		v = sat(FrameMax - len(r.tx))
	case RegIRQ:
		v = r.irq
	case RegScratch:
		v = r.scratch
	default:
		v = 0xFF
	}
	if r.Log != nil {
		fmt.Fprintf(r.Log, "R %X %02X\n", off&0x0F, v)
	}
	return v
}

// Write applies a 65C02 store of val at window offset off.
func (r *RegFile) Write(off, val byte) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.C.Writes++
	if r.Log != nil {
		fmt.Fprintf(r.Log, "W %X %02X\n", off&0x0F, val)
	}
	switch off & 0x0F {
	case RegCtrl:
		if val&CtrlIRQEnable != 0 {
			r.irq |= CtrlIRQEnable
		} else {
			r.irq &^= CtrlIRQEnable
		}
		if val&CtrlSoftReset != 0 {
			r.skip, r.junk = 0, false
			r.softReset()
		}
	case RegTX:
		if len(r.tx) >= FrameMax {
			r.C.TXOverflow++
			return
		}
		if r.skip > 0 {
			r.skip--
			return
		}
		r.tx = append(r.tx, val)
		r.pump()
	case RegIRQ:
		r.irq &^= val &^ CtrlIRQEnable // write-1-to-acknowledge pending bits
	case RegScratch:
		r.scratch = val
	}
}

// softReset flushes both FIFOs and sends a protocol RESET, waiting for ACK.
func (r *RegFile) softReset() {
	r.C.SoftResets++
	r.tx, r.rx = r.tx[:0], r.rx[:0]
	f, err := r.be.Transact(Frame{Type: TReset, Seq: 0}.Encode(), r.timeout)
	r.status = r.result(f, err)
}

func (r *RegFile) result(f Frame, err error) byte {
	switch {
	case errors.Is(err, ErrTimeout):
		r.C.Timeouts++
		return StBridgeTimeout
	case err != nil:
		r.C.IOErrors++
		return StBridgeIO
	}
	return f.Status
}

// localFault queues a FAULT frame the guest can read, as the firmware would.
func (r *RegFile) localFault(seq, st byte) {
	r.status = st
	r.rx = append(r.rx, Frame{Type: TFault, Seq: seq, Status: st}.Encode()...)
}

// pump acts once the TX buffer holds a frame header or a whole frame.
func (r *RegFile) pump() {
	t := r.tx
	if t[0] != Magic0 || (len(t) >= 2 && t[1] != Magic1) {
		// Fail closed: never forward bytes that cannot start a frame. A
		// run of such bytes counts once; a stray 'W' restarts the scan.
		if !r.junk {
			r.C.FramesMalformedLocal++
			r.junk = true
		}
		r.status = StBadMagic
		if len(t) == 2 && t[1] == Magic0 {
			r.tx = append(r.tx[:0], Magic0)
		} else {
			r.tx = r.tx[:0]
		}
		return
	}
	r.junk = false
	if len(t) < HdrLen {
		return
	}
	seq := t[4]
	n := int(t[6]) | int(t[7])<<8
	if t[2] != WireVer {
		r.C.FramesMalformedLocal++
		r.tx = r.tx[:0] // resync on the next byte, as wpu_proto does
		r.localFault(seq, StBadVersion)
		return
	}
	if n > PayloadMax {
		r.C.FramesMalformedLocal++
		r.tx = r.tx[:0]
		r.localFault(seq, StBadLen)
		return
	}
	if !r.allow[t[3]] {
		r.C.FramesRefused++
		r.tx = r.tx[:0]
		r.skip = n + CRCLen
		r.localFault(seq, StBridgeRefused)
		return
	}
	if len(t) < HdrLen+n+CRCLen {
		return
	}
	// Complete frame: forward unchanged, even with a bad CRC, so the
	// firmware's own FAULT/resync path is what the guest exercises.
	req := append([]byte(nil), t...)
	r.tx = r.tx[:0]
	r.C.FramesForwarded++
	f, err := r.be.Transact(req, r.timeout)
	r.status = r.result(f, err)
	if err == nil {
		r.rx = append(r.rx, f.Encode()...)
	}
}
