# Open CoGS Phase 0 Consolidated Audit & Architecture Specification (GH #59)

- **Status:** Phase 0 offline consolidated audit and architecture spec; docs-only, 0 guest bytes, 0 kernel bytes, 0 PRs opened.
- **Base:** `git-host/main` `ba68ac2731222b7512a0d63da7cf61f20b34cb02` (2026-12-27).
- **Task:** `A2-3937` (Open CoGS strategic track `#58` / Phase 0 `#59`; owner directive 2026-12-27).
- **Inputs consolidated:** `[internal-coordination]` (Phase 0A: hardware, pinout, electrical, licensing, rollback); `[internal-coordination]` (Phase 0B: lab assets, A2Pico/A2Pico2 PIO gap, capability matrix); cached CoGS Technical Reference Rev 52 / firmware 1.55 at `upstream-cache/a2cogs-docs/techref.txt` (`234436` B, sha256 `bb03ced57b60912094c48db34e49f3c8d1131c5159342fb647229ca09592d21b`); repository sources at the base SHA above.

**Evidence labels used in this document:** **Proven** = read directly from the cached Technical Reference or repository source at the pinned base; **Tested** = reproduced HOST-only in this task; **Trusted** = accepted source authority or design assumption that has not been exercised on physical hardware; **Out of Scope** = explicitly excluded from Phase 0 or this task. The installed bench card is firmware 1.51; the cached Technical Reference describes firmware 1.55. Differences are called out where they matter.

---

## 1. Hardware & Carrier Audit

### 1.1 Installed bench baseline and production carrier

| Item | Recorded facts | Verification status |
|---|---|---|
| Bench `a2e0` Slot 6 | A2CoGS card, factory firmware **1.51**, `/lib/drv/cogs.drv`, NTP synced (`docs/hardware/cogs/phase-c-runbook.md:9-10`; `docs/architecture/a2cogs-slot6-transport.md:1-9`). | **Trusted** bench baseline; do not modify original card. |
| Bench coexistence | Slot 3 = Uthernet II (W5100, `192.0.2.2`); Slot 2 = SSC 9600 8N1; Slot 6 = A2CoGS (`docs/hardware/cogs/phase-c-runbook.md:9-10`; `OWNER.md` active bench boundaries). Open CoGS must not disturb Slot 3 or the stock boot path. | **Trusted** bench topology. |
| Production carrier | CoGS card is a four-layer board with a socketed Raspberry Pi Pico 2 W module, three bus transceivers, a W5500 Ethernet controller with magnetics/RJ45, a 3.3 V regulator, status LED, and the Apple II slot edge connector (`techref.txt:7071-7099`). Production board revision is **3.2**; every revision reproduces the same bus interface, pin assignment, and register behavior, and firmware cannot distinguish revisions (`techref.txt:7237-7241`). | Rev 3.2 is **Proven** from the reference; the actual installed carrier revision is **Trusted / unverified** until the owner inspects/photographs the board. |
| Module package | Documented module: socketed Raspberry Pi Pico 2 W, RP2350A, two Cortex-M33 cores at 200 MHz, 520 KB SRAM, 4 MB QSPI flash, CYW43439 802.11n radio, SHA-256 peripheral, TRNG (`techref.txt:7072-7099`). RP2350A exposes 30 GPIO (GPIO0-GPIO29); 4 MB flash is the documented module capacity. | **Proven** module family/capacity; exact module silkscreen/revision **Trusted** pending owner check. |
| Physical mounting | Module sits in two 20-pin sockets (`SKT1`, `SKT2`) and is removable (`techref.txt:7228-7236`). Micro-USB and BOOTSEL are on the module and reachable with the card installed (`techref.txt:7235-7236`). | **Proven** from reference. Actual socket/J1 condition **Trusted**. |
| Power | Slot supplies 5 V; buck regulator produces +3V3E for W5500/PHY/jack LEDs; ferrite bead separates analog PHY rail +3V3A; Pico module receives 5 V on VSYS through power-select header **J1** and regulates its own 3.3 V for RP2350/flash/radio. With J1 open the module can run from USB alone while the bus interface is unpowered. Full current comes from slot 5 V; Wi-Fi bursts and W5500 dominate (`techref.txt:7217-7227`). | **Proven** topology; J1 presence and measured current budget are **Trusted / Pending owner check**. |

### 1.2 Spare Pico compatibility

The documented replacement is a **spare socketed Raspberry Pi Pico 2 W** (the existing specification names the Pico 2 WH variant with pre-soldered headers; `docs/architecture/cogs-open-wpu-target.md:3-7,95-100`). Compatibility rules for the hardware audit:

| Candidate spare | Compatibility finding | Status |
|---|---|---|
| **Pico 2 W / Pico 2 WH** (RP2350A, 30 GPIO, 4 MB flash, CYW43439) | Matches the documented module: same MCU/package/pinout, 4 MB flash, and on-module radio; WH headers fit the two 20-pin sockets. This is the only qualified spare family for Open CoGS Phase 5. | **Qualified family; exact spare inventory unverified** (`[Trusted - owner to confirm serial/inventory]`). |
| **Pico 2 (non-W)** (RP2350A, 30 GPIO, 4 MB flash, no CYW43439) | Same MCU/pin footprint and flash but lacks the documented on-module radio. Not the documented CoGS module; Wi-Fi/radio behavior cannot be assumed. May be considered only for owner-approved wired-only bench bring-up after continuity verification, with radio absent and no stock-parity claim. | **Not qualified by default**; requires explicit owner decision. |
| **Pico 1 / Pico W** (RP2040) | Different MCU architecture, peripheral set, pin mux, flash/SDK/PIO limits. **Do not use.** | **Incompatible**. |
| **RP2350B QFN-80 module / A2Pico2** (48 GPIO, 2 MiB flash) | Different package/GPIO count/flash and board header (`firmware/wpu-rp2350/pico/boards/a2pico2.h:5-7,29-31,65-66`). It is Slot-1 A2Pico2 hardware, not a CoGS carrier module. | **Incompatible**; do not reuse `a2pico2.h`. |

The installed carrier revision, J1 header state, spare-module identity/inventory, and carrier power budget remain owner physical checks; none is assumed in firmware.

---

## 2. Complete Verified Pin Mapping, Electrical Constraints, Bus Timing & Reset Behavior

### 2.1 Documented pin mapping (Rev 52 Technical Reference, Ch. 11.2 and 11.3)

The CoGS Apple II interface uses **three 74LVC245 octal transceivers** between the 5 V slot bus and the 3.3 V RP2350. Twelve address lines and R/W share one GPIO group with eight data lines; transceiver output enables select which group is on the GPIOs during each phase under PIO state-machine control. `/DEVSEL`, `/IOSEL`, and `/IOSTRB` are combined into **ENBL** (`techref.txt:7102-7108`).

| Signal | GPIO | Direction | Function / notes | Verification status |
|---|---:|---|---|---|
| ENBL | 2 | in | `/DEVSEL AND /IOSEL AND /IOSTRB`; falling edge starts a bus cycle. | Documented; **Trusted / Pending Unpowered DMM Continuity Check**. |
| A0-A11, R/W | 3-15 | in | Address A0-A11 plus R/W (R/W is on GPIO15), latched at ENBL fall. A0-A7 share GPIO3-10 with D0-D7. | Documented; **Trusted / Pending Unpowered DMM Continuity Check**. |
| D0-D7 | 3-10 | in/out | Data bus, **shared** with A0-A7; driven only through the data transceiver data phase. | Documented; shared-bus sequencing **Trusted / Pending continuity + scope check**. |
| PHI1 | 16 | in | Bus clock phase used to time the data drive. | Documented; exact edge/timing **Trusted / Pending scope check**. |
| /RESET | 17 | in | Slot reset, taken as an interrupt by the card. | Documented; **Trusted / Pending continuity check**. |
| IRQ | 18 | out | Slot interrupt request, **active high at the GPIO**; not asserted by current firmware (`techref.txt:7109-7153`; CONTROL bit 1 reserved, `techref.txt:986-989`). | Documented; polarity conflicts with WPU's active-low assumption; **Trusted / Pending continuity check**. |
| ADDR_OE | 26 | out | Address transceiver output enable. **Active polarity is not stated by the Technical Reference.** | **Trusted / Pending Unpowered DMM Continuity Check** before any drive. |
| DATA_OE | 27 | out | Data transceiver output enable. **Active polarity is not stated by the Technical Reference.** | **Trusted / Pending Unpowered DMM Continuity Check** before any drive. |
| DATA_DIR | 28 | out | Data transceiver direction. **Direction encoding/polarity is not stated by the Technical Reference.** | **Trusted / Pending Unpowered DMM Continuity Check** before any drive. |
| W5500 /CS | 0 | out | SPI0 chip select. | Documented; **Trusted / Pending continuity check**. |
| W5500 /INT | 1 | in | W5500 interrupt (polled design also valid; stock polls every 200 ms). | Documented; **Trusted / Pending continuity check**. |
| W5500 MOSI | 19 | out | SPI0 MOSI, 24 MHz. | Documented; **Trusted / Pending continuity check**. |
| W5500 MISO | 20 | in | SPI0 MISO, 24 MHz. | Documented; **Trusted / Pending continuity check**. |
| W5500 SCK | 22 | out | SPI0 clock, 24 MHz (even divide from 48 MHz boot peripheral clock). | Documented; **Trusted / Pending continuity check**. |
| W5500 /RST | - | n/a | RC power-on reset, **not a GPIO** (`techref.txt:7187-7201`). | Documented. |

