# A2FPGA Slot-4 Register Map — Single 16-Byte Window, Versioned Bank

Status: **DESIGN + RTL-sim** (A2-1913, GitHub #18 Gate 2).  The map is
implemented by `firmware/wpu-fpga/rtl/a2fpga_coproc_top.v` and proved by
`rtl/tb_a2fpga_coproc_top.v` + `test/check-coproc-invariants.py`
(HOST/RTL-sim only).  The standalone GW2A-18C place-and-route numbers
quoted elsewhere are **NON-DEPLOYABLE-PROBE** estimates, not full-card
timing; no bitstream in this repository is a card image and nothing
here is PHYSICAL.

## 1. The Apple //e slot-I/O rule

Every slot owns **exactly 16 I/O bytes**:

```
$C080 + (slot << 4) .. $C08F + (slot << 4)
```

| Slot | Window |
|---|---|
| 3 | `$C0B0-$C0BF` |
| **4** | **`$C0C0-$C0CF`** |
| **5** | **`$C0D0-$C0DF`** |
| 6 | `$C0E0-$C0EF` |
| 7 | `$C0F0-$C0FF` |

Consequences that this design treats as hard rules:

- A Slot-4 card may decode **only** `$C0C0-$C0CF`.  `$C0D0-$C0DF` is
  Slot 5; in the lab that is the **physical A2Pico2 SmartPort card**.
  Driving or claiming Slot 5 from a Slot-4 function is a bus conflict,
  not a register-map choice.  The unified top therefore takes only
  `off[3:0]` and its `sel` comes from the card's Slot-4 decode.
- A Slot-7 card (the A2FPGA Multicard) answers its own `$C0F0-$C0FF`
  window, and it may answer a *virtual* Slot-4 function from connector
  7.  The virtual Slot-4 window is still only `$C0C0-$C0CF`.

## 2. Existing a2n20v2 Slot-4 assignment (unchanged default owner)

The lab's A2FPGA Multicard sits in **Slot 7** and its classic
`a2n20v2` build provides HDMI video plus a **virtual Mockingboard**
answered from connector 7 at Slot-4 addresses (physical Slot 4 stays
empty; see `docs/hardware/maux-deployment.md`, tests V4/V6).  The
virtual Slot-4 function is one 6522 VIA at `$C0C0-$C0CF`:

| Offset | 6522 register | Direction |
|---|---|---|
| `$C0C0` | ORB/IRB | RW |
| `$C0C1` | ORA/IRA (+handshake) | RW |
| `$C0C2` | DDRB | RW |
| `$C0C3` | DDRA | RW |
| `$C0C4` | T1 counter low | RW |
| `$C0C5` | T1 counter high | RW |
| `$C0C6` | T1 latch low | RW |
| `$C0C7` | T1 latch high | RW |
| `$C0C8` | T2 counter low | RW |
| `$C0C9` | T2 counter high | RW |
| `$C0CA` | Shift register | RW |
| `$C0CB` | ACR | RW |
| `$C0CC` | PCR | RW |
| `$C0CD` | IFR | RW |
| `$C0CE` | IER | RW |
| `$C0CF` | ORA/IRA (no handshake) | RW |

The **HDMI/video core** in the classic a2n20v2 build has **no Slot-4
register file**: the display pipeline is configured by the card core
itself, not by `$C0Cx` writes.  Any future a2n20v2 build that adds an
HDMI control page to this window must be documented here first and
must obey the ownership rule in §3 before the coprocessor bank is
enabled.

## 3. Ownership rule: one owner per window access

The 16-byte Slot-4 window is **time-shared by owner**, never by
address interleaving:

1. **Card-level owner select (outside this repository's RTL).**  The
   A2FPGA's Slot-4 mux routes the window to either the existing
   a2n20v2 function (virtual Mockingboard VIA, §2) or the coprocessor
   top (`a2fpga_coproc_top`).  While the coprocessor owner is selected,
   no 6522 register is visible; while it is not, the §2 map is
   byte-identical to today.  The owner select is a *card policy*
   decision and is not modelled by the coprocessor top.
2. **Coprocessor bank (inside the top).**  Within the coprocessor
   owner, one versioned bank register selects which engine page is
   live.  The bank register is a **write to window offset `$C0CF`
   (0xF)**:

   | Store value | Meaning |
   |---|---|
   | `0x00` | bank 0 — passive tap page |
   | `0x01` | bank 1 — proactive side-port page |
   | any other | ignored; the bank does not change (fail closed) |

   Reset (`reset_n`) selects bank 0.  The bank store is safe in both
   pages: a tap `DATA` store (`0xF`) is fail-closed in the tap RTL, and
   `0xF` is unmapped in the proactive page.

This gives **zero register overlap**: at any instant each of the 16
offsets has exactly one responder, and an access outside
`$C0C0-$C0CF` (in particular Slot 5 `$C0D0-$C0DF`) never reaches the
top at all.

## 4. Coprocessor banked map

### Bank 0 — passive tap page (reset default)

| Offset | Register | Notes |
|---|---|---|
| `0x0` | CTRL | W: ARM (`0x01`), STICKY_CLR (`0x02`), RING_RESET (`0x04`) |
| `0x1` | STATUS | R: ARMED, OVERFLOW, HAVE_EVICTED, RING_FULL |
| `0x2` | ID | R: `0x54` |
| `0x3` | CAPS | R: version << 4 \| log2(depth) |
| `0x4` | ADDR_LO | RW |
| `0x5` | ADDR_HI | RW |
| `0x6` | FILT | RW |
| `0x7` | SLOT | RW: slot[2:0] |
| `0x8` | REQ_MASK | RW |
| `0x9` | REQ_VALUE | RW |
| `0xA` | TRIG_MASK | RW |
| `0xB` | TRIG_VALUE | RW |
| `0xC` | WINDOW_LO | RW |
| `0xD` | WINDOW_HI | RW |
| `0xE` | IDX | RW: virtual index; `>= 0x80` starts a ring drain |
| `0xF` | DATA | R: virtual byte (auto-increment) / drain byte; **W: bank register** |

### Bank 1 — proactive side-port page

| Offset | Register | Notes |
|---|---|---|
| `0x0-0xB` | *unmapped* | reads `0x00` with no response; writes ignored |
| `0xC` | EXT_IDX | W: register index; bit 7 = auto-increment; R: ID (`0x50`) |
| `0xD` | EXT_DATA | indexed register read/write |
| `0xE` | EXT_STAT | read-only mirror |
| `0xF` | — | R: unmapped (`0x00`, no response); **W: bank register** |

The proactive engine's indexed register file is unchanged:
`R_ID 0x00`, `R_VER 0x01`, `R_CAPS 0x02`, `R_CTRL 0x03`,
`R_STATUS 0x04`, `R_ERRCODE 0x05`, `R_BASE_LO/HI 0x06/0x07`,
`R_LEN_LO/HI 0x08/0x09`, `R_GEN 0x0A`, `R_IDTAG 0x0B`,
`R_CRC0..3 0x0C..0x0F`, `R_DIRTY0..31 0x10..0x2F`,
`R_MOVED0..3 0x30..0x33`, `R_DROPS0..3 0x34..0x37`,
`R_RANGE0..3 0x38..0x3B`, `R_SEED0..3 0x3C..0x3F`,
`R_GEN_LAT 0x40`, `R_ID_LAT 0x41`, `R_FIFO 0x42`,
`R_HITS0..3 0x43..0x46`.

## 5. Guest SDK contracts

Both SDKs select their page at every public entry; a caller may
interleave them freely.

- `a2fpga_tap_guest` (`include/a2fpga_tap_guest.h`) writes
  `$C0CF = 0x00` in `a2f_guest_init` and before each window access
  (`id`, `set_filter`, `reset`, `arm`, `clear_overflow`, `status`,
  `drain`).  A tap drain (`IDX >= 0x80`) reads `DATA` in bank 0.
- `a2fpga_proactive_sdk` (`include/a2fpga_proactive_sdk.h`) writes
  `$C0CF = 0x01` in `a2f_pro_sdk_probe`, `a2f_pro_sdk_set_seed`,
  `a2f_pro_sdk_counters`, `a2fpga_proactive_arm` and
  `a2fpga_proactive_query` (and therefore in
  `a2fpga_proactive_snapshot`).  Its side-port offsets stay the
  native `0xC-0xE`, so the indexed register contract is unchanged.
- `test/test_a2fpga_coproc_window.c` drives *both* SDKs through one
  executable copy of this mux (bank arbitration, unmapped offsets,
  Slot-5 rejection) — 189 checks.

## 6. Invariants proved by the integrated RTL bench

`rtl/tb_a2fpga_coproc_top.v` tags every check `INV1..INV5`; the
red-first gate `test/check-coproc-invariants.py` must catch one source
mutant per invariant (5/5):

| Invariant | What the bench proves |
|---|---|
| INV1 exclusive ownership | each offset answers from exactly one owner per bank; Slot 5 never answers |
| INV2 default/absent | reset = tap page; unmapped offsets read `0x00` with no response; invalid bank stores fail closed |
| INV3 both SDK operations | tap arm/capture/drain and proactive arm/snoop/readback through the same mux |
| INV4 no bus drive outside read window | `data_oe` is `0` on writes, idle, unmapped offsets, Slot 5 and every sensed bus cycle; `1` only on mapped reads |
| INV5 reset/overflow isolation | tap ring overflow/reset cannot corrupt the proactive result (and vice versa) |

## 7. Compatibility summary (a2n20v2)

| Configuration | Slot-4 window owner | Mockingboard still answers? |
|---|---|---|
| Classic a2n20v2, coprocessor disabled | virtual Mockingboard VIA (§2) | yes, byte-identical |
| Coprocessor owner selected, bank 0 | passive tap page | no (window owned by the coprocessor) |
| Coprocessor owner selected, bank 1 | proactive side-port | no |

The coprocessor never drives Slot 5, never drives a sense pin, and
never claims an address outside `$C0C0-$C0CF`.  Enabling it is an
explicit card-owner action; it does not change the a2n20v2 HDMI or
Mockingboard behaviour while disabled.
