package wpuhil

import (
	"encoding/binary"
	"errors"
	"fmt"
	"hash/adler32"
	"io"
	"time"
)

// Fast data-plane profile v1 (host-emulated by a2wpuhil, zero card flashing).
//
// The reliable module-management control plane is the existing framed WPU
// protocol (LOAD_BEGIN/CHUNK/END, UNLOAD, RESET_ALL, EXEC_*).  The fast data
// plane keeps that control plane separate and replaces only the per-job guest
// transport with an unframed 16-byte register mailbox plus a 256-byte burst
// FIFO window:
//
//	$C0n0  r  ID0 = 'W' (0x57)
//	$C0n1  r  ID1 = 'F' (0x46)  fast data plane v1
//	$C0n2  r  ABI lo = 0x01
//	$C0n3  r  ABI hi = 0x00
//	$C0n4  r  STATUS: bit7 DONE, bit6 BUSY, bit5 ERR, bits4..0 error code
//	$C0n5  w  CTRL: bit7 START, bit1 CLEAR, bit0 RESET/ABORT (read last CTRL)
//	$C0n6  rw IN_LEN lo (u16 LE payload length)
//	$C0n7  rw IN_LEN hi
//	$C0n8  rw MODULE_ID b0 (u32 LE)
//	$C0n9  rw MODULE_ID b1
//	$C0nA  rw MODULE_ID b2
//	$C0nB  rw MODULE_ID b3
//	$C0nC  r  RESULT u32 LE (b0)
//	$C0nD  r  RESULT b1
//	$C0nE  r  RESULT b2
//	$C0nF  r  RESULT b3
//
// Burst FIFO window (card page window, offset 0x100..0x1FF in the tap):
// writes append input payload bytes in order; reads pop result bytes in
// order.  The window is a streaming port: the offset inside the page is the
// low byte of the burst pointer, so the guest can use a 256-byte indexed
// burst loop without per-byte framing, CRC or TXFREE polling.
//
// CTRL.START executes the module recorded in MODULE_ID over the staged FIFO
// input through the existing framed ROCK Bridge control path.  The bridge
// prepends the module's u32 length prefix for the adler32/rle workloads so
// the guest transfers only the raw payload.  Guest order is: burst-FIFO
// payload bytes, mailbox MODULE_ID/IN_LEN, then CTRL.START; START validates
// the staged byte count against IN_LEN before executing.
//
// Result-length ABI (no host-seeded output length): RESULT carries the scalar
// u32 result; CRC-32 and Adler-32 return no FIFO bytes, the SHA-256 mock
// (0x53) returns a fixed 32-byte digest, and RLE compress/decompress return
// the output byte count in RESULT (low 16 bits drainable over the FIFO).
//
// Per-module input maxima (enforced as FastErrTooBig before execution;
// 0x1000 FastMaxInput is the existing ROCK Bridge staged-EXEC ceiling):
//
//	CRC-32 0xA207            4096 B raw payload
//	Adler-32 0xA260          1020 B raw payload (4-byte prefix + 1020 = 1024;
//	                         the existing module's scratch slots start at
//	                         mem[1024], so 1021..1024 corrupt its checksum)
//	RLE compress 0xA261      4092 B raw payload (4-byte prefix + 4092 = 4096)
//	RLE decompress 0xA262    4092 B compressed input (prefix + 4092 = 4096)
//	SHA-256 mock 0x53        4096 B raw payload
const (
	FastID0 = 0x57 // 'W'
	FastID1 = 0x46 // 'F'
	FastABI = 0x0001

	FastRegID0    = 0x0
	FastRegID1    = 0x1
	FastRegABILo  = 0x2
	FastRegABIHi  = 0x3
	FastRegStatus = 0x4
	FastRegCtrl   = 0x5
	FastRegLenLo  = 0x6
	FastRegLenHi  = 0x7
	FastRegMod0   = 0x8
	FastRegMod1   = 0x9
	FastRegMod2   = 0xA
	FastRegMod3   = 0xB
	FastRegRes0   = 0xC
	FastRegRes1   = 0xD
	FastRegRes2   = 0xE
	FastRegRes3   = 0xF

	FastWindowLen = 16
)