**Zero GPIO overlap (Proven from the table):** the bus/control set is `{2, 3,4,5,6,7,8,9,10,11,12,13,14,15, 16, 17, 18, 26, 27, 28}`; the W5500 SPI0 set is `{0, 1, 19, 20, 22}`. Intersection is empty. GPIO21 is absent from the Technical Reference pin table; GPIO23-25 and GPIO29 are the on-module CYW43439 pins in the mirrored standard board header (`firmware/wpu-rp2350/pico/boards/a2pico2.h:33-40`) and must not be repurposed without explicit radio handling. GPIO30-47 do not exist on the RP2350A Pico 2 W module.

**Explicit electrical boundary - Trusted / Pending Unpowered DMM Continuity Check:** The pin table above is the documented logical mapping from the cached Rev 52 reference, not a physical continuity record. The following are **not** confirmed by this audit and must be measured unpowered (DMM continuity per header pin to carrier net, then scope/logic-analyzer timing) before any firmware drives a pin or clears `WPU_PINMAP_FLAG_UNPROBED`:

1. Every Pico 2 W header pin-to-net mapping in the table, including both 20-pin sockets (`SKT1`/`SKT2`), header orientation, and carrier revision.
2. **Transceiver OE/DIR active polarities and safe reset levels** for `ADDR_OE=26`, `DATA_OE=27`, and `DATA_DIR=28`. These are deliberately marked **Trusted / Pending Unpowered DMM Continuity Check**; Phase 1 must define them as polarity constants only after the meter/scope record. Never guess a polarity in firmware or documentation.
3. Confirmation that all 5 V slot lines reach the RP2350 only through 74LVC245 translation (3.3 V GPIOs; no direct 5 V drive).
4. PHI1 edge use, transceiver propagation delay, and margin against the ~500 ns read deadline.
5. J1 power-select header presence/state and carrier current budget from the slot 5 V rail (Wi-Fi bursts and W5500 dominate; `techref.txt:7217-7227`).

### 2.2 Electrical and safe-start constraints

- **Shared A/D bus:** GPIO3-10 are both A0-A7 and D0-D7. `ADDR_OE` and `DATA_OE` must **never** be active simultaneously; address phase must end (address transceiver disabled) before the data transceiver is enabled. Any overlap drives the two transceivers against each other.
- **Reset/high-Z invariant:** before pin-map validation and bus timing lock, all mapped bus, transceiver, and W5500 pins must be high-impedance/inputs with output enables inactive. On `/RESET`, watchdog, or boot abort, both output enables deassert and the data pins return to input before any reinitialization. This is stronger than the existing 15-signal WPU guard (`docs/architecture/cogs-open-wpu-target.md:58-75`; `firmware/wpu-rp2350/src/wpu_gpio_safe.c:15-75`).
- **IRQ:** GPIO18 is active high at the GPIO and not asserted by stock firmware (`techref.txt:7141-7142,986-989`). The WPU BSP's active-low IRQ convention (`docs/hardware/wpu/rp2350-bsp-architecture.md:78-81`) does not apply to CoGS; Phase 1 must keep IRQ deasserted or high-impedance-safe until interrupt-driven receive is designed and verified.
- **5 V/3.3 V domains:** W5500, PHY, and jack LEDs are on +3V3E; the RP2350/flash/radio run from the module's own regulator; J1 open isolates the module for unpowered-bus USB bench work (`techref.txt:7217-7227`).
- **W5500:** SPI0 at 24 MHz, MACRAW mode as a plain MAC/PHY, hardwired TCP/IP unused, lwIP above it; polled every 200 ms with three dead reads declaring loss and reinitializing; after a rail dip the firmware re-programs SHAR, the 16 KB + 16 KB socket-0 buffers, and MACRAW together because the hardware filter survives (`techref.txt:7170-7216`). `/INT` is available on GPIO1; stock does not require asserting CoGS /IRQ.

### 2.3 Bus timing rules the Open CoGS firmware must preserve

- **Read deadline:** slot I/O cycles run at 1 MHz on every Apple II; the card has about **500 ns from select/ENBL fall to valid data** (`techref.txt:627-630,649-652,757-787,4817-4837`). Every readable register is pre-staged: STATUS is maintained as ring heads/tails move, RXLO/RXHI are snapshots, and the next DATA byte is latched. No register read may run code, take a lock, or wait; STATUS carries only cheap flags. A host cannot cause a bus timeout by reading any register at any rate, including 512 back-to-back DATA pops.
- **Frame/FIFO protocol:** `$C0n0-$C0nF` contains sixteen registers. DATA writes push host-to-card; DATA reads pop card-to-host and return `$00` when empty, so every pop must be gated on STATUS bit 7, BULK, or RXLO/RXHI (`techref.txt:762-787,800-912,1026-1046,1047-1161`). Frames are `[OPCODE][LEN_LO][LEN_HI][PAYLOAD]`; host-to-card payload max **2048 B**, DATA event payload max **1024 B**, host-to-card FIFO 4 KB, card-to-host FIFO 16 KB (`techref.txt:1163-1269,690-718`). The card never interleaves bytes of two card-to-host frames; the host must finish one command frame before starting another.
- **Indexed-store dead cycles:** every 6502-family processor performs a dummy read of the target address before `sta abs,X`/`sta abs,Y`. On DATA that read pops one byte. Stock card compensates when a DATA write arrives within **2 us** of a DATA read, restoring exactly one popped byte per store (or canceling an underrun); `sta DATA,x` is therefore supported. Read-modify-write instructions (`inc`, `asl` on DATA) read twice and are **not** covered (`techref.txt:4838-4906`). Open CoGS must implement this compensation before serving DATA.
- **16-bit index extra cycle:** a 65816 with 16-bit index adds a dummy read on `lda abs,X`/`abs,Y` that can pop DATA twice; hosts must set 8-bit index around FIFO access or use direct-page indirect long addressing (`techref.txt:4907-4965`). Accelerator re-issued cycles on side-effect-free registers are harmless; the wide window has a re-issue guard and odd trailing bytes must use DATA (`techref.txt:4966-5035`).
- **Interrupts/drains:** code executing from `$C800` must mask interrupts for I/O (handler reading another slot releases the shared window); one context owns the card at a time; hardware must not steal foreground FIFO bytes (`techref.txt:5036-5087`).
- **Reset behavior (slot RESET on GPIO17):** the card treats `/RESET` as a hard reset of the **bus interface only**: both FIFOs are flushed, the frame parser is reset, the CDA latch is cleared, and the `$C800` view returns to the driver body. Settings in flash, open network connections, mounted volumes, and the flash cache are unaffected; pending ejects are lifted (`techref.txt:5088-5106`). RESET is taken as an interrupt; a RESET edge arriving while the card programs flash is deferred until the flash operation completes and then replayed, so the bus core never vectors into unmapped flash; host code sees only a possible first-read delay of a few milliseconds. A short pulse after a power dip is treated as released if the pin reads high; the host-to-card queue is emptied only up to the RESET falling edge, and bytes written after the edge are kept for cards still finishing power-on (`techref.txt:5088-5125`; architecture summary `techref.txt:660-663`).
- **CONTROL pulses:** bit 0 soft reset (aborts every command in flight, flushes both FIFOs, drops all sockets; flash settings untouched); bit 1 enables slot interrupt line (reserved; current firmware does not assert /IRQ); bit 2 flush card-to-host FIFO; bit 3 flush host-to-card FIFO and reset frame parser (SYNC increments when complete); bits 4-7 select `$C800` overlays (`techref.txt:975-1025`). Recovery after any parse error is CONTROL bit 3, then bit 2, then wait for SYNC change (`techref.txt:1356-1363`).
- **Source of reset/FIFO-dirty resynchronization in Wozix:** the kernel's `TIMER_PROBE` writes `$FF` to `$C0D0` during boot, which is slot-5 DATA and can corrupt a CoGS in slot 6 if mis-slotted; `cogs.drv` marks the FIFO dirty after init and timeout and resynchronizes before first FIFO operation (`os/maux/direct/drv/cogs-abi.md:27-35`; `os/maux/direct/drv/cogs.s:36-39,171-180,256-264`).

---

## 3. Crucial PIO Incompatibility & Clean-Room Phase 1 Architecture

### 3.1 Vendored `a2pico`/`a2pico2` facts

The repository vendors `oliverschmidt/a2pico @ 3dde515a6b8d49f6dbe7855406b2f3e635e40a98` (MIT) under `firmware/wpu-rp2350/pico/vendor/a2pico/`:

- `a2pico2.pio` pin constants: `GPIO_PHI0=1`, `GPIO_ADDR=2` (12 pins), `GPIO_DATA=14` (8 pins), `GPIO_RW=22`, `SIZE_ADDR=21` (A0-A11 + D0-D7 + R/W), `SIZE_DATA=8`, `GPIO_ENBL=26`, `GPIO_RESET=27`; Lite alternative uses `DEVSEL/IOSEL/IOSTRB=26/27/28` (`firmware/wpu-rp2350/pico/vendor/a2pico/a2pico2.pio:31-53`).
- Its PIO programs are **direct-pin**: `addr` waits on ENBL and does `in pins, SIZE_ADDR`; `write` clocks `in pins, SIZE_DATA` on GPIO14; `read` does `out pins, SIZE_DATA` and `mov pindirs, ~null`/`mov pindirs, null` to drive GPIO14-21 directly (`a2pico2.pio:77-92,128-168,171-190`). There is no shared A/D bus, no transceiver control, no PHI1, and no `ADDR_OE`/`DATA_OE`/`DATA_DIR` sequencing.
- The C library claims PIO0 state machines, sets 200 MHz, detects package/radio, and uses active-low IRQ on `GPIO_IRQ=0` for RP2350 (`firmware/wpu-rp2350/pico/vendor/a2pico/a2pico.h:39-43`; `a2pico2.c:104-205,219-244`).
- The vendored board header is standard **A2Pico2**: `PICO_RP2350A=0` (RP2350B, QFN-80, 48 GPIO), 2 MiB W25Q080 flash, CYW43/SD/ETH board pins (`firmware/wpu-rp2350/pico/boards/a2pico2.h:5-7,29-31,33-66`).
- The open CoGS target in `firmware/wpu-rp2350/pico/CMakeLists.txt:25-30,160-185` defaults to `PICO_BOARD=pico2`, links no PIO, has a placeholder all-zero pin map (`firmware/wpu-rp2350/src/wpu_board_cogs_open.c:25-48`), and `main_cogs_open.c` is USB-CDC-only with W5500 linked but disabled (`firmware/wpu-rp2350/pico/main_cogs_open.c:84-105`). The vendor `a2pico` source is linked only for the Slot-1 `PICO_BOARD=a2pico2` target (`CMakeLists.txt:188-245`).

