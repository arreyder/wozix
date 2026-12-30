package wpuhil

import (
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"strings"
	"time"
)

// FastReplayCorpus is a deterministic register/FIFO trace for the unframed
// fast data plane.  Module images are loaded over the separate framed
// management control plane; every guest-visible action goes through the
// 16-byte mailbox or the 256-byte burst FIFO window.
type FastReplayCorpus struct {
	Name  string           `json:"name"`
	Steps []FastReplayStep `json:"steps"`
}

// FastReplayStep is one mailbox/FIFO/control-plane action.
type FastReplayStep struct {
	Name        string  `json:"name"`
	Op          string  `json:"op"`
	Offset      *int    `json:"offset,omitempty"`
	Value       *int    `json:"value,omitempty"`
	DataHex     string  `json:"data_hex,omitempty"`
	Length      int     `json:"length,omitempty"`
	ModuleID    *uint32 `json:"module_id,omitempty"`
	ImageHex    string  `json:"image_hex,omitempty"`
	ExpectValue *int    `json:"expect_value,omitempty"`
	ExpectHex   string  `json:"expect_hex,omitempty"`
	ExpectError bool    `json:"expect_error,omitempty"`
}

// FastStepResult is one replayed step outcome.
type FastStepResult struct {
	Name     string        `json:"name"`
	Pass     bool          `json:"pass"`
	Detail   string        `json:"detail"`
	Duration time.Duration `json:"duration_ns"`
}

// FastReplayReport summarizes one fast-replay run.
type FastReplayReport struct {
	Corpus  string           `json:"corpus"`
	Steps   []FastStepResult `json:"steps"`
	Passed  int              `json:"passed"`
	Failed  int              `json:"failed"`
	Elapsed time.Duration    `json:"elapsed_ns"`
	C       FastCounters     `json:"counters"`
}

// OK reports whether every step passed.
func (r FastReplayReport) OK() bool { return r.Failed == 0 }

// LoadFastCorpus parses and strictly validates a fast replay corpus.
func LoadFastCorpus(b []byte) (FastReplayCorpus, error) {
	var c FastReplayCorpus
	dec := json.NewDecoder(strings.NewReader(string(b)))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&c); err != nil {
		return FastReplayCorpus{}, fmt.Errorf("wpuhil: fast replay corpus: %w", err)
	}
	var trailing json.RawMessage
	if err := dec.Decode(&trailing); !errors.Is(err, io.EOF) {
		if err == nil {
			return FastReplayCorpus{}, fmt.Errorf("wpuhil: fast replay corpus: unexpected trailing JSON value")
		}
		return FastReplayCorpus{}, fmt.Errorf("wpuhil: fast replay corpus: trailing data: %w", err)
	}
	if err := validateFastCorpus(c); err != nil {
		return FastReplayCorpus{}, err
	}
	return c, nil
}

func validateFastCorpus(c FastReplayCorpus) error {
	if strings.TrimSpace(c.Name) == "" {
		return fmt.Errorf("wpuhil: fast replay corpus has no name")
	}
	if len(c.Steps) == 0 {
		return fmt.Errorf("wpuhil: fast replay corpus has no steps")
	}
	seen := map[string]bool{}
	for i, s := range c.Steps {
		where := fmt.Sprintf("step %d (%q)", i, s.Name)
		if strings.TrimSpace(s.Name) == "" {
			return fmt.Errorf("wpuhil: fast replay corpus %s has no name", where)
		}
		if seen[s.Name] {
			return fmt.Errorf("wpuhil: fast replay corpus duplicate step name %q", s.Name)
		}
		seen[s.Name] = true
		switch s.Op {
		case "reset", "clear", "write_reg", "read_reg", "fifo_write", "fifo_read",
			"load", "unload", "reset_all":
		default:
			return fmt.Errorf("wpuhil: fast replay corpus %s has unknown op %q", where, s.Op)
		}
		if s.Offset != nil && (*s.Offset < 0 || *s.Offset >= FastWindowLen) {
			return fmt.Errorf("wpuhil: fast replay corpus %s offset %d out of range 0..15", where, *s.Offset)
		}
		if s.Value != nil && (*s.Value < 0 || *s.Value > 255) {
			return fmt.Errorf("wpuhil: fast replay corpus %s value %d out of range 0..255", where, *s.Value)
		}
		if s.ExpectValue != nil && (*s.ExpectValue < 0 || *s.ExpectValue > 255) {
			return fmt.Errorf("wpuhil: fast replay corpus %s expect_value %d out of range 0..255", where, *s.ExpectValue)
		}
		if s.Op == "write_reg" || s.Op == "read_reg" {
			if s.Offset == nil {
				return fmt.Errorf("wpuhil: fast replay corpus %s missing offset", where)
			}
		}
		if s.Op == "write_reg" && s.Value == nil {
			return fmt.Errorf("wpuhil: fast replay corpus %s missing value", where)
		}
		if s.DataHex != "" {
			if _, err := hex.DecodeString(s.DataHex); err != nil {
				return fmt.Errorf("wpuhil: fast replay corpus %s invalid data_hex: %w", where, err)
			}
		}
		if s.ExpectHex != "" {
			if _, err := hex.DecodeString(s.ExpectHex); err != nil {
				return fmt.Errorf("wpuhil: fast replay corpus %s invalid expect_hex: %w", where, err)
			}
		}
		if s.Length < 0 || s.Length > FastMaxInput {
			return fmt.Errorf("wpuhil: fast replay corpus %s length %d out of range", where, s.Length)
		}
		if s.Op == "fifo_read" && (s.Length <= 0 || s.Length > FastMaxInput) {
			return fmt.Errorf("wpuhil: fast replay corpus %s invalid fifo_read length %d", where, s.Length)
		}
		if s.Op == "load" {
			if s.ModuleID == nil {
				return fmt.Errorf("wpuhil: fast replay corpus %s missing module_id", where)
			}
			if s.ImageHex == "" {
				return fmt.Errorf("wpuhil: fast replay corpus %s missing image_hex", where)
			}
			if _, err := hex.DecodeString(s.ImageHex); err != nil {
				return fmt.Errorf("wpuhil: fast replay corpus %s invalid image_hex: %w", where, err)
			}
		}
		if s.Op == "unload" && s.ModuleID == nil {
			return fmt.Errorf("wpuhil: fast replay corpus %s missing module_id", where)
		}
	}
	return nil
}