const (
	FastStatusDone     = 0x80
	FastStatusBusy     = 0x40
	FastStatusErr      = 0x20
	FastStatusCodeMask = 0x1F

	FastCtrlStart = 0x80
	FastCtrlClear = 0x02
	FastCtrlReset = 0x01

	FastErrOK          = 0
	FastErrNoModule    = 1
	FastErrLength      = 2
	FastErrTooBig      = 3
	FastErrBridge      = 4
	FastErrBadResponse = 5

	FastMaxInput   = 4096 // existing ROCK Bridge staged EXEC ceiling
	FastFIFOPage   = 0x100
	FastFIFOWindow = 0x100
	FastChunk      = 230
)

// Module ids used by the fast data plane.
const (
	ModuleCRC32         = 0xA207 // host_cdc_daemon crc32 / crc32_len streaming module
	ModuleAdler32       = 0xA260 // firmware/wpu-runtime/workloads/adler32.wpuasm
	ModuleRLECompress   = 0xA261 // firmware/wpu-runtime/workloads/rle_compress.wpuasm
	ModuleRLEDecompress = 0xA262 // firmware/wpu-runtime/workloads/rle_decompress.wpuasm
)

var (
	ErrFastOverflow = errors.New("wpuhil: fast-plane burst FIFO overflow")
)

// FastCounters records fast-plane guest-facing traffic and bridge work.
type FastCounters struct {
	RegReads, RegWrites           uint64
	FifoInBytes, FifoOutBytes     uint64
	Loads, Unloads, Execs, Frames uint64
	ByteTransacts                 uint64
}

// FastPlane is the host-side unframed register-mailbox + burst-FIFO prototype.
// It sits in front of an existing Backend and translates submitted jobs into
// the reliable framed ROCK Bridge control/execution path, so installed Pico
// firmware is never modified.
type FastPlane struct {
	be      Backend
	timeout time.Duration
	seq     byte
	Log     io.Writer

	inLen     uint16
	moduleID  uint32
	result    uint32
	lastCtrl  byte
	status    byte
	fifoIn    []byte
	resultOut []byte
	outPos    int
	loaded    map[uint32]bool
	C         FastCounters
}

// NewFastPlane builds a fast data plane over be.
func NewFastPlane(be Backend, timeout time.Duration) *FastPlane {
	return &FastPlane{be: be, timeout: timeout, loaded: map[uint32]bool{}}
}

func (f *FastPlane) logf(format string, a ...any) {
	if f.Log != nil {
		fmt.Fprintf(f.Log, format+"\n", a...)
	}
}

// Read returns the byte at slot-window offset off (0..15).
func (f *FastPlane) Read(off byte) byte {
	off &= 0x0F
	f.C.RegReads++
	var v byte
	switch off {
	case FastRegID0:
		v = FastID0
	case FastRegID1:
		v = FastID1
	case FastRegABILo:
		v = byte(FastABI)
	case FastRegABIHi:
		v = byte(FastABI >> 8)
	case FastRegStatus:
		v = f.status
	case FastRegCtrl:
		v = f.lastCtrl
	case FastRegLenLo:
		v = byte(f.inLen)
	case FastRegLenHi:
		v = byte(f.inLen >> 8)
	case FastRegMod0:
		v = byte(f.moduleID)
	case FastRegMod1:
		v = byte(f.moduleID >> 8)
	case FastRegMod2:
		v = byte(f.moduleID >> 16)
	case FastRegMod3:
		v = byte(f.moduleID >> 24)
	case FastRegRes0:
		v = byte(f.result)
	case FastRegRes1:
		v = byte(f.result >> 8)
	case FastRegRes2:
		v = byte(f.result >> 16)
	case FastRegRes3:
		v = byte(f.result >> 24)
	default:
		v = 0xFF
	}
	f.logf("FR %X %02X", off, v)
	return v
}

