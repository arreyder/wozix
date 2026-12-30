package wpuhil

import (
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"strconv"
	"strings"
	"time"
)

// ReplayCorpus is a deterministic trace/corpus of WPU command steps replayed
// through RegFile against a Backend (the MockBackend in `--mock` CI mode).
// Each step sends one frame (or performs one control action) and verifies
// the response type/status/payload. See DefaultCorpusJSON for the format
// and testdata/replay_corpus.json for a file-backed corpus.
type ReplayCorpus struct {
	Name  string       `json:"name"`
	Steps []ReplayStep `json:"steps"`
}

// ReplayStep is one corpus entry. PayloadHex/PayloadASCII is the raw frame
// payload unless the step type has a structured builder (LOAD/EXEC/UNLOAD),
// in which case ModuleID/Offset/TotalLen shape the payload from Data*.
type ReplayStep struct {
	Name string `json:"name"`
	Op   string `json:"op,omitempty"` // "", "frame", "soft_reset", "bad_crc_ping"

	Type         int     `json:"type,omitempty"`
	PayloadHex   string  `json:"payload_hex,omitempty"`
	PayloadASCII string  `json:"payload_ascii,omitempty"`
	ModuleID     *uint32 `json:"module_id,omitempty"`
	Offset       int     `json:"offset,omitempty"`
	TotalLen     int     `json:"total_len,omitempty"`
	DataHex      string  `json:"data_hex,omitempty"`
	DataASCII    string  `json:"data_ascii,omitempty"`

	ExpectType         *int   `json:"expect_type,omitempty"`
	ExpectStatus       *int   `json:"expect_status,omitempty"`
	ExpectPayloadHex   string `json:"expect_payload_hex,omitempty"`
	ExpectPayloadASCII string `json:"expect_payload_ascii,omitempty"`
	// ExpectCRC32, when set (e.g. "0xCBF43926"), requires the first four
	// response payload bytes to be that CRC-32/IEEE little-endian.
	ExpectCRC32 string `json:"expect_crc32,omitempty"`
}

// StepResult is the outcome of one replayed step.
type StepResult struct {
	Name       string        `json:"name"`
	Pass       bool          `json:"pass"`
	Detail     string        `json:"detail"`
	Duration   time.Duration `json:"duration_ns"`
	Type       byte          `json:"type,omitempty"`
	Status     byte          `json:"status,omitempty"`
	PayloadHex string        `json:"payload_hex,omitempty"`
}

// ReplayReport summarizes one corpus run.
type ReplayReport struct {
	Corpus    string        `json:"corpus"`
	Steps     []StepResult  `json:"steps"`
	Passed    int           `json:"passed"`
	Failed    int           `json:"failed"`
	Elapsed   time.Duration `json:"elapsed_ns"`
	Counters  Counters      `json:"counters"`
	Transacts int           `json:"transacts,omitempty"`
}

func (r ReplayReport) OK() bool { return r.Failed == 0 }

// LoadCorpus parses and validates a corpus JSON document. Malformed or
// truncated JSON, trailing JSON values, unknown fields/ops, malformed hex,
// out-of-range wire fields, duplicate/empty step names, or conflicting
// payload selectors are rejected before Replay runs any step (A2-2472).
func LoadCorpus(b []byte) (ReplayCorpus, error) {
	var c ReplayCorpus
	dec := json.NewDecoder(strings.NewReader(string(b)))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&c); err != nil {
		return ReplayCorpus{}, fmt.Errorf("wpuhil: replay corpus: %w", err)
	}
	var trailing json.RawMessage
	if err := dec.Decode(&trailing); !errors.Is(err, io.EOF) {
		if err == nil {
			return ReplayCorpus{}, fmt.Errorf("wpuhil: replay corpus: unexpected trailing JSON value")
		}
		return ReplayCorpus{}, fmt.Errorf("wpuhil: replay corpus: trailing data: %w", err)
	}
	if err := validateCorpus(c); err != nil {
		return ReplayCorpus{}, err
	}
	return c, nil
}

