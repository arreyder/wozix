package wpuhil

import (
	"crypto/sha256"
	"encoding/binary"
	"hash/crc32"
	"sort"
	"time"
)

// Bridge hook types (firmware/wpu-runtime/include/wpu_rp2350_bridge.h).
const (
	TLoadBegin   = 0x20
	TLoadChunk   = 0x21
	TLoadEnd     = 0x22
	TExec        = 0x23
	TUnload      = 0x24
	TResetAll    = 0x25
	TListModules = 0x26
	TExecBegin   = 0x27
	TExecChunk   = 0x28
	TExecEnd     = 0x29
	TExecRead    = 0x2A
)

// MockBackend is a deterministic in-process model of the WPU firmware side
// of the bridge (A2-2221 `--mock` mode). It speaks the same wire frames as
// the RP2350 firmware and models the crc32.wpu module exercised by AT1:
// LOAD_BEGIN/CHUNK/END stage a module image, EXEC returns the CRC-32/IEEE
// of the staged input as a little-endian u32, UNLOAD drops the module.
// No device is opened; TTY paths are never consulted.
type MockBackend struct {
	BoardID uint16
	ABI     uint16
	Caps    uint32
	Slot    byte

	Transacts int

	loaded  map[uint32][]byte
	stageID uint32
	stage   []byte
	stageN  int

	execID     uint32
	execIn     []byte
	execLen    int
	execMaxOut int
	outStaged  []byte
	outPos     int
}

// NewMockBackend returns a mock answering as the known BoardA2Pico2 board.
func NewMockBackend() *MockBackend {
	return &MockBackend{
		BoardID: BoardA2Pico2,
		ABI:     0x0001,
		Caps:    0x0000000F,
		Slot:    6,
		loaded:  map[uint32][]byte{},
	}
}

func (m *MockBackend) Close() error { return nil }

func (m *MockBackend) capsPayload() []byte {
	p := make([]byte, 20)
	binary.LittleEndian.PutUint16(p[0:], m.BoardID)
	binary.LittleEndian.PutUint16(p[2:], m.ABI)
	binary.LittleEndian.PutUint32(p[4:], m.Caps)
	p[14] = m.Slot
	return p
}

func fault(seq, st byte) Frame { return Frame{Type: TFault, Seq: seq, Status: st} }

func rsp(t byte, seq byte, payload []byte) Frame {
	return Frame{Type: t | RspBit, Seq: seq, Status: StOK, Payload: payload}
}

// ModuleSHA256 is the A2-2759 mock module id ('S'): EXEC returns the
// 32-byte SHA-256 digest of the staged input.
const ModuleSHA256 = 0x53

func rleEncode(data []byte) []byte {
	out := make([]byte, 0, len(data)*2)
	for i := 0; i < len(data); {
		b := data[i]
		run := 1
		for i+run < len(data) && run < 255 && data[i+run] == b {
			run++
		}
		out = append(out, byte(run), b)
		i += run
	}
	return out
}

func rleDecode(pairs []byte) ([]byte, bool) {
	if len(pairs)%2 != 0 {
		return nil, false
	}
	out := make([]byte, 0, len(pairs))
	for i := 0; i < len(pairs); i += 2 {
		run := int(pairs[i])
		b := pairs[i+1]
		for k := 0; k < run; k++ {
			out = append(out, b)
		}
	}
	return out, true
}

func packResultOut(res uint32, out []byte, maxOut int) (payload []byte, stagedOut []byte, staged bool, st byte) {
	if maxOut > 252 {
		p := make([]byte, 6)
		binary.LittleEndian.PutUint32(p[0:4], res)
		binary.LittleEndian.PutUint16(p[4:6], uint16(len(out)))
		return p, out, true, 0
	}
	p := binary.LittleEndian.AppendUint32(nil, res)
	if maxOut > 0 {
		n := len(out)
		if n > maxOut {
			n = maxOut
		}
		p = append(p, out[:n]...)
	}
	return p, nil, false, 0
}