### 3.2 Why `a2pico2.pio` cannot be linked unchanged for CoGS

| Function | CoGS Rev 52 documented wiring | Vendored `a2pico2.pio` / `.c` / board header | Compatibility |
|---|---|---|---|
| Slot select | ENBL=2 (combined selects) | PHI0=1; ENBL=26 (or Lite DEVSEL/IOSEL/IOSTRB=26/27/28) | Incompatible |
| Address/RW | A0-A11 + RW = GPIO3-15, **shared** with D0-D7 on 3-10 | A0-A11=2-13, RW=22, dedicated | Incompatible; all lines moved |
| Data | D0-D7 = GPIO3-10 through data transceiver | D0-D7=14-21 directly driven via `pindirs` | Incompatible; no transceiver control |
| Transceiver control | ADDR_OE=26, DATA_OE=27, DATA_DIR=28 | 26=ENBL, 27=RESET, 28=LED (non-Lite) | Incompatible; GPIO28 role conflict |
| Reset/IRQ | /RESET=17; IRQ=18 output active high (unused) | RESET=27; IRQ=GPIO0 active low on RP2350 | Incompatible |
| Bus phase | PHI1=16 timing input | PHI0=1 used by sync program; no PHI1 | Incompatible |
| W5500 | SPI0: CS=0, INT=1, MOSI=19, MISO=20, SCK=22 | GPIO1=PHI0, GPIO22=RW, 19/20 inside address range | Cannot share; no W5500 driver |
| Package/flash | RP2350A Pico 2 W, 30 GPIO, 4 MB flash | Board header RP2350B QFN-80, 48 GPIO, 2 MiB flash | Wrong board header |
| PIO ownership | 3x 74LVC245 muxed bus + transceiver phase control | PIO0 addr/read/write/sync; PIO1 Lite selects | No reusable bus program |

**Conclusion (Proven from sources):** the vendored `3dde515a` library targets standard direct-pin A2Pico/A2Pico2 Slot-1 hardware and cannot be linked unchanged for the CoGS muxed 3x74LVC245 carrier. The Technical Reference acknowledgments say CoGS "links the A2Pico PIO bus library unchanged" (`techref.txt:363-366`), which cannot be satisfied by the vendored `3dde515a` files; it is either a different/private revision or a simplification. Treat the muxed CoGS bus as **new clean-room Phase 1 work**; do not patch `a2pico2.pio` pin constants and do not reuse `boards/a2pico2.h`.

### 3.3 Clean-room Phase 1 module and core split

Phase 1 (`#60`) must add a lab-authored, non-vendor module (names indicative; not created in Phase 0):

- `firmware/wpu-rp2350/pico/boards/cogs_pico2w.h`: RP2350A Pico 2 W board header (30 GPIO bound 0-29, 4 MB QSPI flash, CYW43439 pins 23-25/29 preserved, no RP2350B/2 MiB assumptions; the SDK `pico2` header documents `PICO_RP2350A=1` + 4 MiB in `boards/a2pico2.h:5-7`).
- `firmware/wpu-rp2350/pico/bus/cogs_bus.pio` + `cogs_bus.c`: clean-room shared bus PIO/control module, not placed under `vendor/a2pico/`.
- CoGS-specific BSP/pin-map schema and board descriptor carrying `WPU_PINMAP_FLAG_UNPROBED` until the owner continuity record exists.

Required PIO/bus behavior:

1. **Capture/control state machine:** wait ENBL idle then falling edge (glitch-safe rise-then-fall), assert only address-transceiver enable, latch A0-A11 + R/W from GPIO3-15, deassert address enable before data phase. Never assert address and data enables together because A0-A7/D0-D7 share GPIO3-10.
2. **Read drive state machine:** staged response byte for latched address fed to data transceiver; set DATA_DIR toward slot and DATA_OE active, drive D0-D7 for the bus latch window, then release DATA_OE/restore DATA_DIR before the next cycle. Meet ~500 ns select-fall-to-valid with pre-staged bytes; no flash, locks, or network on the bus core.
3. **Write sample state machine:** keep data transceiver direction toward RP2350, assert DATA_OE only in the data phase, sample D0-D7 near end of cycle (~300 ns vendor idiom; reference says end of cycle), queue byte to core service ring, deassert. Implement stock indexed-store dead-cycle restoration in hardware/firmware.
4. **Reset/abort:** `/RESET` (GPIO17) and abort paths return OEs to inactive and data pins to input before reinit; preserve reset-during-flash deferral and short-pulse handling (`techref.txt:5088-5125`).
5. **PIO allocation:** PIO0 can host capture/control, read-drive, and write-sample state machines (up to four SMs; no PIO needed for W5500 because SPI0 is a hardware peripheral). ENBL/PHI1/RESET/IRQ/OE/DIR require explicit pin maps/side-set/GPIO handling; transceiver polarities stay symbolic until continuity verification.
6. **Core separation:** Phase 1 target separates a **deterministic Core-0 bus ISR/PIO** path (register/FIFO/service, staged reads, no blocking, no flash/network) from a **Core-1 W5500/service runtime** (lwIP, TLS, HTTP, hashing, storage, dynamic modules). This preserves stock's hard single-core bus isolation while assigning the bus to core 0 as specified for Open CoGS. Note: stock firmware uses Core 1 for the bus and Core 0 for services (`techref.txt:634-663`); core numbering is an implementation choice, but the isolation invariant, interrupt priorities, flash-XIP/reset deferral, and timing must be verified before any hardware drive. No network call, flash erase/program, TLS handshake, or long parse may run on the bus core.
7. **Register/FIFO service:** implement the full 16-register `$C0E0-$C0EF` profile, 4 KB host-to-card and 16 KB card-to-host rings, frame parser `[op][lenlo][lenhi][payload]` with 2048/1024 limits, STATUS/RXLO/RXHI/BULK/USTAT side-effect-free views, CONTROL pulses/SYNC generation, indexed-store compensation, and deterministic resync. Slot ROM/`$C800`/SmartPort boot is not required for Phase 1 Wozix direct I/O (no fake SmartPort ROM, Section 4.5).

### 3.4 Reusable WPU common infrastructure vs CoGS-specific BSP

| Component | Reuse decision | Evidence / gap |
|---|---|---|
| `wpu_ring.c` / `wpu_ring_t` | **Reusable** as portable SPSC byte ring (`wpu_bsp.h:101-123`); CoGS needs 4 KB/16 KB rings, not 512 B placeholder rings. | `firmware/wpu-rp2350/src/wpu_ring.c` host-tested. |
| `wpu_proto.c`, `wpu_abi.h`, `wpu_usb_cdc.*` | **Reusable on internal/USB control plane** for WPU framed diagnostics and Phase 4 module bridge, not at the guest `$C0nX` window. | `wpu_abi.h:28-46`; `wpu_usb_cdc.h:1-19`; `main_cogs_open.c:99-105`. |
| `wpu_gpio_safe.c` concept | **Reuse discipline, extend signal set.** Current safe-start handles only 15 `WPU_SIG_*` signals and has no A0-A11, PHI1, ENBL, OE/DIR, or W5500 pins (`wpu_gpio_safe.c:15-75`). | Must cover every CoGS driven/control pin, legal shared A/D aliases, and 30-GPIO bound. |
| `wpu_board_validate` / `wpu_board_t` | **Extend for CoGS.** Current `WPU_GPIO_MAX=48`, 15 logical signals, duplicate-GPIO rejection (only Slot-1 select sharing excepted), no shared A/D alias model (`wpu_bsp.h:26-59`; `wpu_board_cogs.c:67-129`). | Add CoGS schema with 30-GPIO max, legal A0-A7 == D0-D7 aliases, W5500/ENBL/PHI1/RESET/OE/DIR, and UNPROBED/continuity-verified gates. |
| `wpu_board_cogs*.c` policy | **Reuse** owner-gated reset, `coGS_guard=1`, UF2+BOOTSEL+owner-only recovery (`wpu_board_cogs_open.c:34-48`). | Clock placeholder is 150 MHz vs stock 200 MHz (`techref.txt:634-635`; `wpu_board_cogs_open.c:46`); choose and bench-verify. |
| `w5500_spi.c` / `w5500_spi_iface.h` | **Reuse** hardware-independent SPI frame seam and enable/disable independence; bind to Pico SDK SPI0 with CS/INT/MOSI/MISO/SCK and 24 MHz. | `w5500_spi.c:25-51,101-109,128-186`; currently disabled in `main_cogs_open.c:105`. |
| `wpu-runtime` `wpu_mod.h` / `wpu_rp2350_bridge.h` | **Reuse in Phase 4** for bounded dynamic modules (`WPU1`, 48-byte header, 4096 B code, 64 KiB memory, 3 slots, 4208 B module max, fuel cap; `wpu_mod.h:15-24,37-48`; `wpu_rp2350_bridge.h:109-118`). Expose only on internal/control plane first. | Host-tested verifier/VM/bridge; linked into current open image via `CMakeLists.txt:89-93`. |
| Vendor `a2pico2.pio` / `.c` / `a2pico2.h` | **Do not reuse** for CoGS bus/BSP (direct-pin, RP2350B/48 GPIO/2 MiB). | Section 3.2. |
| Slot-1 fast plane `$C090-$C09F` | **Design pattern only** (split-core generation/abort, streaming SHA/CRC); its register map/pins are Slot-1-specific. | `wpu_a2pico2_slot1_fast.h:1-62,70-120`. |
| WPU framed profile at `$C0nX` | **Do not expose** as the Open CoGS guest profile; split planes below. | `wpu_abi.h:1-17`; Section 4. |