func validateCorpus(c ReplayCorpus) error {
	if strings.TrimSpace(c.Name) == "" {
		return fmt.Errorf("wpuhil: replay corpus has no name")
	}
	if len(c.Steps) == 0 {
		return fmt.Errorf("wpuhil: replay corpus has no steps")
	}
	seen := make(map[string]bool, len(c.Steps))
	for i, s := range c.Steps {
		where := fmt.Sprintf("step %d (%q)", i, s.Name)
		if strings.TrimSpace(s.Name) == "" {
			return fmt.Errorf("wpuhil: replay corpus %s has no name", where)
		}
		if seen[s.Name] {
			return fmt.Errorf("wpuhil: replay corpus duplicate step name %q", s.Name)
		}
		seen[s.Name] = true
		switch s.Op {
		case "", "frame", "soft_reset", "bad_crc_ping":
		default:
			return fmt.Errorf("wpuhil: replay corpus %s has unknown op %q", where, s.Op)
		}
		if s.Type < 0 || s.Type > 255 {
			return fmt.Errorf("wpuhil: replay corpus %s type %d out of range 0..255", where, s.Type)
		}
		if s.ExpectType != nil && (*s.ExpectType < 0 || *s.ExpectType > 255) {
			return fmt.Errorf("wpuhil: replay corpus %s expect_type %d out of range 0..255", where, *s.ExpectType)
		}
		if s.ExpectStatus != nil && (*s.ExpectStatus < 0 || *s.ExpectStatus > 255) {
			return fmt.Errorf("wpuhil: replay corpus %s expect_status %d out of range 0..255", where, *s.ExpectStatus)
		}
		if s.PayloadHex != "" && s.PayloadASCII != "" {
			return fmt.Errorf("wpuhil: replay corpus %s sets both payload_hex and payload_ascii", where)
		}
		if s.DataHex != "" && s.DataASCII != "" {
			return fmt.Errorf("wpuhil: replay corpus %s sets both data_hex and data_ascii", where)
		}
		for _, f := range []struct{ name, value string }{
			{"payload_hex", s.PayloadHex},
			{"data_hex", s.DataHex},
			{"expect_payload_hex", s.ExpectPayloadHex},
		} {
			if f.value == "" {
				continue
			}
			if _, err := hex.DecodeString(f.value); err != nil {
				return fmt.Errorf("wpuhil: replay corpus %s invalid %s: %w", where, f.name, err)
			}
		}
		if s.ExpectCRC32 != "" {
			if _, err := strconv.ParseUint(strings.TrimSpace(s.ExpectCRC32), 0, 32); err != nil {
				return fmt.Errorf("wpuhil: replay corpus %s invalid expect_crc32 %q", where, s.ExpectCRC32)
			}
		}
		if s.ModuleID != nil {
			if s.Offset < 0 || s.Offset > 0xFFFF {
				return fmt.Errorf("wpuhil: replay corpus %s offset %d out of range 0..65535", where, s.Offset)
			}
			if s.TotalLen < 0 || s.TotalLen > 0xFFFF {
				return fmt.Errorf("wpuhil: replay corpus %s total_len %d out of range 0..65535", where, s.TotalLen)
			}
		}
	}
	return nil
}

func stepData(s ReplayStep) ([]byte, error) {
	if s.DataHex != "" && s.DataASCII != "" {
		return nil, fmt.Errorf("both data_hex and data_ascii set")
	}
	if s.DataHex != "" {
		b, err := hex.DecodeString(s.DataHex)
		if err != nil {
			return nil, fmt.Errorf("data_hex: %w", err)
		}
		return b, nil
	}
	return []byte(s.DataASCII), nil
}

