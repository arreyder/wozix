// Package bench parses apple2-lab benchmark output (simulator stdout and
// the on-target $0300 mailbox) into structured results.
package bench

import (
	"bufio"
	"encoding/hex"
	"errors"
	"fmt"
	"strconv"
	"strings"
)

// Row is one kernel measurement.
type Row struct {
	Kernel string  `json:"kernel"`
	Impl   string  `json:"impl"` // "c" or "asm"
	Cksum  uint16  `json:"cksum"`
	Cycles *uint64 `json:"cycles,omitempty"` // nil: no timer or overflow
	Ovf    bool    `json:"overflow,omitempty"`
	HW     int     `json:"hw_stack"`
	SW     int     `json:"sw_stack"`
}

// Run is a parsed benchmark run.
type Run struct {
	Toolchain   string `json:"toolchain"`
	CycleSource string `json:"cycle_source"`
	Rows        []Row  `json:"rows"`
	Fails       int    `json:"fails"`
	Complete    bool   `json:"complete"`
}

// Key identifies a kernel implementation.
func (r Row) Key() string { return r.Kernel + "/" + r.Impl }

// ParseOutput parses the line protocol printed by apps/bench/main.c.
func ParseOutput(s string) (*Run, error) {
	run := &Run{}
	sc := bufio.NewScanner(strings.NewReader(s))
	for sc.Scan() {
		f := strings.Fields(sc.Text())
		switch {
		case len(f) == 0:
		case f[0] == "A2LAB" && len(f) >= 3:
			run.Toolchain, run.CycleSource = f[1], f[2]
		case f[0] == "END" && len(f) == 2:
			n, err := strconv.Atoi(f[1])
			if err != nil {
				return nil, fmt.Errorf("bad END line %q", sc.Text())
			}
			run.Fails, run.Complete = n, true
		case len(f) == 6 && (f[1] == "c" || f[1] == "asm"):
			ck, err := strconv.ParseUint(f[2], 16, 16)
			if err != nil {
				return nil, fmt.Errorf("bad checksum in %q", sc.Text())
			}
			r := Row{Kernel: f[0], Impl: f[1], Cksum: uint16(ck)}
			switch f[3] {
			case "-":
			case "ovf":
				r.Ovf = true
			default:
				c, err := strconv.ParseUint(f[3], 10, 64)
				if err != nil {
					return nil, fmt.Errorf("bad cycles in %q", sc.Text())
				}
				r.Cycles = &c
			}
			r.HW, _ = strconv.Atoi(f[4])
			r.SW, _ = strconv.Atoi(f[5])
			run.Rows = append(run.Rows, r)
		}
	}
	if run.Toolchain == "" {
		return nil, errors.New("no A2LAB header line")
	}
	return run, nil
}

// Kernel ids/impls as written to the mailbox by platform_apple2.c.
var kernelNames = map[byte]string{0: "null", 1: "arith", 2: "sieve", 3: "str", 4: "copy"}
var toolNames = map[byte]string{0: "host", 1: "asm", 2: "cc65", 3: "llvm-mos"}

// Mailbox is the decoded $0300 test mailbox (docs/architecture/test-mailbox.md).
type Mailbox struct {
	Valid   bool   `json:"valid"`
	State   byte   `json:"state"` // 1 running, 2 done
	Fails   byte   `json:"fails"`
	Tool    string `json:"tool"`
	Payload string `json:"payload,omitempty"` // printable bytes at +8 (non-bench programs)
	Rows    []Row  `json:"rows,omitempty"`
}

const (
	cycNA  = 0xFFFFFFFF
	cycOvf = 0xFFFFFFFE
)

// DecodeMailbox decodes the hex dump captured by the MAME harness.
func DecodeMailbox(hexs string) (*Mailbox, error) {
	b, err := hex.DecodeString(hexs)
	if err != nil {
		return nil, err
	}
	if len(b) < 16 {
		return nil, errors.New("mailbox too short")
	}
	m := &Mailbox{Valid: string(b[0:4]) == "A2LB", State: b[4], Fails: b[5], Tool: toolNames[b[7]]}
	if !m.Valid {
		return m, nil
	}
	// Printable payload (HELLO/TEXT80/...) or bench entries (count in b[6]).
	if n := int(b[6]); n > 0 {
		for i := 0; i < n && 8+12*(i+1) <= len(b); i++ {
			e := b[8+12*i:]
			r := Row{Kernel: kernelNames[e[0]], Impl: map[byte]string{0: "c", 1: "asm"}[e[1]],
				Cksum: uint16(e[2]) | uint16(e[3])<<8, HW: int(e[8]), SW: int(e[9]) | int(e[10])<<8}
			c := uint64(e[4]) | uint64(e[5])<<8 | uint64(e[6])<<16 | uint64(e[7])<<24
			switch c {
			case cycNA:
			case cycOvf:
				r.Ovf = true
			default:
				r.Cycles = &c
			}
			m.Rows = append(m.Rows, r)
		}
	} else {
		var sb strings.Builder
		for _, c := range b[8:] {
			if c < 0x20 || c > 0x7E {
				break
			}
			sb.WriteByte(c)
		}
		m.Payload = sb.String()
	}
	return m, nil
}

// Mark is a timestamped write to the timing-mark byte.
type Mark struct {
	Value byte
	T     float64 // emulated seconds
}

// RegionCycles pairs marks (2k+1 -> 2k+2) and converts to CPU cycles at
// clock Hz. Unpaired or foreign writes (e.g. ProDOS touching $037C during
// boot) are ignored. Result index k is kernel row k.
func RegionCycles(marks []Mark, clock float64) map[int]uint64 {
	start := map[byte]float64{}
	out := map[int]uint64{}
	for _, m := range marks {
		if m.Value%2 == 1 {
			start[m.Value] = m.T
		} else if t0, ok := start[m.Value-1]; ok && m.Value > 0 {
			out[int(m.Value/2)-1] = uint64((m.T-t0)*clock + 0.5)
		}
	}
	return out
}