// Write applies a slot-window mailbox store.
func (f *FastPlane) Write(off, val byte) {
	off &= 0x0F
	f.C.RegWrites++
	f.logf("FW %X %02X", off, val)
	switch off {
	case FastRegCtrl:
		f.lastCtrl = val
		switch {
		case val&FastCtrlReset != 0:
			f.resetDataPlane()
		case val&FastCtrlClear != 0:
			f.status &^= FastStatusDone | FastStatusErr
		case val&FastCtrlStart != 0:
			f.execute()
		}
	case FastRegLenLo:
		f.inLen = (f.inLen & 0xFF00) | uint16(val)
	case FastRegLenHi:
		f.inLen = (f.inLen & 0x00FF) | uint16(val)<<8
	case FastRegMod0:
		f.moduleID = (f.moduleID & 0xFFFFFF00) | uint32(val)
	case FastRegMod1:
		f.moduleID = (f.moduleID & 0xFFFF00FF) | uint32(val)<<8
	case FastRegMod2:
		f.moduleID = (f.moduleID & 0xFF00FFFF) | uint32(val)<<16
	case FastRegMod3:
		f.moduleID = (f.moduleID & 0x00FFFFFF) | uint32(val)<<24
	}
}

// ReadWindow reads the extended window (mailbox 0x00..0x0F plus burst FIFO
// aliases 0x100..0x1FF).  A FIFO read pops the next result byte.
func (f *FastPlane) ReadWindow(off uint16) byte {
	if off < FastWindowLen {
		return f.Read(byte(off))
	}
	if off >= FastFIFOPage && off < FastFIFOPage+FastFIFOWindow {
		b := f.BurstRead(1)
		if len(b) == 0 {
			return 0
		}
		return b[0]
	}
	return 0xFF
}

// WriteWindow writes the extended window (mailbox or burst FIFO input port).
func (f *FastPlane) WriteWindow(off uint16, val byte) {
	if off < FastWindowLen {
		f.Write(byte(off), val)
		return
	}
	if off >= FastFIFOPage && off < FastFIFOPage+FastFIFOWindow {
		_, _ = f.BurstWrite([]byte{val})
	}
}

// BurstWrite appends payload bytes to the burst FIFO input stream.
func (f *FastPlane) BurstWrite(data []byte) (int, error) {
	if len(f.fifoIn)+len(data) > FastMaxInput {
		return 0, ErrFastOverflow
	}
	f.fifoIn = append(f.fifoIn, data...)
	f.C.FifoInBytes += uint64(len(data))
	f.logf("FIFOW %d", len(data))
	return len(data), nil
}

// BurstRead pops up to n result bytes from the burst FIFO output stream.
func (f *FastPlane) BurstRead(n int) []byte {
	if n <= 0 || f.outPos >= len(f.resultOut) {
		return nil
	}
	end := f.outPos + n
	if end > len(f.resultOut) {
		end = len(f.resultOut)
	}
	b := append([]byte(nil), f.resultOut[f.outPos:end]...)
	f.outPos = end
	f.C.FifoOutBytes += uint64(len(b))
	f.logf("FIFOR %d", len(b))
	return b
}

// BurstAvailable reports how many result bytes remain.
func (f *FastPlane) BurstAvailable() int { return len(f.resultOut) - f.outPos }

// ModuleID returns the mailbox module id.
func (f *FastPlane) ModuleID() uint32 { return f.moduleID }

// Result returns the scalar mailbox result.
func (f *FastPlane) Result() uint32 { return f.result }

// Status returns the STATUS register value.
func (f *FastPlane) Status() byte { return f.status }

func (f *FastPlane) resetDataPlane() {
	f.inLen = 0
	f.moduleID = 0
	f.result = 0
	f.lastCtrl = 0
	f.status = 0
	f.fifoIn = nil
	f.resultOut = nil
	f.outPos = 0
}

func (f *FastPlane) fail(code byte) {
	f.status = FastStatusErr | (code & FastStatusCodeMask)
	f.result = 0
	f.resultOut = nil
	f.outPos = 0
}