func (s ReplayStep) payload() ([]byte, error) {
	data, err := stepData(s)
	if err != nil {
		return nil, err
	}
	if s.ModuleID != nil {
		if s.Offset < 0 || s.Offset > 0xFFFF {
			return nil, fmt.Errorf("offset %d out of range 0..65535", s.Offset)
		}
		if s.TotalLen < 0 || s.TotalLen > 0xFFFF {
			return nil, fmt.Errorf("total_len %d out of range 0..65535", s.TotalLen)
		}
		if len(data) > 0xFFFF {
			return nil, fmt.Errorf("data length %d exceeds 65535", len(data))
		}
		id := binary.LittleEndian.AppendUint32(nil, *s.ModuleID)
		switch byte(s.Type) {
		case TLoadBegin:
			n := s.TotalLen
			if n == 0 {
				n = len(data)
			}
			return binary.LittleEndian.AppendUint16(id, uint16(n)), nil
		case TLoadChunk, TExecChunk, TExecRead:
			return append(binary.LittleEndian.AppendUint16(nil, uint16(s.Offset)), data...), nil
		case TExecBegin:
			p := binary.LittleEndian.AppendUint16(id, uint16(len(data)))
			return binary.LittleEndian.AppendUint16(p, 0), nil
		case TExec:
			p := binary.LittleEndian.AppendUint16(id, uint16(len(data)))
			p = binary.LittleEndian.AppendUint16(p, 0)
			return append(p, data...), nil
		case TUnload:
			return id, nil
		}
	}
	if s.PayloadHex != "" && s.PayloadASCII != "" {
		return nil, fmt.Errorf("both payload_hex and payload_ascii set")
	}
	if s.PayloadHex != "" {
		b, err := hex.DecodeString(s.PayloadHex)
		if err != nil {
			return nil, fmt.Errorf("payload_hex: %w", err)
		}
		return b, nil
	}
	return []byte(s.PayloadASCII), nil
}

// Replay runs corpus through rf (built over any Backend) and verifies each
// expectation. Output frames are drained from the register window exactly
// as a 65C02 guest driver would: RXCNT then RX bytes.
func Replay(rf *RegFile, corpus ReplayCorpus) ReplayReport {
	rep := ReplayReport{Corpus: corpus.Name}
	start := time.Now()
	var seq byte
	send := func(b []byte) {
		for _, v := range b {
			rf.Write(RegTX, v)
		}
	}
	drain := func() (Frame, error) {
		var buf []byte
		for i := 0; i < 100000; i++ {
			for n := int(rf.Read(RegRXCnt)); n > 0; n-- {
				buf = append(buf, rf.Read(RegRX))
			}
			if l := FrameLen(buf); l > 0 && len(buf) >= l {
				f, _, err := Parse(buf)
				return f, err
			}
		}
		return Frame{}, fmt.Errorf("no response frame (rx %x)", buf)
	}
	for _, s := range corpus.Steps {
		t0 := time.Now()
		res := StepResult{Name: s.Name}
		fail := func(format string, a ...any) {
			res.Pass = false
			res.Detail = fmt.Sprintf(format, a...)
		}
		switch s.Op {
		case "soft_reset":
			rf.Write(RegCtrl, CtrlSoftReset)
			st, n := rf.Read(RegStatus), rf.Read(RegRXCnt)
			res.Type, res.Status = TReset|RspBit, st
			if st != StReset || n != 0 {
				fail("soft_reset: status=%02x rxcnt=%d want status=%02x rxcnt=0", st, n, StReset)
			} else {
				res.Pass = true
				res.Detail = "status=08 rxcnt=0"
			}
		case "", "frame", "bad_crc_ping":
			seq++
			typ := byte(s.Type)
			if s.Op == "bad_crc_ping" {
				typ = TPing
			}
			payload, err := s.payload()
			if err != nil {
				fail("payload: %v", err)
				break
			}
			enc := Frame{Type: typ, Seq: seq, Payload: payload}.Encode()
			if s.Op == "bad_crc_ping" {
				enc[len(enc)-1] ^= 0xFF
			}
			send(enc)
			f, err := drain()
			if err != nil {
				fail("drain: %v", err)
				break
			}
			res.Type, res.Status = f.Type, f.Status
			res.PayloadHex = hex.EncodeToString(f.Payload)
			if f.Seq != seq {
				fail("seq=%d want %d", f.Seq, seq)
				break
			}
			if s.ExpectType != nil && int(f.Type) != *s.ExpectType {
				fail("type=%02x want %02x", f.Type, *s.ExpectType)
				break
			}
			if s.ExpectStatus != nil && int(f.Status) != *s.ExpectStatus {
				fail("status=%02x want %02x", f.Status, *s.ExpectStatus)
				break
			}
			if s.ExpectPayloadHex != "" {
				want, err := hex.DecodeString(s.ExpectPayloadHex)
				if err != nil {
					fail("bad expect_payload_hex %q: %v", s.ExpectPayloadHex, err)
					break
				}
				if string(f.Payload) != string(want) {
					fail("payload=%x want %x", f.Payload, want)
					break
				}
			}
			if s.ExpectPayloadASCII != "" && string(f.Payload) != s.ExpectPayloadASCII {
				fail("payload=%q want %q", f.Payload, s.ExpectPayloadASCII)
				break
			}
			if s.ExpectCRC32 != "" {
				w64, err := strconv.ParseUint(strings.TrimSpace(s.ExpectCRC32), 0, 32)
				if err != nil {
					fail("bad expect_crc32 %q", s.ExpectCRC32)
					break
				}
				want := uint32(w64)
				if len(f.Payload) < 4 || binary.LittleEndian.Uint32(f.Payload) != want {
					fail("crc32 payload=%x want %08x", f.Payload, want)
					break
				}
			}
			res.Pass = true
			res.Detail = fmt.Sprintf("type=%02x status=%02x payload=%x", f.Type, f.Status, f.Payload)
		default:
			fail("unknown op %q", s.Op)
		}
		res.Duration = time.Since(t0)
		if res.Pass {
			rep.Passed++
		} else {
			rep.Failed++
		}
		rep.Steps = append(rep.Steps, res)
	}
	rep.Elapsed = time.Since(start)
	rep.Counters = rf.C
	if m, ok := any(rf.be).(*MockBackend); ok {
		rep.Transacts = m.Transacts
	}
	return rep
}