func splitLengthPrefixed(in []byte) ([]byte, bool) {
	if len(in) < 4 {
		return nil, false
	}
	n := int(binary.LittleEndian.Uint32(in[0:4]))
	if n < 0 || n > len(in)-4 {
		return nil, false
	}
	return in[4 : 4+n], true
}

func moduleExec(id uint32, in []byte, maxOut int) (payload []byte, stagedOut []byte, staged bool, st byte) {
	switch id {
	case ModuleSHA256:
		d := sha256.Sum256(in)
		return append([]byte(nil), d[:]...), nil, false, 0
	case ModuleAdler32:
		data, ok := splitLengthPrefixed(in)
		if !ok {
			return nil, nil, false, StBadLen
		}
		return binary.LittleEndian.AppendUint32(nil, adler32Update(data)), nil, false, 0
	case ModuleRLECompress:
		data, ok := splitLengthPrefixed(in)
		if !ok {
			return nil, nil, false, StBadLen
		}
		out := rleEncode(data)
		p, so, stg, fst := packResultOut(uint32(len(out)), out, maxOut)
		return p, so, stg, fst
	case ModuleRLEDecompress:
		data, ok := splitLengthPrefixed(in)
		if !ok {
			return nil, nil, false, StBadLen
		}
		out, ok := rleDecode(data)
		if !ok {
			return nil, nil, false, StBadLen
		}
		p, so, stg, fst := packResultOut(uint32(len(out)), out, maxOut)
		return p, so, stg, fst
	}
	return binary.LittleEndian.AppendUint32(nil, crc32.ChecksumIEEE(in)), nil, false, 0
}

