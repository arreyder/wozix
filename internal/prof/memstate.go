package prof

import (
	"fmt"
	"strconv"
	"strings"
)

// MemState models the enhanced IIe soft switches that decide where an
// instruction fetch comes from (Apple IIe Technical Reference, ch. 4-5),
// plus the RAMWorks bank register ($C073, write-only).
//
// It is driven by watchpoint events on $C000-$C0FF. Limitations: $CFFF
// (which releases the $C800 window) is outside the watched page, so the
// $C800 owner is inferred from the last $Cn00 page executed; the language
// card write-enable latch only affects writes and is modelled loosely.
type MemState struct {
	Store80, RamRd, RamWrt, IntCX, AltZP, SlotC3, Page2, HiRes bool
	LCRam, LCBank2, LCWrite, lcPre                             bool
	RWBank                                                     byte
	C8Owner                                                    int // slot whose $C800 ROM was last selected (0 = internal/unknown)
}

// PowerOn is the state after a cold reset.
func PowerOn() MemState { return MemState{LCBank2: true} }

// ApplySnapshot applies an "@S k=v ..." line written by the harness when a
// trace starts mid-run (status switches are readable; RWBank was tracked
// by a write tap since boot).
func (m *MemState) ApplySnapshot(line string) error {
	for _, kv := range strings.Fields(strings.TrimPrefix(line, "@S")) {
		k, v, ok := strings.Cut(kv, "=")
		if !ok {
			return fmt.Errorf("bad snapshot field %q", kv)
		}
		n, err := strconv.ParseUint(v, 16, 8)
		if err != nil {
			return fmt.Errorf("bad snapshot value %q", kv)
		}
		b := n != 0
		switch k {
		case "lcbank2":
			m.LCBank2 = b
		case "lcram":
			m.LCRam = b
		case "ramrd":
			m.RamRd = b
		case "ramwrt":
			m.RamWrt = b
		case "intcx":
			m.IntCX = b
		case "altzp":
			m.AltZP = b
		case "slotc3":
			m.SlotC3 = b
		case "store80":
			m.Store80 = b
		case "page2":
			m.Page2 = b
		case "hires":
			m.HiRes = b
		case "rwbank":
			m.RWBank = byte(n)
		}
	}
	return nil
}

// Apply updates the state for one I/O access. It returns true when the
// RAMWorks bank changed.
func (m *MemState) Apply(e *Event) (bankChanged bool) {
	a := e.Addr
	switch {
	case e.Write && a <= 0xC00B:
		on := a&1 == 1
		switch a &^ 1 {
		case 0xC000:
			m.Store80 = on
		case 0xC002:
			m.RamRd = on
		case 0xC004:
			m.RamWrt = on
		case 0xC006:
			m.IntCX = on // $C006 SETSLOTCXROM (off), $C007 SETINTCXROM (on)
		case 0xC008:
			m.AltZP = on
		case 0xC00A:
			m.SlotC3 = on // $C00A internal C3 ROM, $C00B slot C3 ROM
		}
	case a == 0xC054 || a == 0xC055:
		m.Page2 = a == 0xC055
	case a == 0xC056 || a == 0xC057:
		m.HiRes = a == 0xC057
	case a == 0xC071 || a == 0xC073:
		if e.Write && m.RWBank != e.Data {
			m.RWBank = e.Data
			return true
		}
	case a >= 0xC080 && a <= 0xC08F:
		m.LCBank2 = a&8 == 0
		m.LCRam = a&3 == 0 || a&3 == 3
		if a&1 == 0 {
			m.LCWrite, m.lcPre = false, false
		} else if !e.Write {
			if m.lcPre {
				m.LCWrite = true
			}
			m.lcPre = true
		} else {
			m.lcPre = false
		}
	}
	return false
}

// StackKey names the physical stack page ($0100-$01FF): ALTZP selects the
// aux copy, in the current RAMWorks bank. maux gives each process its own
// bank and so its own stack.
func (m *MemState) StackKey() string {
	if m.AltZP {
		return m.auxBank()
	}
	return "main"
}

func (m *MemState) auxBank() string { return fmt.Sprintf("aux.b%02X", m.RWBank) }

// Context names the memory an instruction at pc is fetched from.
func (m *MemState) Context(pc uint16) string {
	switch {
	case pc < 0x0200:
		if m.AltZP {
			return m.auxBank()
		}
		return "main"
	case pc < 0xC000:
		aux := m.RamRd
		if m.Store80 && (pc >= 0x0400 && pc < 0x0800 || m.HiRes && pc >= 0x2000 && pc < 0x4000) {
			aux = m.Page2
		}
		if aux {
			return m.auxBank()
		}
		return "main"
	case pc < 0xC100:
		return "io"
	case pc < 0xD000:
		if m.IntCX {
			return "intcx"
		}
		slot := int(pc>>8) & 0x0F
		if pc < 0xC800 {
			if slot == 3 && !m.SlotC3 {
				return "intcx"
			}
			m.C8Owner = slot
			return fmt.Sprintf("slot%d", slot)
		}
		if m.C8Owner == 0 || m.C8Owner == 3 && !m.SlotC3 {
			return "intcx"
		}
		return fmt.Sprintf("c8.slot%d", m.C8Owner)
	default:
		if !m.LCRam {
			return "rom"
		}
		side := "main"
		if m.AltZP {
			side = m.auxBank()
		}
		if pc < 0xE000 {
			if m.LCBank2 {
				return "lc.b2." + side
			}
			return "lc.b1." + side
		}
		return "lc." + side
	}
}