// DefaultCorpusJSON is the built-in AT1-shaped corpus: PING/CAPS/ECHO,
// crc32 module LOAD+EXEC ("123456789" -> 0xCBF43926), bad-CRC FAULT,
// UNLOAD + exec-after-unload refusal, LIST, and soft reset.
const DefaultCorpusJSON = `{
  "name": "builtin-at1",
  "steps": [
    {"name": "ping", "type": 1, "expect_type": 129, "expect_status": 0},
    {"name": "caps", "type": 2, "expect_type": 130, "expect_status": 0,
     "expect_payload_hex": "010001000f000000000000000000060000000000"},
    {"name": "echo", "type": 3, "payload_hex": "deadbeef", "expect_type": 131,
     "expect_status": 0, "expect_payload_hex": "deadbeef"},
    {"name": "load_begin", "type": 32, "module_id": 84, "total_len": 11, "expect_status": 0},
    {"name": "load_chunk", "type": 33, "module_id": 84, "offset": 0, "data_ascii": "crc32.wpu!!", "expect_status": 0},
    {"name": "load_end", "type": 34, "expect_status": 0},
    {"name": "exec_123456789", "type": 35, "module_id": 84, "data_ascii": "123456789",
     "expect_status": 0, "expect_crc32": "0xCBF43926", "expect_payload_hex": "2639f4cb"},
    {"name": "exec_empty", "type": 35, "module_id": 84, "expect_status": 0,
     "expect_crc32": "0x00000000"},
    {"name": "exec_abc", "type": 35, "module_id": 84, "data_ascii": "abc",
     "expect_status": 0, "expect_crc32": "0x352441C2"},
    {"name": "bad_crc_ping", "op": "bad_crc_ping", "expect_type": 240, "expect_status": 5},
    {"name": "list_loaded", "type": 38, "expect_status": 0},
    {"name": "unload", "type": 36, "module_id": 84, "expect_status": 0},
    {"name": "exec_after_unload", "type": 35, "module_id": 84, "data_ascii": "123456789",
     "expect_type": 240, "expect_status": 3},
    {"name": "list_empty", "type": 38, "expect_status": 0, "expect_payload_hex": "0400"},
    {"name": "soft_reset", "op": "soft_reset"}
  ]
}`

// DefaultCorpus parses DefaultCorpusJSON.
func DefaultCorpus() (ReplayCorpus, error) { return LoadCorpus([]byte(DefaultCorpusJSON)) }