### 3.5 Guest profile decision: split the planes

A2-1866 correctly requires conservative recovery/owner gating but its section 6 says "No new guest-visible protocol: the open target speaks the existing WPU bridge contract" (`docs/architecture/cogs-open-wpu-target.md:121-127`). That conflicts with stock Wozix compatibility: existing `cogs.drv`, `lsslot`, `cogsctl`, `cogs_open`, `resolve_cogs`, `cogsfetch`, `cogsbench`, and `tools/a2cogs_slot6.py` all read CoGS's 16-register/FIFO profile (`$C0nX` with ID `$A2` at +5, VERSION at +6, STATUS/DATA FIFO semantics); the WPU framed map uses `'W','P'` at +0/+1 and different register meanings, and cannot coexist at the same window read-only (`wpu_abi.h:28-46`; `cogs.s:40-57,91-122`). Phase 0 therefore freezes this architecture decision for owner amendment:

1. **Apple II Slot-6 bus (`$C0E0-$C0EF`): CoGS-compatible 16-register/FIFO profile** with Open detection signature and additive, discovery-gated extensions. This is the definition of an A2CoGS replacement for Wozix.
2. **Internal/USB control plane:** keep the WPU framed bridge/runtime (`wpu_proto`, `wpu_ring`, `wpu_rp2350_bridge`, `wpu_usb_cdc`) for owner diagnostics, host tests, and dynamic module loading; expose additive CoGS guest commands only after protocol freeze and owner approval.
3. Update A2-1866 section 6 when the owner approves this split; keep its conservative pin/high-Z/recovery gates intact. No code/spec edits were made outside this Phase 0 research document.

---

## 4. Backward-Compatible Register Profile & Backend Detection

### 4.1 Slot-6 register map and FIFO compatibility

The card does not know its slot number: slot hardware decodes it, and the card decodes 16 registers on `/DEVSEL`, the 256-byte `$Cn00` page on `/IOSEL`, and the 2 KB `$C800-$CFFF` window on `/IOSTRB` (`techref.txt:752-799,7102-7169`). For Slot 6, registers are **`$C0E0-$C0EF`** (`$C080 + 6*16`).

| Offset | Name | Access | Required Open behavior |
|---:|---|---|---|
| +0 | DATA | R/W | Write pushes host-to-card FIFO byte; read pops card-to-host byte, returns `$00` when empty; every pop gated. |
| +1 | STATUS | R | Bit 7 RX_AVAIL, bit 6 TX_READY, bit 4 LINK_UP, bit 3 sticky ERROR; bits 5 and 2-0 read 0; no side effects. |
| +2 | RXLO | R | Low byte of queued card-to-host count; latches RXHI. |
| +3 | RXHI | R | High byte latched by last RXLO read. |
| +4 | CONTROL / LINKQ | W/R | Write pulses: bit0 soft reset, bit1 IRQ enable reserved (no /IRQ), bit2 flush C2H, bit3 flush H2C+parser reset, bits4-7 `$C800` overlays; read LINKQ (0 unless link open). |
| +5 | ID | R | Always `$A2`. |
| +6 | VERSION | R | Register-map generation: stock 1.51 = `$04`, stock 1.55 = `$05`; proposed Open = `$86` (Section 4.4). |
| +7 | BULK | R | `$FF` when >= 512 B queued for host, else `$00`. |
| +8 | CDA | R/W | IIGS desk-accessory session flag (`$A5` set); preserved interface for parity; not Phase 1 Wozix requirement. |
| +9 | VOLIO | R | Wrapping 8-bit disk operation count; parity only. |
| +A | SYNC | R/W | Parser synchronization generation; increments on flush-TX completion; write is installer trace diagnostic. |
| +B | DATAW_L | R | Wide pop window low; separate FIFO read stream, re-issue guarded. |
| +C | DATAW_H | R | Wide pop window high; same stream. |
| +D | USTAT_H | R/W | Write handle 0-7 or 8 (card state on VERSION >= 5); read block count low. |
| +E | USTAT_M | R/W | Read block count middle; write acknowledges disk-switched. |
| +F | USTAT_F | R | Unit status flags for selected handle: bit7 valid, bit2 count bit16, bit1 disk-switched pending, bit0 read-only; on VERSION >= 5, handle 8 makes bit7 mean a stream is active. |

Sources: `techref.txt:752-1046`; presence ID `$A2`, VERSION steady not `$00`/`$FF`/`$A2`, STATUS not `$FF`, eight read samples, no DATA access before probe (`techref.txt:1026-1046`; `os/maux/direct/drv/cogs.s:91-122`; `sdk/maux/common/cogs_port.c:255-281`). `VERSION >= $04` is required for BULK/CDA/VOLIO/SYNC/wide window; VERSION `$05` adds card-state view via USTAT (`techref.txt:913-939,1040-1046`). Open `$86` has low nibble 6 and therefore must truthfully implement VERSION >= 4/5 semantics it advertises.

### 4.2 Existing driver and protocol compatibility

- `os/maux/direct/drv/cogs.s` is linked at `$F000` above `w5100.drv` in the shared LC arena `$E200-$FEFF` (arena end `$FF00`; `os/maux/direct/drv/drv.cfg:1-14`; `cogs-abi.md:1-35`).
- It exposes five kernel-call operations: PING (refresh mailbox firmware/proto/caps), send command/wait reply, receive pending frame, resync, read STATUS; mailbox layout and reasons `1..8` are specified in `cogs-abi.md:37-86`. It probes Slot 3 first, then a2boot-classified SmartPort slots only (`cogs.s:124-149`). It claims the shared socket hook only if free and answers every socket call `ENOSYS` because the card has four outbound TCP sockets, no listen/accept, and one FIFO for all events (`cogs.s:185-200`; `cogs-abi.md:88-94`). Boot's `TIMER_PROBE` can dirty the FIFO; driver marks dirty after init/timeout and resyncs first (`cogs.s:36-39,171-180`).
- **Measured driver footprint at base `ba68ac27` (Tested HOST):** reassembling unchanged `os/maux/direct/drv/cogs.s` with the pinned cc65 (`ca65 --cpu 65C02`, `ld65 -C drv.cfg -S 0xF000`) produced **2,107 B (`$83B`)**, sha256 `c47ae7361f3e085a29bfe89635e2f4211e12a9dd23d09b38bfa5c71c968279f2`; symbols: `drv_base=$F000`, `init=$F0D4`, `entry=$F1A8`, `mailbox=$F823`, `mb_version=$F825`, `drv_end=$F83B`. Free space from `$F83B` to arena end `$FF00` is **1,733 B** (`0xFF00 - 0xF83B`). Sources: `cogs.s:29-31,855-875`; `drv.cfg:1-14`; `cogs-abi.md:37-56`. The same blob hash exists at `91f2bedb` and `ba68ac27`, so the A2-3914 measurement carries.
- **Zero resident kernel bytes (Proven):** capability discovery lives in kernel patch `0039` (`ksthw.s`): `SYS_KSTAT` op 3 scans resident LC `A2DV` images for the name `cogs`, reads `mailbox+0` as the slot, and sets `MAUX_CAP_COGS`/slot class without touching a card; a resident driver image *is* the capability (`cogs-abi.md:106-125`; `cogs.s:4-8`; kernel patch `0039-A2-1384-kstat-hw-caps.patch`). Open CoGS adds **0 kernel bytes, 0 syscall numbers, 0 ZP bytes, and 0 kernel segment growth**.

### 4.3 Detection gaps and minimal zero-kernel-byte Open detection

Current Wozix gaps for an Open CoGS in Slot 6 without a SmartPort ROM:

1. `cogs.drv` probes Slot 3 and SmartPort-classified slots only; Slot 6 ROM-less is never probed (`cogs.s:124-149`).
2. `lsslot` leaves a ROM-less slot with `+5=$A2` unnamed (`cogs_guard=1` only protects it from WPU/W5100 probes; `apps/maux/lsslot.c:287-308,326-336`).
3. `cogs_open_default` trusts `SYS_KSTAT` and returns `ENODEV` when `MAUX_CAP_COGS` is absent; it scans only on `ENOSYS` (`sdk/maux/common/cogs_open.c:36-89`). `resolve_cogs` has the same trust/fallback shape.

Minimal Phase 1 detection plan (0 kernel bytes; still HOST/spec only here):

