// Package vio65 is a research prototype of VirtIO-65: a small
// request/completion interface between the Apple IIe (driver side) and an
// intelligent peripheral (device side), designed so one driver and one
// message format work over different transports:
//
//	V1  framed serial (the existing SSC link): requests and completions are
//	    CRC-checked frames; the device side runs on the host or a card.
//	V2  memory-mapped FIFO on an A2Pico-class card: 16 slot registers at
//	    $C0n0-$C0nF, an optional 2 KiB $C800 window, and /IRQ. No DMA.
//
// It is NOT VirtIO and claims no compatibility with it; it borrows the
// principles (feature negotiation, bounded submission and completion
// queues, tags, notification suppression, reset semantics, transport
// independence). docs/research/virtio65.md is the specification and the
// measurements.
package vio65

import (
	"encoding/binary"
	"errors"
	"fmt"
)

// Descriptor is one request, 8 bytes on every transport:
// dev, op, tag, flags, len (LE16), arg (LE16).
// Data for writes follows the descriptor (serial) or goes through the
// data port / $C800 window (FIFO).
type Descriptor struct {
	Dev, Op, Tag, Flags byte
	Len, Arg            uint16
}

// Completion is one result, 6 bytes: dev, tag, status, flags, len (LE16).
type Completion struct {
	Dev, Tag, Status, Flags byte
	Len                     uint16
	Data                    []byte
}

// Status codes. Every request completes exactly once with one of these,
// including requests cancelled or discarded by a reset.
const (
	StOK        = 0x00
	StBadOp     = 0x01 // unknown device or operation
	StBadArg    = 0x02 // out-of-range argument or length
	StIOError   = 0x03 // backend failure
	StCancelled = 0x04 // cancelled before it ran
	StReset     = 0x05 // discarded by a device reset
	StBusy      = 0x06 // device refused for now; retry later
)

// Flags in a descriptor.
const (
	FlWrite  = 0x01 // data travels driver -> device
	FlNoIRQ  = 0x02 // do not raise an interrupt for this completion
	FlCancel = 0x80 // this descriptor cancels the request with tag Tag
)

// Feature bits (32-bit word, negotiated once after reset).
const (
	FeatIRQ      = 1 << 0 // device can raise /IRQ on completions
	FeatWindow   = 1 << 1 // $C800 data window (FIFO transport)
	FeatCancel   = 1 << 2 // cancellation of queued requests
	FeatEventIdx = 1 << 3 // interrupt only when CQ goes non-empty (suppression)
	FeatMulti    = 1 << 4 // more than one logical device behind one slot
)

// Device operations, per device class. Classes share the op space
// 0x00-0x0F for common operations.
const (
	OpInfo  = 0x00 // returns device class, capacity, limits
	OpRead  = 0x01 // block: read block Arg (Len bytes, usually 512)
	OpWrite = 0x02 // block: write block Arg
	OpFlush = 0x03 // block: make preceding writes durable
	OpRecv  = 0x04 // stream/socket: up to Len bytes
	OpSend  = 0x05 // stream/socket: Len bytes
)

var ErrFull = errors.New("vio65: submission queue full")
var ErrNotReady = errors.New("vio65: device not negotiated")

func (d Descriptor) Encode() [8]byte {
	var b [8]byte
	b[0], b[1], b[2], b[3] = d.Dev, d.Op, d.Tag, d.Flags
	binary.LittleEndian.PutUint16(b[4:], d.Len)
	binary.LittleEndian.PutUint16(b[6:], d.Arg)
	return b
}

func DecodeDescriptor(b []byte) (Descriptor, error) {
	if len(b) < 8 {
		return Descriptor{}, fmt.Errorf("vio65: short descriptor (%d bytes)", len(b))
	}
	return Descriptor{b[0], b[1], b[2], b[3], binary.LittleEndian.Uint16(b[4:]), binary.LittleEndian.Uint16(b[6:])}, nil
}

func (c Completion) Header() [6]byte {
	var b [6]byte
	b[0], b[1], b[2], b[3] = c.Dev, c.Tag, c.Status, c.Flags
	binary.LittleEndian.PutUint16(b[4:], c.Len)
	return b
}

// Backend is a logical device behind a transport: a RAM block device, a
// remote filesystem, a socket service, entropy, a compute service. The
// same Backend runs behind either transport. Handle may complete later
// (Pending) to model asynchronous work; Poll then returns it.
type Backend interface {
	Class() byte
	Features() uint32
	Handle(d Descriptor, data []byte) (c Completion, pending bool)
	Poll() []Completion
	Cancel(tag byte) bool // true if the request had not started
	Reset()               // discard all outstanding work
}

// Transport is the driver's whole view of a device: the same calls for
// serial frames and for a register FIFO.
type Transport interface {
	Negotiate(want uint32) (got uint32, depth int, err error)
	Submit(d Descriptor, data []byte) error // ErrFull = backpressure
	Reap() (Completion, bool)               // next completion, if any
	Notify()                                // doorbell; transports may batch
	Reset() error
	Cost() Cost
}

// Cost is the transport's accounting, converted to 6502 cycles with the
// per-operation figures in costs.go (measured where marked there).
type Cost struct {
	RegReads, RegWrites int // FIFO: $C0nX accesses
	WindowBytes         int // FIFO: bytes moved through $C800
	WireBytes           int // serial: bytes on the line
	Frames              int // serial: frames sent + received
	Interrupts          int
	Cycles              int // estimated 6502 cycles spent by the driver
}