func (f *FastPlane) translate(typ byte, payload []byte) (Frame, error) {
	f.seq++
	if f.seq == 0 {
		f.seq = 1
	}
	f.C.Frames++
	req := Frame{Type: typ, Seq: f.seq, Payload: payload}.Encode()
	rsp, err := f.be.Transact(req, f.timeout)
	if err != nil {
		return Frame{}, err
	}
	if rsp.Type == TFault {
		return rsp, fmt.Errorf("wpuhil: fast-plane %02x refused status %02x", typ, rsp.Status)
	}
	if rsp.Type != typ|RspBit || rsp.Status != StOK {
		return rsp, fmt.Errorf("wpuhil: fast-plane %02x answered type %02x status %02x",
			typ, rsp.Type, rsp.Status)
	}
	return rsp, nil
}

// LoadModule loads a module image over the existing reliable framed control
// plane (LOAD_BEGIN/LOAD_CHUNK/LOAD_END).  No firmware changes are needed.
func (f *FastPlane) LoadModule(id uint32, image []byte) error {
	if len(image) == 0 || len(image) > 0xFFFF {
		return fmt.Errorf("wpuhil: fast-plane module %08x bad image length %d", id, len(image))
	}
	pl := make([]byte, 6)
	binary.LittleEndian.PutUint32(pl[0:4], id)
	binary.LittleEndian.PutUint16(pl[4:6], uint16(len(image)))
	if _, err := f.translate(TLoadBegin, pl); err != nil {
		return err
	}
	for off := 0; off < len(image); off += FastChunk {
		end := off + FastChunk
		if end > len(image) {
			end = len(image)
		}
		part := image[off:end]
		p := make([]byte, 2+len(part))
		binary.LittleEndian.PutUint16(p[0:2], uint16(off))
		copy(p[2:], part)
		f.C.ByteTransacts += uint64(len(part))
		if _, err := f.translate(TLoadChunk, p); err != nil {
			return err
		}
	}
	if _, err := f.translate(TLoadEnd, nil); err != nil {
		return err
	}
	f.loaded[id] = true
	f.C.Loads++
	return nil
}

// UnloadModule removes a loaded module over the framed control plane.
func (f *FastPlane) UnloadModule(id uint32) error {
	pl := make([]byte, 4)
	binary.LittleEndian.PutUint32(pl, id)
	if _, err := f.translate(TUnload, pl); err != nil {
		return err
	}
	delete(f.loaded, id)
	f.C.Unloads++
	return nil
}

// ResetControlPlane clears all loaded modules and the bridge arena through the
// existing framed control plane (RESET_ALL).
func (f *FastPlane) ResetControlPlane() error {
	if _, err := f.translate(TResetAll, nil); err != nil {
		return err
	}
	f.loaded = map[uint32]bool{}
	return nil
}

// FastModuleMaxInput returns the prototype's per-module raw-payload limit.
// The bridge prepends a u32 length for the length-prefixed modules, so those
// limits subtract four bytes from the 4096-byte staged-EXEC window.  Adler-32
// is additionally capped at 1020 bytes because the checked-in adler32.wpuasm
// keeps three u32 scratch slots at mem[1024..1035] and its 4-byte prefix would
// otherwise overlap mem[1024] at the nominal 1024-byte trap limit.
func FastModuleMaxInput(id uint32) int {
	switch id {
	case ModuleAdler32:
		return 1020
	case ModuleRLECompress, ModuleRLEDecompress:
		return FastMaxInput - 4
	default:
		return FastMaxInput
	}
}

func moduleInput(id uint32, payload []byte) []byte {
	switch id {
	case ModuleAdler32, ModuleRLECompress, ModuleRLEDecompress:
		b := make([]byte, 4+len(payload))
		binary.LittleEndian.PutUint32(b[0:4], uint32(len(payload)))
		copy(b[4:], payload)
		return b
	default:
		return payload
	}
}