- Add a small **read-only Slot-6 fallback probe** inside `cogs.drv` after Slot 3/SmartPort probes fail: read `+5` once; only if `$A2`, run the existing 8-sample `+1/+5/+6` probe (never read DATA, never write before pass). If found, claim hook, store slot/version, PING as today. Slot-3 W5100 and Slot-1 WPU behavior remain unchanged. The code growth is expected to fit in the **1,733 B** LC-arena slack; implementation must measure exact bytes and verify `drv_end <= $FF00` and no overlap with `w5100.drv` at `$E200`. Disclose honestly: if "zero resident bytes" is read beyond kernel to include the driver image, this is a small resident driver delta inside existing free space, with **0 kernel bytes**; the alternative userland-only fallback loses the `SYS_KSTAT`/driver capability path.
- Update userland `lsslot` branch for ROM-less `id5 == $A2`: call existing read-only `cogs_present`, set `cogs`, keep `cogs_guard=1`, print `A2CoGS` and `(Open)` when VERSION has Open bit; add host fixtures (`apps/maux/lsslot.c:131-145,287-336`).
- Update host tools/tests: `tools/a2cogs_slot6.py` currently rejects any PING proto != `REG_VERSION_4` (`tools/a2cogs_slot6.py:375-406`, compare `:398-400`); accept stock 4/5 and Open `$86`, expose backend/version in probe result, update `tools/test-a2cogs_slot6.py` fixtures. `scripts/check-cogs-boot.py` remains a stock 1.36/proto-4 fixture.
- Do **not** fabricate a SmartPort ROM to trigger existing detection: boot `devices` scans every slot a2boot classified SmartPort and calls its `$CnFF` dispatch entry (`os/maux/direct/direct.s:537-590`), so a fake ROM would be invoked as a nonexistent SmartPort device and risk boot hang/order side effects.

### 4.4 Open VERSION signature and capability-discovery handshake

- **Read-only signature:** keep `ID=$A2` at +5; report **`VERSION=$86`** at +6 and the same value as PING `proto_ver` (Technical Reference requires PING protocol version to equal VERSION, `techref.txt:1386-1389`). `$86` = bit 7 "Open CoGS class" + low nibble `6` "register-map generation 6, superset of 4/5". Stock 1.51 reports `$04`, stock 1.55 `$05`, so bit 7 distinguishes Open without any write, DATA read, or FIFO side effect. Existing callers accept any steady VERSION other than `$00/$FF/$A2` and gate features with `VERSION >= 4`; numeric `$86 >= 4` keeps `SYNC` flush gating satisfied (`cogs.s:100-112,510-512`; `sdk/maux/common/cogs_port.c:97-109,255-281`; `apps/maux/lsslot.c:131-145`; `os/maux/a2pxe/cogs6.c:42-55`). Open must implement the VERSION 4/5 features it advertises, including BULK/SYNC/wide window and VERSION 5 USTAT card-state view if low nibble 6 is claimed as superset. If the owner prefers sequential `$06`, distinguishability from future stock 6 is weaker; freeze the chosen convention before Phase 1 implementation.
- **Legacy CAPS byte:** PING caps keeps stock bit meanings NET(0), TLS(1), HTTP(2), HASH(3), RANDOM(4), JSON(5), NONCE(6), NETTOOLS(7); stock reports `$FF` (`techref.txt:1384-1426`). Open sets each bit only when that legacy capability is actually implemented; it cannot carry detailed backend identity because all eight bits are allocated. Existing Wozix callers treat caps as advisory.
- **Additive capability-discovery handshake (requires owner spec amendment):** propose one unused host-to-card command opcode, e.g. **`$7F`** ("Open CoGS capability query"), request magic `"OCGS"` + query version; reply carries magic, ABI/open version, backend bitmap (wired W5500, optional radio, TLS verified, streaming SHA/CRC, RLE/compression, storage/cache, SSH/dynamic modules absent bits), feature bitmap, and limits (FIFO/event/op limits, max module/input). Stock firmware answers unknown opcode with ERROR `$93`, sock `$FF`, code 11 UNSUPPORTED (`techref.txt:1329-1352`), so existing callers never send it and remain unaffected. Because A2-1866 Section 6 currently forbids new guest-visible protocol (`docs/architecture/cogs-open-wpu-target.md:121-127`), the query and any streaming/UDP/compression/module commands require explicit owner amendment and must be discovery-gated; Phase 1 can ship using only read-only `VERSION=$86` + legacy PING/register parity, without `$7F`.
- **Host tooling requirement:** update `tools/a2cogs_slot6.py` (and its tests), `lsslot`, `cogsctl`, and SDK accessors to decode `$86` as Open while keeping `ID=$A2`; never require a write to distinguish stock vs Open.

### 4.5 Slot-6 region scope

Phase 1 Wozix direct I/O uses the 16-register window and does not require `$Cn00` slot ROM, `$C800-$CFFF` shared ROM, SmartPort/ProDOS boot, CDA installer, config terminal, or block window. `CONTROL` bits 4-7 and USTAT parity may be implemented as no-op/zero or full compatibility as required by `VERSION` claims; any unimplemented opcode/feature must answer stock ERROR/UNSUPPORTED rather than hang. The installed stock Slot-6 card remains the bootable production device.

---

## 5. Factory vs Open CoGS Capability Matrix (Phases 1-5)

**Phase staging (offline HOST-only through Phase 4; Phase 5 is the first hardware-bearing phase):**

| Phase | Issue | Scope and gate |
|---|---|---|
| Phase 0 | `#59` | This consolidated audit/spec. Docs-only, 0 guest bytes, no PR in A2-3937. |
| Phase 1 | `#60` | Clean-room RP2350A 30-GPIO BSP + `cogs_bus.pio` + host-verified CoGS register/FIFO/parser core and detection plan. No hardware/flash. |
| Phase 2 | `#61` | Wired W5500 SPI0 MACRAW + lwIP bring-up, async TCP sockets/events, HTTP/clock plumbing; additive UDP design gated on owner protocol approval. No hardware/flash. |
| Phase 3 | `#62` | Verified TLS/HTTP/JSON, streaming SHA-256/CRC-32, bounded streaming decompression (RLE/Adler32 first; gzip/LZ4 feasibility), fail-closed fallbacks. No hardware/flash. |
| Phase 4 | `#63` | Network storage/cache services, dynamic WPU module guest seam, optional radio/Wi-Fi evaluation; all offline. No hardware/flash. |
| Phase 5 | `#64` | Owner-approved hardware bring-up/first flash of a **spare Pico 2 W/WH only**, after the First Hardware Approval Checkpoint (Section 7). Never flash the original factory fw 1.51 module/card. |