// Transact parses req as firmware would (including CRC) and answers in-process.
// A2-2472: malformed/truncated or trailing-byte requests are rejected
// locally with a FAULT status matching the failing wire field instead of
// being misclassified as CRC errors or silently accepting trailing bytes.
func (m *MockBackend) Transact(req []byte, _ time.Duration) (Frame, error) {
	m.Transacts++
	var seq, typ byte
	if len(req) > 4 {
		typ, seq = req[3], req[4]
	}
	if len(req) == 0 {
		return fault(0, StBadLen), nil
	}
	if req[0] != Magic0 || (len(req) >= 2 && req[1] != Magic1) {
		return fault(seq, StBadMagic), nil
	}
	if len(req) < HdrLen {
		return fault(seq, StBadLen), nil
	}
	if req[2] != WireVer {
		return fault(seq, StBadVersion), nil
	}
	n := int(req[6]) | int(req[7])<<8
	if n > PayloadMax {
		return fault(seq, StBadLen), nil
	}
	total := HdrLen + n + CRCLen
	if len(req) != total {
		return fault(seq, StBadLen), nil
	}
	f, _, err := Parse(req)
	if err != nil {
		return fault(seq, StBadCRC), nil
	}
	p := f.Payload
	switch typ {
	case TPing:
		return rsp(typ, seq, nil), nil
	case TCaps:
		return rsp(typ, seq, m.capsPayload()), nil
	case TEcho:
		return rsp(typ, seq, append([]byte(nil), p...)), nil
	case TReset:
		m.loaded = map[uint32][]byte{}
		m.stage, m.execIn, m.outStaged = nil, nil, nil
		m.execMaxOut, m.outPos = 0, 0
		return Frame{Type: TReset | RspBit, Seq: seq, Status: StReset}, nil
	case TLoadBegin:
		if len(p) < 6 {
			return fault(seq, StBadLen), nil
		}
		m.stageID = binary.LittleEndian.Uint32(p)
		m.stageN = int(binary.LittleEndian.Uint16(p[4:]))
		m.stage = make([]byte, 0, m.stageN)
		return rsp(typ, seq, nil), nil
	case TLoadChunk:
		if len(p) < 2 {
			return fault(seq, StBadLen), nil
		}
		off := int(binary.LittleEndian.Uint16(p))
		for i, b := range p[2:] {
			for len(m.stage) <= off+i {
				m.stage = append(m.stage, 0)
			}
			m.stage[off+i] = b
		}
		return rsp(typ, seq, nil), nil
	case TLoadEnd:
		if len(m.stage) != m.stageN {
			return fault(seq, StBadLen), nil
		}
		m.loaded[m.stageID] = append([]byte(nil), m.stage...)
		m.stage, m.stageN = nil, 0
		return rsp(typ, seq, nil), nil
	case TExec:
		if len(p) < 8 {
			return fault(seq, StBadLen), nil
		}
		id := binary.LittleEndian.Uint32(p)
		inLen := int(binary.LittleEndian.Uint16(p[4:]))
		if _, ok := m.loaded[id]; !ok {
			return fault(seq, StBadType), nil
		}
		in := p[8:]
		if len(in) > inLen {
			in = in[:inLen]
		}
		maxOut := int(binary.LittleEndian.Uint16(p[6:]))
		out, _, _, st := moduleExec(id, in, maxOut)
		if st != 0 {
			return fault(seq, st), nil
		}
		return rsp(typ, seq, out), nil
	case TUnload:
		if len(p) < 4 {
			return fault(seq, StBadLen), nil
		}
		id := binary.LittleEndian.Uint32(p)
		if _, ok := m.loaded[id]; !ok {
			return fault(seq, StBadType), nil
		}
		delete(m.loaded, id)
		return rsp(typ, seq, nil), nil
	case TResetAll:
		m.loaded = map[uint32][]byte{}
		m.outStaged, m.outPos = nil, 0
		return rsp(typ, seq, nil), nil
	case TListModules:
		out := []byte{4, byte(len(m.loaded))}
		// Deterministic replay: map iteration order must not leak into
		// the module table (multi-module test slices compare exact bytes).
		ids := make([]uint32, 0, len(m.loaded))
		for id := range m.loaded {
			ids = append(ids, id)
		}
		sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
		for _, id := range ids {
			img := m.loaded[id]
			e := make([]byte, 10)
			binary.LittleEndian.PutUint32(e, id)
			binary.LittleEndian.PutUint16(e[4:], uint16(len(img)))
			e[8] = 0x01
			out = append(out, e...)
		}
		return rsp(typ, seq, out), nil
	case TExecBegin:
		if len(p) < 8 {
			return fault(seq, StBadLen), nil
		}
		m.execID = binary.LittleEndian.Uint32(p)
		m.execLen = int(binary.LittleEndian.Uint16(p[4:]))
		m.execMaxOut = int(binary.LittleEndian.Uint16(p[6:]))
		m.execIn = nil
		m.outStaged = nil
		m.outPos = 0
		return rsp(typ, seq, nil), nil
	case TExecChunk:
		if len(p) < 2 {
			return fault(seq, StBadLen), nil
		}
		off := int(binary.LittleEndian.Uint16(p))
		for i, b := range p[2:] {
			for len(m.execIn) <= off+i {
				m.execIn = append(m.execIn, 0)
			}
			m.execIn[off+i] = b
		}
		return rsp(typ, seq, nil), nil
	case TExecEnd:
		if _, ok := m.loaded[m.execID]; !ok || len(m.execIn) != m.execLen {
			return fault(seq, StBadType), nil
		}
		out, stagedOut, staged, st := moduleExec(m.execID, m.execIn, m.execMaxOut)
		if st != 0 {
			return fault(seq, st), nil
		}
		if staged {
			m.outStaged = stagedOut
		} else {
			m.outStaged = nil
		}
		m.outPos = 0
		return rsp(typ, seq, out), nil
	case TExecRead:
		if len(p) < 4 {
			return fault(seq, StBadLen), nil
		}
		off := int(binary.LittleEndian.Uint16(p))
		n := int(binary.LittleEndian.Uint16(p[2:]))
		if off != m.outPos || off > len(m.outStaged) {
			return fault(seq, StBadLen), nil
		}
		end := min(off+n, len(m.outStaged))
		data := append([]byte(nil), m.outStaged[off:end]...)
		m.outPos = end
		pl := binary.LittleEndian.AppendUint16(nil, uint16(off))
		return rsp(typ, seq, append(pl, data...)), nil
	}
	return fault(seq, StBadType), nil
}