// ReplayFast runs the corpus through fp and verifies every expectation.
func ReplayFast(fp *FastPlane, c FastReplayCorpus) FastReplayReport {
	rep := FastReplayReport{Corpus: c.Name}
	start := time.Now()
	for _, s := range c.Steps {
		t0 := time.Now()
		res := FastStepResult{Name: s.Name}
		fail := func(format string, a ...any) {
			res.Pass = false
			res.Detail = fmt.Sprintf(format, a...)
		}
		switch s.Op {
		case "reset":
			fp.Write(FastRegCtrl, FastCtrlReset)
			if st := fp.Status(); st != 0 {
				fail("reset status=%02x want 00", st)
			} else {
				res.Pass, res.Detail = true, "status=00"
			}
		case "clear":
			fp.Write(FastRegCtrl, FastCtrlClear)
			res.Pass, res.Detail = true, fmt.Sprintf("status=%02x", fp.Status())
		case "write_reg":
			off, val := byte(*s.Offset), byte(*s.Value)
			fp.Write(off, val)
			res.Pass, res.Detail = true, fmt.Sprintf("W %X %02X", off, val)
		case "read_reg":
			off := byte(*s.Offset)
			v := fp.Read(off)
			res.Detail = fmt.Sprintf("R %X %02X", off, v)
			if s.ExpectValue != nil && int(v) != *s.ExpectValue {
				fail("R %X %02X want %02X", off, v, *s.ExpectValue)
			} else {
				res.Pass = true
			}
		case "fifo_write":
			data, err := hex.DecodeString(s.DataHex)
			if err != nil {
				fail("data_hex: %v", err)
				break
			}
			if _, err := fp.BurstWrite(data); err != nil {
				fail("fifo_write: %v", err)
				break
			}
			res.Pass, res.Detail = true, fmt.Sprintf("fifo_out=%d", len(data))
		case "fifo_read":
			got := fp.BurstRead(s.Length)
			res.Detail = fmt.Sprintf("fifo_in=%d", len(got))
			if len(got) != s.Length {
				fail("fifo_read got %d want %d", len(got), s.Length)
				break
			}
			if s.ExpectHex != "" {
				want, err := hex.DecodeString(s.ExpectHex)
				if err != nil {
					fail("expect_hex: %v", err)
					break
				}
				if string(got) != string(want) {
					fail("fifo_read mismatch got=%x want=%x", got, want)
					break
				}
				res.Detail += " match"
			}
			res.Pass = true
		case "load":
			img, err := hex.DecodeString(s.ImageHex)
			if err != nil {
				fail("image_hex: %v", err)
				break
			}
			err = fp.LoadModule(*s.ModuleID, img)
			if s.ExpectError {
				if err == nil {
					fail("load succeeded but expect_error set")
				} else {
					res.Pass, res.Detail = true, "refused: "+err.Error()
				}
				break
			}
			if err != nil {
				fail("load: %v", err)
				break
			}
			res.Pass, res.Detail = true, fmt.Sprintf("loaded id=%08x len=%d", *s.ModuleID, len(img))
		case "unload":
			if err := fp.UnloadModule(*s.ModuleID); err != nil {
				fail("unload: %v", err)
				break
			}
			res.Pass, res.Detail = true, fmt.Sprintf("unloaded id=%08x", *s.ModuleID)
		case "reset_all":
			if err := fp.ResetControlPlane(); err != nil {
				fail("reset_all: %v", err)
				break
			}
			res.Pass, res.Detail = true, "control plane reset"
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
	rep.C = fp.C
	return rep
}