| Capability | Factory CoGS (fw 1.51/1.55) | Open CoGS target by phase |
|---|---|---|
| Bus, 16 registers `$C0n0-$C0nF`, FIFO, presence | Full: 16 regs, 4 KB/16 KB FIFOs, 2048/1024 limits, resync/SYNC, wide window, dead-cycle compensation, KSTAT-published `cogs.drv`; `$Cn00`/`$C800` ROM + SmartPort boot (`techref.txt:752-1046,1159-1269,5088-5125`; `cogs.s:1-200`). | **P1:** clean-room PIO/BSP + host register/FIFO/parser parity; Slot-6 read-only probe design (0 kernel bytes). **P2-P3:** parity hardening. **P5:** hardware timing/deadline verification. |
| Wired W5500 | SPI0 MACRAW at 24 MHz, lwIP, 200 ms poll, three dead reads reinit, SHAR/buffer-split/MACRAW recovery, wired preferred when DHCP lease present (`techref.txt:7170-7216`). | **P1:** link existing `w5500_spi.c` seam only, pins unbound/disabled. **P2:** SPI0 binding, MACRAW+DHCP/link bring-up, independent enable/disable. **P5:** hardware link/SPI qualification. |
| Async TCP sockets / links | Four outbound TCP sockets 0-3, max two TLS, events CONNECTED `$90`, DATA `$91`, CLOSED `$92`, ERROR `$93`, SEND_ACK `$9A`; no listen/accept; SEND <=2047 data B; 16 KB FIFO flow control packet pool (`techref.txt:2304-2371`; `tools/a2cogs_slot6.py:1-13,59-94`). | **P2:** stock-compatible sockets 0-3, event/flow-control semantics, SDK async service unchanged; `cogs.drv` kernel socket hook remains ENOSYS (0 kernel bytes). **P3:** TLS connect parity. **P5:** hardware qualification. |
| Async UDP / raw frames | **No UDP command**; `LINK_OPEN $40` bridge/NAT forwards raw host Ethernet/IP frames and LINK_FRAME `$96`/LINK_POLL `$44` support a host TCP/IP stack, including UDP checksum rewrite in NAT (`techref.txt:2622-2700`; `docs/architecture/a2cogs-slot6-transport.md:9-18,100-112`). | **P2/P3:** keep LINK_OPEN/LINK_FRAME raw path for parity; add an explicit UDP extension only if owner approves protocol amendment, discovery-gated via `$7F`, never claimed as stock behavior. Optionally defer UDP to after stock TCP parity. |
| TLS / HTTP / JSON / clock | mbedTLS TLS v1.2 on card with real certificate-chain verification; verified connect requires synced TIME (NTP), result 5 TLS_HANDSHAKE while TIME=0; TRUSTED/verified reported in TLS_INFO; HTTP `$20` does DNS/TCP/TLS/request/response, <=3 redirects, removes chunked encoding, DATA 1..1024 B + HTTP_DONE `$95`, RETAIN <=32 KB, KEEPALIVE, STREAM/HDRECHO/DISCARD; JSON_GET from retained body; emulator model is explicitly unverified by design, card is verified (`techref.txt:1863-1869,2182-2210,2338-2340,2373-2478`; `docs/hardware/cogs/phase-c-runbook.md:29-37`). | **P2:** HTTP request/response framing, clock/NTP plumbing. **P3:** verified TLS 1.2 with clean-room-compatible library + root bundle, TIME sync gating, TLS_INFO verified semantics, HTTP/JSON parity, explicit skip-cert flag, fail-closed on cert/clock failure. **P5:** physical certificate/HTTP qualification. |
| Streaming SHA-256 / CRC-32 | RP2350 SHA-256 peripheral backs one-shot HASH `$30` (SHA-256/double SHA, data_len equals remaining payload, max **2,045 B** = 2,048 payload minus 3-byte header); RANDOM `$31` TRNG; **no streaming/continuation, no CRC command** (`techref.txt:2479-2520`; `sdk/maux/common/cogs_sha.c:1-20,31-52`). | **P3:** additive streaming SHA-256 and CRC-32 commands (INIT/UPDATE/FINAL with explicit stream context/abort/generation isolation, large-file support, fail-closed timeout/reset); preserve one-shot HASH `$30` parity; reuse Slot-1 split-core/generation design conceptually, not its `$C090` ABI. |
| Streaming decompression | **No general compression/decompression command in stock protocol** (audio/image formats are fixed; `techref.txt` command summary `1446-1605`; grep shows no compress opcode). | **P3:** bounded streaming codec seam; RLE/Adler32 first using WPU workloads/service abstraction (`firmware/wpu-runtime/workloads/rle_compress.wpuasm`, `rle_decompress.wpuasm`, `adler32.wpuasm`); gzip/inflate/LZ4 feasibility only after format/licensing/opcode decision; never claim stock compatibility. |
| Network storage / caching | Full stock volume/cache stack: VOL_OPEN/READ/CLOSE/URL_SET/GET/MOUNT_SET/GET/WRITE/SWITCHED/STAT, 32-block/16 KB read-ahead, five-buffer pool, 664x4 KB flash warm cache (7 blocks/line), LRU/BUSY, SmartPort/ProDOS, pending ejects (`techref.txt:3975-4155,706-718`) and `techref.txt:1446-1605` opcodes `$50-$5B`. | **P4:** deferred; not needed for Phase 1 Wozix `cogs.drv` (driver has no volume API). Design volume protocol/block cache after bus/network/TLS and implement flash-safe reset/XIP deferral with fail-closed behavior; no storage claim before qualification. |
| Dynamic WPU modules | **No dynamic module service in stock CoGS**; fixed firmware services only. | **P4:** WPU1 verifier/VM/bridge already host-tested and linked internally (3 slots, 4208 B module, 64 KiB caller arena, fuel cap, opcodes `0x20..0x2A`; `wpu_mod.h:15-24,37-48`; `wpu_rp2350_bridge.h:30-70,109-118`). Keep WPU framed runtime on internal/USB control plane first; expose additive CoGS guest commands only after frozen ABI/owner approval, zero dynamic allocation, fail-closed verify. |
| Wi-Fi / radio | CYW43439 802.11n, WIFI_SCAN/JOIN/SAVE, dual interface with wired preferred; W5500 + radio share lwIP (`techref.txt:7072-7099,7170-7216`). | **P4 optional:** needs clean RP2350A Pico 2 W board header + CYW43 SDK bring-up; current open CMake defaults to `pico2` and links no CYW43 radio path (`CMakeLists.txt:25-30,160-185`). Not a Phase 1 blocker; wired W5500 first. |
| SSH / legacy-only services | No SSH/SSHv2 opcode in Technical Reference; host Stage-1 SSH bridge exists (`docs/architecture/wozix-ssh-bridge.md:1-6`). Stock also has GS/OS tools, CDA installer, catalog UI, Apple /// SOS, audio streams/player, printing/screenshots, slot ROM/SmartPort. | **Out of scope / non-goals** for Phases 1-5 except stock compatibility where callers require; SSH remains separate Stage-2 track; do not promise GS/OS blobs, CDA/config terminal, audio, printing, or SmartPort boot in Phase 1. |

Compatibility note: the installed card is fw **1.51** (`VERSION=$04`); reference fw 1.55 reports `$05` and adds card-state USTAT view (`techref.txt:734-744,913-939,1040-1046`; `tools/a2cogs_slot6.py:41,375-406`). Open CoGS must first satisfy Wozix/`cogs.drv` compatibility against the installed 1.51 baseline, then implement all semantics it advertises under `VERSION=$86` (including VERSION 4/5 features).

---

## 6. Reusable Open-Source Dependencies & Licensing Audit

### 6.1 License inventory

| Component | Origin / source of record | License | Clean-room compatibility / decision |
|---|---|---|---|
| pico-sdk + CYW43 driver | Raspberry Pi Ltd and contributors; `techref.txt:9844-9846` | **BSD-3-Clause** | Compatible; required for RP2350A, PIO, SPI0, USB, flash, and optional CYW43439. Preserve copyright/notice; do not relicense. |
| A2Pico PIO bus library (vendored) | Oliver Schmidt, `oliverschmidt/a2pico @ 3dde515a`; `techref.txt:9828-9831`; `vendor/a2pico/LICENSE` | **MIT** | Compatible; however its direct-pin PIO/board is not suitable for CoGS wiring (Section 3). Reuse license-compatible idioms only; clean-room CoGS PIO is lab-authored. |
| A2Pico carrier hardware | Ralle Palaveev; `techref.txt:9832-9834` | **Open hardware** | Reference only; CoGS carrier design files are not published (`techref.txt:9816-9822`). Do not copy proprietary carrier design. |
| lwIP | lwIP project, Swedish Institute of Computer Science; `techref.txt:9847-9850` | **BSD-3-Clause** | Compatible; stock runs lwIP over W5500 MACRAW + radio. Needs measured RAM/flash budget. |
| mbedTLS | Arm Ltd and contributors; `techref.txt:9851-9853` | **Apache-2.0** | Compatible; stock-proven TLS 1.2 with certificate verification (`techref.txt:2201-2205,2338-2340`). Preserve LICENSE/NOTICE and any patent/attribution terms. |
| wolfSSL | wolfSSL Inc. (external upstream; not in techref Appendix D) | **GPLv2 / commercial dual license** | **Not selected by default:** GPL obligations are incompatible with a permissive clean-room open firmware unless the owner accepts GPL or a commercial license; also verify RAM/flash footprint. Avoid unless explicitly approved. |
| BearSSL | Thomas Pornin (external upstream; not in techref Appendix D) | **MIT** | Compatible permissive alternative; small embedded TLS 1.2 client footprint useful if RAM/flash pressure rules out mbedTLS; lacks some higher-level features/TLS 1.3. Verify pinned version, CVE/maintenance status, and certificate/clock features before use. |
| WIZnet W5500 reference design | WIZnet; `techref.txt:9835-9837` | **Vendor reference** (analog section) | Hardware reference only, not a software license; use MACRAW/PHY layout guidance, no source copying. |
| WIZnet ioLibrary/W5500 software (if used) | WIZnet ioLibrary_Driver upstream (not vendored here; not listed in techref Appendix D) | **BSD-3-Clause permissive class (brief cites BSD-3; exact upstream LICENSE not present in cached sources -> `[Trusted - verify pinned LICENSE before vendoring]`)** | Compatible permissive family if pinned license confirms BSD-3/MIT; **Phase 1 does not require it**: the lab-authored `firmware/wpu-rp2350/src/w5500_spi.c` seam implements the SPI frame/register subset and is host-tested. If ioLibrary is added for MACRAW/lwIP, record exact commit/LICENSE/notice first. |
| Mozilla NSS root bundle | Mozilla NSS via curl extraction; `techref.txt:9857-9859` | **MPL-2.0** | Compatible file-level copyleft; retain license/notices and source availability obligations for any modified MPL files. Root bundle itself is data; verify exact upstream extraction license/notice. |
| minimp3 | Lion (github.com/lieff/minimp3); `techref.txt:9854-9856` | **CC0** | Compatible/public-domain dedication; optional audio parity, not Phase 1. |
| fujinet-lib | FujiNet project; `techref.txt:9898-9902` | **GPL-3** | **Not compatible/used by CoGS**; do not import into Open CoGS firmware. |
| CoGS SDK | Rob Perissi / a2cogs.com; `techref.txt:9818-9820` | **MIT** | Reference for protocol/caller behavior; stock firmware source is unpublished and proprietary, so Open CoGS must be clean-room from the Technical Reference and lab sources, not copied firmware. |
| SSH candidates (out of scope) | dropbear (MIT), libssh2 (BSD-3), wolfSSH (GPLv3/commercial) | MIT / BSD-3 / GPLv3+commercial | No SSH in stock; separate Stage-2 track. If ever added, dropbear (MIT, small) or libssh2 (BSD-3, larger) are license-compatible; wolfSSH is not permissive. |

### 6.2 Flash and RAM budgets