func (f *FastPlane) execModule(id uint32, in []byte, outMax int) (uint32, []byte, error) {
	pl := make([]byte, 8)
	binary.LittleEndian.PutUint32(pl[0:4], id)
	binary.LittleEndian.PutUint16(pl[4:6], uint16(len(in)))
	binary.LittleEndian.PutUint16(pl[6:8], uint16(outMax))
	if _, err := f.translate(TExecBegin, pl); err != nil {
		return 0, nil, err
	}
	for off := 0; off < len(in); off += FastChunk {
		end := off + FastChunk
		if end > len(in) {
			end = len(in)
		}
		part := in[off:end]
		p := make([]byte, 2+len(part))
		binary.LittleEndian.PutUint16(p[0:2], uint16(off))
		copy(p[2:], part)
		f.C.ByteTransacts += uint64(len(part))
		if _, err := f.translate(TExecChunk, p); err != nil {
			return 0, nil, err
		}
	}
	rsp, err := f.translate(TExecEnd, nil)
	if err != nil {
		return 0, nil, err
	}
	p := rsp.Payload
	if len(p) < 4 {
		return 0, nil, fmt.Errorf("wpuhil: fast-plane EXEC_END short payload %d", len(p))
	}
	result := binary.LittleEndian.Uint32(p[0:4])
	if id == ModuleSHA256 {
		// A2-2759 mock module returns the 32-byte digest directly.
		out := append([]byte(nil), p...)
		if len(out) < 32 {
			return 0, nil, fmt.Errorf("wpuhil: fast-plane sha256 digest short (%d)", len(out))
		}
		return result, out[:32], nil
	}
	if outMax > 252 {
		if len(p) < 6 {
			return 0, nil, fmt.Errorf("wpuhil: fast-plane staged EXEC_END short payload %d", len(p))
		}
		actual := int(binary.LittleEndian.Uint16(p[4:6]))
		out := make([]byte, 0, actual)
		for off := 0; off < actual; {
			n := FastChunk
			if actual-off < n {
				n = actual - off
			}
			rq := make([]byte, 4)
			binary.LittleEndian.PutUint16(rq[0:2], uint16(off))
			binary.LittleEndian.PutUint16(rq[2:4], uint16(n))
			rr, err := f.translate(TExecRead, rq)
			if err != nil {
				return 0, nil, err
			}
			if len(rr.Payload) < 2 {
				return 0, nil, fmt.Errorf("wpuhil: fast-plane EXEC_READ short payload %d", len(rr.Payload))
			}
			gotOff := int(binary.LittleEndian.Uint16(rr.Payload[0:2]))
			if gotOff != off {
				return 0, nil, fmt.Errorf("wpuhil: fast-plane EXEC_READ offset %d want %d", gotOff, off)
			}
			data := rr.Payload[2:]
			if len(data) > n {
				data = data[:n]
			}
			if len(data) == 0 {
				return 0, nil, fmt.Errorf("wpuhil: fast-plane EXEC_READ empty at %d", off)
			}
			out = append(out, data...)
			off += len(data)
		}
		return result, out, nil
	}
	var out []byte
	if len(p) > 4 {
		out = append([]byte(nil), p[4:]...)
	}
	return result, out, nil
}

func (f *FastPlane) execute() {
	f.result = 0
	f.resultOut = nil
	f.outPos = 0
	f.status = 0
	payload := f.fifoIn
	f.fifoIn = nil
	if f.inLen != uint16(len(payload)) {
		f.fail(FastErrLength)
		return
	}
	id := f.moduleID
	if !f.loaded[id] {
		f.fail(FastErrNoModule)
		return
	}
	if len(payload) > FastMaxInput || len(payload) > FastModuleMaxInput(id) {
		f.fail(FastErrTooBig)
		return
	}
	in := moduleInput(id, payload)
	outMax := 0
	if id == ModuleRLECompress || id == ModuleRLEDecompress {
		outMax = 4096
	}
	res, out, err := f.execModule(id, in, outMax)
	if err != nil {
		f.logf("FASTEXEC ERR id=%08x %v", id, err)
		f.fail(FastErrBridge)
		return
	}
	f.result = res
	f.resultOut = out
	f.outPos = 0
	f.status = FastStatusDone
	f.C.Execs++
	f.logf("FASTEXEC OK id=%08x in=%d result=%08x out=%d", id, len(payload), res, len(out))
}

// adler32Update is the Go reference used by the mock backend.
func adler32Update(data []byte) uint32 { return adler32.Checksum(data) }