- **Hardware envelope:** RP2350A Pico 2 W module has **520 KB SRAM** and **4 MB QSPI flash** (`techref.txt:692-698,7084-7086`). Stock fw 1.55 measures: static RAM **314,104 B** against build limit **321,548 B** => **7,444 B** build headroom; flash **1,305,724 B** of **1,310,720 B** used => **4,996 B** free; download **1,301,628 B** fits separate staging space since fw 1.32 (`techref.txt:692-700`; download size from A2-3913 audit of the same reference; `[Trusted - reported reference measurement]`). These are the stock firmware's numbers, not an Open CoGS reservation.
- **Stock memory consumers to preserve/replace in Open budget:** bus rings 4 KB host-to-card + 16 KB card-to-host = **20 KB SRAM** (`techref.txt:706-718`), plus lwIP, mbedTLS, TLS/HTTP buffers, heap, flash warm cache (664 sectors x 4 KB = **2,719,744 B** in flash), settings/screenshots, and staging (`techref.txt:692-718`). The current open CoGS placeholder uses 512/512 byte WPU rings, which are too small for CoGS and must not be mistaken for the final budget (`wpu_board_cogs_open.c:41-43`).
- **Open budget rules (Phase 1-4 HOST gates):** record linked `.text/.rodata/.data/.bss` and `.uf2` sizes via `scripts/check-cogs-open-bsp.sh:80-98` or equivalent; record runtime heap high-water on HOST model; do not assume stock's 7,444 B RAM / 4,996 B flash headroom transfers to Open. Every added dependency (lwIP, mbedTLS/BearSSL, root bundle, HTTP/JSON, storage cache, WPU runtime) must have an explicit measured static+dynamic cost and documented margin before Phase 5. If mbedTLS+root bundle does not fit with required HTTP buffering, BearSSL (MIT) is the fallback evaluated on measured footprint; wolfSSL is not preferred due to licensing. No dynamic allocation in WPU runtime/bridge; keep caller-owned arenas.
- **Phase 1 gate:** `firmware/wpu-rp2350` host suite (plain + ASan/UBSan) and continuity guard tests run via `scripts/check-cogs-open-bsp.sh:38-105`; cross-build/ELF stack/size evidence is HOST-only and does not flash anything.

---

## 7. Physical Rollback & Preservation Procedure and Hardware Approval Checkpoint

### 7.1 First Hardware Approval Checkpoint (strictly before Phase 5 `#64`)

Phases 0-4 are strictly **offline HOST work**: no physical card access, no flashing, no hardware swap, no power/bus probing, no purchases, no upstream contact. **Phase 5 (`#64`) MUST NOT begin until the owner explicitly approves** the First Hardware Approval Checkpoint, recording: exact target/carrier ID and revision, spare module identity/serial, completed unpowered DMM continuity record (including transceiver OE/DIR polarities), qualified artifact SHA/size/UF2 and host test evidence, tested recovery path, bench lease/authorization, and rollback plan. The original socketed factory fw 1.51 Pico/card is **never** to be flashed, erased, or modified. If approval is absent or any continuity item is unproven, stay offline.

### 7.2 Preservation of the original factory fw 1.51 Pico

1. **Plan and document first:** photograph and record the installed carrier revision (expected production 3.2; firmware cannot distinguish revisions), module orientation in `SKT1`/`SKT2`, socket/pin-1 markings, labels/serial, J1 state, slot-6 edge position, and surrounding cabling. Do not power the card while touching/removing the module.
2. **Power off and discharge:** shut down the Apple II, switch off/unplug power, wait for supply discharge; use an ESD-safe mat, wrist strap, and grounded workstation. Handle the Pico module by board edges; never touch exposed components or the BOOTSEL button during removal.
3. **Remove original untouched:** lift the original factory **fw 1.51 Pico** module vertically from its two 20-pin sockets (`SKT1`/`SKT2`; `techref.txt:7228-7236`) without soldering or prying; inspect for bent pins without applying power. Place it immediately in a labeled anti-static ESD bag/box with desiccant, labeled `FACTORY A2CoGS fw 1.51 - DO NOT FLASH / DO NOT CONNECT`; record storage location/time/photos. Never connect it to a programmer, never run erase/write/BT/Wi-Fi credentials changes, and never reflash it.
4. **Spare module preparation:** install only the owner-approved spare **Pico 2 W/WH** (RP2350A, 30 GPIO, 4 MB flash, CYW43439) into `SKT1`/`SKT2` with correct orientation and full seating. Confirm it is not the original factory module. Keep the original stored until rollback or final owner disposition.

### 7.3 Unpowered electrical and continuity gate (before first power/flash)

1. With the carrier unpowered and spare installed (or off-carrier as required by A2-1866 Section 5), use a DMM in continuity mode to verify every Pico header pin against the carrier netlist/schematic and the Section 2 table: ENBL=2, A0-A11/RW=3-15, shared D0-D7=3-10, PHI1=16, /RESET=17, IRQ=18, ADDR_OE=26, DATA_OE=27, DATA_DIR=28, W5500 CS=0, INT=1, MOSI=19, MISO=20, SCK=22, /RST=RC. Record per-net meter readings.
2. Explicitly verify the **unconfirmed OE/DIR polarities** (`ADDR_OE`, `DATA_OE`, `DATA_DIR`) and safe unpowered levels; determine which level disables each transceiver and which DATA_DIR level points toward RP2350. Do not clear `WPU_PINMAP_FLAG_UNPROBED` or compile a "verified" pin map until this record exists; `wpu_board_cogs_open.c:25-27` deliberately `#error`s if a continuity macro is set while the map is still placeholder.
3. Confirm 5 V/3.3 V translation (no direct 5 V to RP2350), J1 power-select header behavior, 3.3 V rail availability, and slot 5 V current budget. Confirm no pin drives the bus before firmware timing lock (`docs/architecture/cogs-open-wpu-target.md:58-75`).
4. Only after owner approval/continuity record: scope/logic-analyzer verify ENBL fall, PHI1 edge, address latch, OE/DIR sequencing, non-overlap of ADDR_OE/DATA_OE, and read deadline (~500 ns) before connecting the bus to an Apple II.

### 7.4 Bench bring-up and rollback

1. **USB-only spare smoke (off-carrier/off-slot as applicable, J1 open):** flash a known-good image via BOOTSEL/UF2 to the **spare only**, confirm PING/CAPS/ECHO over USB CDC, reflash previous image and confirm identical answers (reversibility). Run loopback compute with bus unconnected; owner-gated reset must refuse without owner token; W5500 independence checks (Ethernet unplugged compute still answers; compute halted link state still reports) per A2-1866 Section 5 (`docs/architecture/cogs-open-wpu-target.md:95-119`). Never automate flashes; recovery is UF2 + BOOTSEL + owner-only (`wpu_board_cogs_open.c:34-48`; `main_cogs_open.c:84-105`).
2. **Carrier insertion/first bus lock:** separate owner authorization and bench lease; only after 1-3 pass. First guest-visible test is bounded and watchful; no stock card modification.
3. **Rollback procedure:** power off/unplug, ESD-safe workspace; remove spare module; reinstall the original factory fw 1.51 Pico module in the recorded orientation into `SKT1`/`SKT2`, visually verify all pins and seating; restore the carrier to Slot 6; power on stock Wozix and verify: `ID=$A2`, `VERSION=$04` (fw 1.51), PING firmware 1.51/proto 4, `cogs.drv` Slot 6 healthy, NTP/network normal, Slot-3 Uthernet II unaffected, stock boot unchanged. Record evidence and return spare to labeled storage; verify original module remained untouched and never flashed. If any anomaly appears, stop, preserve state, and do not proceed with further hardware/flash.
4. **Stop conditions:** no hardware touch, flash, purchase, upstream outreach, or new PR without explicit authorization; original factory module/card stays untouched in ESD-safe storage until rollback/owner disposition.

---

## 8. GH #59 Phase 0 Acceptance Criteria Traceability

| GH #59 criterion | Where covered | Status |
|---|---|---|
| Hardware & Carrier Audit: installed `a2e0` Slot-6 fw 1.51 carrier vs Rev 3.2 socketed Pico 2 W (RP2350A, 30 GPIO, 4 MB flash) & spare compatibility | Sections 1.1-1.2 | Covered; installed carrier rev/spare inventory flagged Trusted pending owner physical check. |
| Complete verified pin mapping, electrical constraints, bus timing & reset behavior; W5500 SPI0 zero overlap; unconfirmed OE/DIR polarities flagged Trusted / Pending Unpowered DMM Continuity Check | Sections 2.1-2.3 | Covered; polarity/continuity explicitly gated before Phase 5. |
| Crucial PIO incompatibility & clean-room Phase 1 architecture: vendored `a2pico2.pio` (`3dde515a`, direct-pin RP2350B 48-GPIO) cannot link unchanged; clean-room `cogs_bus.pio` + Core-0 bus ISR/PIO vs Core-1 W5500/service; reusable WPU infra vs CoGS BSP | Sections 3.1-3.5 | Covered; split-plane architecture requires owner amendment to A2-1866 Section 6. |
| Backward-compatible `$C0E0-$C0EF` register/FIFO profile, `cogs.drv` 2,107 B / 1,733 B arena free / 0 kernel bytes, read-only Open `VERSION` `$86` & capability handshake | Sections 4.1-4.5 | Covered; direct HOST assembly measurement reproduced; host-tool updates identified. |
| Factory vs Open capability matrix Phases 1-5 (wired W5500, async TCP/UDP, TLS/HTTP, streaming decomp/SHA-256, net storage, dynamic WPU modules) | Section 5 | Covered; Phase 5 gated on owner hardware approval. |
| Reusable open-source dependencies & licensing (pico-sdk BSD-3, ioLibrary/W5500 BSD-3, lwIP BSD-3, mbedTLS/wolfSSL/BearSSL, flash/RAM budgets) | Section 6 | Covered; ioLibrary exact upstream LICENSE flagged Trusted pending pin; mbedTLS/BearSSL/wolfSSL tradeoffs and stock budgets recorded. |
| Physical rollback & preservation: original socketed factory fw 1.51 Pico untouched in ESD-safe storage; First Hardware Approval Checkpoint strictly before Phase 5 `#64` | Section 7 | Covered; strict owner gate before any hardware/flashing. |

---

## 9. Proven / Tested / Trusted / Out of Scope

### Proven (direct from cached Technical Reference and repository at base SHA)

- Hardware architecture/board details: Pico 2 W RP2350A dual 200 MHz, 520 KB SRAM, 4 MB QSPI flash, CYW43439, W5500 SPI0 MACRAW, 3x74LVC245 muxed bus, production board Rev 3.2, same interface across revisions, firmware cannot distinguish revisions (`techref.txt:625-787,7071-7241`).
- Complete pin table and zero GPIO overlap; W5500 SPI pin set; power/J1/sockets; bus timing (~500 ns read deadline, 2 us dead-cycle compensation, 16-bit index hazard, reset behavior, CONTROL/SYNC semantics) (`techref.txt:649-663,752-1046,1159-1269,4817-5125,7102-7236`).
- Vendored `a2pico` commit/pins/programs/board header are standard direct-pin RP2350B/48-GPIO/2 MiB and cannot link unchanged for CoGS; open target currently has no PIO, placeholder zero map, USB-only main, disabled W5500 (`a2pico2.pio:31-190`; `a2pico.h:39-43`; `a2pico2.c:104-205,219-244`; `a2pico2.h:5-7,29-66`; `CMakeLists.txt:25-30,160-245`; `wpu_board_cogs_open.c:25-48`; `main_cogs_open.c:84-105`).
- `cogs.drv` source/ABI behavior, `cogs.drv` measured 2,107 B image and 1,733 B free LC arena, 0 kernel bytes capability path via KSTAT patch 0039, SDK/tool detection gaps (`cogs.s:1-200,855-875`; `cogs-abi.md:1-158`; `cogs_port.c:35-109,255-281`; `cogs_open.c:36-89`; `lsslot.c:131-145,287-336`; `tools/a2cogs_slot6.py:375-406`).
- Factory protocol/capabilities: 16 regs, 2048/1024 limits, TCP sockets 0-3 no UDP/listen/accept, mbedTLS verified TLS 1.2/clock gating, HTTP/JSON/32 KB retain, one-shot HASH max 2045 B, no streaming/CRC/compression/SSH/dynamic modules; licensing and stock RAM/flash measurements (`techref.txt:752-1046,1163-1426,1446-1605,1863-1869,2182-2210,2304-2520,2622-2700,3975-4155,9838-9902`).
- WPU reusable core facts: `wpu_ring`, `wpu_proto`, `USB CDC`, `w5500_spi` seam, WPU runtime/bridge bounds, current BSP limitations (`wpu_bsp.h:26-59,101-186`; `wpu_gpio_safe.c:15-75`; `w5500_spi.c:25-186`; `wpu_usb_cdc.h:1-73`; `wpu_mod.h:15-24,37-48`; `wpu_rp2350_bridge.h:30-70,109-118`; `wpu_board_cogs.c:67-129`).

### Tested (HOST-only checks executed for this task)

- Worktree `worktrees/a2-A2-3937` created on branch `docs/a2-A2-3937-open-cogs-phase0` from `git-host/main` `ba68ac2731222b7512a0d63da7cf61f20b34cb02`; linked `toolchains/.install` and git-ignored `third_party/src/maux-patched` from the integration checkout (worktree-local scratch); `ctxpack list` and `ctxpack check` run (6 packs valid with stale warnings relative to old `built_at_sha`; no pack claims relied on unverified).
- Direct cc65 reassembly of unchanged `cogs.s` into `/tmp/wozix-3937-build` reproduced **2,107 B**, sha256 `c47ae7361f3e085a29bfe89635e2f4211e12a9dd23d09b38bfa5c71c968279f2`, `drv_end=$F83B`, 1,733 B free to `$FF00`.
- Final `git diff --check`, ASCII check (all bytes < 128), and `git diff --name-only git-host/main..HEAD` = only `docs/research/open-cogs-phase0-audit.md` (verified after commit in the task handback).

### Trusted (source authority / unverified boundaries)

- Cached Technical Reference Rev 52 / fw 1.55 is the protocol/hardware authority; installed bench fw 1.51 behavior differences are limited to known VERSION 4 vs 5/USTAT and referenced 1.51 notes; no MAME/hardware run in this task.
- Physical carrier revision (expected 3.2), J1 state, spare Pico inventory/identity, OE/DIR active polarities, PHI1 edge timing, transceiver propagation margin, and current/power budgets are **Trusted / Pending Unpowered DMM Continuity Check**; no pin is physically verified here and no firmware may drive the bus before that record.
- A2-3913/A2-3914 input findings are treated as prior offline audit reports; where integrated above, key repository facts were re-read/cross-checked and `cogs.drv` size was re-measured. Existing host-test counts/RFC count references are reported, not re-run in this docs-only task.
- ioLibrary/W5500 software BSD-3 designation is from the assignment brief; cached techref Appendix D only names "Vendor reference" for the W5500 analog section. Exact upstream ioLibrary LICENSE/commit must be recorded before any vendoring.

### Out of Scope

- No code, kernel, SDK, app, driver, firmware, RTL, or CI file changes; only `docs/research/open-cogs-phase0-audit.md` is committed. No git-host push or PR opened (open-PR limit saturated; doc staged local branch only). No MAME/Docker boots, no `/dev/ttyUSB0`, no hardware access/continuity measurement, no flashing/erasing, no purchases, no upstream outreach, no changes to installed Slot-6 fw 1.51 card or stock Wozix/Slot-3 network behavior, no PCB/carrier revision design, and no performance certification of Open CoGS.

---

## 10. Appendix - Provenance & Exact Coordinates

- **Base commit:** `ba68ac2731222b7512a0d63da7cf61f20b34cb02` (`git-host/main`).
- **Cached Technical Reference:** `upstream-cache/a2cogs-docs/techref.txt`, 9903 lines, manual rev 52, firmware 1.55, built 2026-12-25, 234436 bytes, sha256 `bb03ced57b60912094c48db34e49f3c8d1131c5159342fb647229ca09592d21b` (manifest `upstream-cache/a2cogs-docs/CACHE-MANIFEST.md`, fetched 2026-12-27T16:32:27Z).
- **Prior audits consolidated:** `[internal-coordination]`; `[internal-coordination]`.
- **Git blob SHA-1 provenance at base (`git rev-parse HEAD:<path>`):**

| Path | Git blob SHA-1 |
|---|---|
| `docs/architecture/cogs-open-wpu-target.md` | `ceb95774b87614fc6a4e0729c297e9a43e79ff6f` |
| `docs/architecture/a2cogs-slot6-transport.md` | `c71ba1de6339d799aeca8c3083db38b970d21d23` |
| `docs/hardware/cogs/phase-c-runbook.md` | `68e18907c64cfade760247f9b4361c9b9feb1a0e` |
| `os/maux/direct/drv/cogs.s` | `efbf835d23e4f31fae68da0c3865eea6eed4c4fe` |
| `os/maux/direct/drv/cogs-abi.md` | `0262790988960d07db061e8193123b1593c431e4` |
| `sdk/maux/common/cogs_port.c` | `6adf1bbc2cf594b7308cdf6c7c130334e164428d` |
| `sdk/maux/common/cogs_open.c` | `b2da7b51f1cb368d7fe3cc63e1e93418693ea236` |
| `sdk/maux/common/cogs_sha.c` | `09e63d87a22b1f2ec465b92c19f737f45712f6d7` |
| `tools/a2cogs_slot6.py` | `7dd5f98b52c09c5a1ac558fde944b7acb01a16be` |
| `firmware/wpu-rp2350/pico/vendor/a2pico/a2pico2.pio` | `01556431c3a41955fe1f83f2bdbf6e6130800534` |
| `firmware/wpu-rp2350/pico/vendor/a2pico/a2pico.h` | `41a80023ef4d80cbba39d17d3138ac49f0584c99` |
| `firmware/wpu-rp2350/pico/vendor/a2pico/a2pico2.c` | `e9b4551dc87f752601076abc603ded63d458d42b` |
| `firmware/wpu-rp2350/pico/boards/a2pico2.h` | `7affb217274a6c0059958143cfcd53631fe09363` |
| `firmware/wpu-rp2350/src/wpu_board_cogs_open.c` | `a6d9171223058433522209aff75f2c162e694298` |
| `firmware/wpu-rp2350/pico/main_cogs_open.c` | `2a667a33b9ac62f94d4581dfb246b016bb6c08ff` |
| `firmware/wpu-rp2350/src/wpu_gpio_safe.c` | `b2de676449dcf91b70e36bee23615b2a4d94f762` |
| `firmware/wpu-rp2350/src/w5500_spi.c` | `b05ca24ba5b027c2ba067a0b0effa4067ed94c73` |
| `firmware/wpu-rp2350/include/wpu_bsp.h` | `0def386aef858fe324fbb8515c76473f58352654` |
| `firmware/wpu-runtime/include/wpu_mod.h` | `8e0f6d4c3d305c65ea6d344a3d8aef95e47b0b51` |
| `firmware/wpu-runtime/include/wpu_rp2350_bridge.h` | `82004ba800ae68f144bb4927686110cbfde4e41c` |

- **Reproduced `cogs.drv` build command (HOST, scratch removed before handback):** `ca65 -g --cpu 65C02 -I os/maux/direct/drv -o /tmp/wozix-3937-build/cogs.o os/maux/direct/drv/cogs.s && ld65 -C os/maux/direct/drv/drv.cfg -S 0xF000 -o /tmp/wozix-3937-build/cogs.drv /tmp/wozix-3937-build/cogs.o`.
