# VirtIO-65: a small request/completion interface for intelligent peripherals

Status (2026-12-01):
- **Research prototype:** Go model `internal/vio65` (tests pass) and
  65C02 driver primitives in `benchmarks/arch/vio65` (sim65-measured).
- **Not implemented** in maux, A2MON or any card firmware.
- **Not compatible with VirtIO:** it borrows the principles, not the
  specification.

## 1. Why

- **One driver for many devices.** Every transport and every device
  class needs the same five things: discovery, a bounded way to submit
  work, a bounded way to learn results, flow control, and recovery.
  One small interface lets maux have one driver for block storage,
  sockets, consoles, entropy and offload services, whether they sit
  behind the SSC today or on an A2Pico card later.
- **Buffering where the CPU can't.** It also moves the expensive part,
  buffering and protocol work, to where it is cheap. The measurements
  in [maux-architecture.md](maux-architecture.md#51-measured-constraints)
  show the 6502 can't service a byte per interrupt reliably under
  maux.

## 2. Constraints

1. **CPU:** about 1 MHz, 8 bits. A descriptor must be a few bytes and
   parsable without multiplication. 8-bit tags.
2. **Banked memory, no IOMMU.** The device cannot address process
   memory. Data moves through the device's own registers or window,
   with the 6502 doing the copy, which can go straight into any bank.
3. **No DMA on the cards we have.** Every A2Pico variant wires A0–A11,
   D0–D7, R/W, Φ, RESET, `/IRQ` and an enable combined from `/DEVSEL`,
   `/IOSEL` and `/IOSTRB` ([A2Pico README](https://github.com/oliverschmidt/a2pico),
   read 2026-12-01). No `/DMA`, no RDY, no A12–A15. The card answers
   only its slot spaces: `$C0n0–$C0nF`, `$Cn00–$CnFF` and the shared
   `$C800–$CFFF`. It can raise `/IRQ`.
4. **Transport independence.** The same descriptors and completions on
   serial (V1) and the register FIFO (V2), so the maux driver and
   services don't change when the hardware does.

## 3. Interface

**Descriptor**, 8 bytes:

| dev | op | tag | flags | len (LE16) | arg (LE16) |
|---|---|---|---|---|---|

- `dev` selects a logical device behind the slot (several devices can
  share one physical slot: feature `MULTI`).
- `tag` is chosen by the driver and unique while in flight.
- `flags`:
  - `WRITE` means data travels to the device;
  - `NOIRQ` means don't interrupt for this completion;
  - `CANCEL` (bit 7) cancels the request with this tag.
- `arg` is a block number, an offset or a socket handle; larger
  arguments travel as data.

**Completion**, 6 bytes plus data:

| dev | tag | status | flags | len (LE16) |
|---|---|---|---|---|

Status codes: `OK`, `BADOP`, `BADARG`, `IOERR`, `CANCELLED`, `RESET`,
`BUSY`.

**Rules (all exercised by `go test ./internal/vio65`):**
1. **Exactly once.** Every accepted request completes exactly once,
   including cancelled requests and requests discarded by reset. A
   kernel can therefore release every buffer and wake every waiter;
   process exit can't leak requests.
2. **Bounded queues.** The submission and completion queues are
   bounded. The negotiated depth is the driver's credit: it never
   submits more than `depth` requests in flight, so the device never
   drops one. "Full" is learned before sending, with no round trip.
3. **Feature negotiation after every reset:** `IRQ`, `WINDOW`,
   `CANCEL`, `EVENTIDX` (interrupt suppression), `MULTI`. The device
   offers, and the driver accepts a subset. Nothing works until
   negotiated.
4. **Cancellation is best effort.** A queued request is cancelled; a
   started request completes normally.
5. **Reset** discards device-side work, completes everything
   outstanding with `RESET` and requires renegotiation.
6. **Interrupts** assert while the completion queue holds a completion
   that didn't ask for `NOIRQ`. The level-triggered line suits the
   wired-OR `/IRQ`.
7. **Errors are statuses**, never silence: unknown device or op,
   out-of-range argument, backend failure.

## 4. Transports

### V1: framed serial (works with today's hardware)

- **Frames:** `$7E` body CRC-16 `$7E` with escaping, as the SSC work
  already uses.
- **Batching:** a request frame carries a batch of descriptors (and
  write data); a completion frame carries all available completions.
  One frame per batch is the serial form of "notify once".
- **Device end:** the host gateway, or later a card's firmware.
- **Pacing:** the credit (queue depth) bounds outstanding work. The
  link itself still needs receiver pacing, because the 6551 holds one
  byte:
  - polled bursts sized by the receiver at 115200 (my SSC engine), or
  - one credit per byte at 9600 under maux interrupts (today's
    patch 0005 protocol).

V1 is how to prototype services (block, sockets, compile service)
before any new hardware is involved.

### V2: memory-mapped FIFO (A2Pico-class card)

Slot n registers, X = n × 16:

| Offset | Name | Access |
|---|---|---|
| `$C080,X` | STATUS | r: b7 completion waiting, b6 submission queue full, b5 needs reset, b0 ready |
| `$C081,X` | CTRL | w: b7 reset, b6 IRQ enable, b0 acknowledge IRQ |
| `$C082,X` | SEL | w: logical device / config index |
| `$C083,X` | CFG | r/w: config byte at index, auto-increment (features, depth, device class) |
| `$C084,X` | SQ | w: descriptor byte; the 8th byte enqueues (doorbell) |
| `$C085,X` | CQ | r: completion byte; the 6th byte dequeues |
| `$C086,X` | DATA | r/w: data port, auto-increment |
| `$C087,X` | WIN | w: peripheral buffer page mapped at `$C800–$CFFF` |
| `$C088–$C08F,X` | — | reserved (per-device doorbells, interrupt reason) |

**Discovery:** the slot ROM at `$Cn00` carries an ID signature, the
same scan maux uses for the SSC. CFG then gives the device classes
behind the slot.

**Several logical devices** share one slot through `dev` in each
descriptor (or SEL for configuration). The slot needs one ROM page and
16 registers whatever the number of devices.

**`$C800` is shared by all slots** (last `$CnXX` access wins). A
driver claims it by touching `$CnXX` and releases with `$CFFF`. It
must not be used from an interrupt handler unless the handler saves
and restores the owner. Prefer the data port in ISRs.

**Measured driver cost** (sim65, 65C02, registers modelled as RAM; the
card must answer within the bus cycle, which A2Pico's PIO state
machines are built for):

| Primitive | Cycles |
|---|---:|
| submit one descriptor | 175 |
| reap one completion | 121 |
| 512 bytes through DATA | 7,715 (15.1 per byte) |
| 512 bytes through the window, unrolled | 6,129 (12.0 per byte) |

**Modelled 512-byte block read** (`go test -run CostReport -v
./internal/vio65`):

| Transport | Cycles per byte |
|---|---:|
| FIFO | 12.6 |
| serial, polled at 115200 | 67.8 (and wire-limited to ~11 KB/s) |
| serial, interrupt per byte | ~207 (estimate) |

maux's current ProDOS read path is 64–76 cycles per byte end to end
[D].

The stores can target any process bank directly: I/O reads ignore
RAMRD and `$C073`, so no bounce through main is needed, unlike
BankCopy's 39 cycles per byte for bank to bank.

### V3: shared memory or DMA (future only)

Not possible with A2Pico (no `/DMA`, no RDY, no A12–A15). A card that
wants it must, on the Apple IIe bus:
- **Bus arbitration:** assert `/DMA` to take the bus. The CPU then
  stalls mid-instruction. Respect the DMA daisy chain (A2FPGA in slot 7
  is documented as not passing it).
- **Timing:** keep the 6502's dynamic registers alive by limiting how
  long `/DMA` is held, and refresh motherboard DRAM itself, or it
  decays.
- **Bank selection:** drive `$C073` and the RAMRD/RAMWRT/80STORE state
  for the target bank itself, which collides with the kernel's view
  of the selected bank. Hardware semantics on RAMWorks under DMA are
  unverified.
- **Synchronisation:** a completion protocol so the kernel never reads
  a buffer mid-transfer.

An FPGA card (A2FPGA-class) could in principle do this. The gain over
V2 is about 12 cycles per byte of CPU time, which matters only for
bulk data. **Recommendation: don't design for V3** until V2 is in use
and measured.

## 5. Device classes worth building, in order

| # | Device | Value | Notes |
|---|---|---|---|
| 1 | Serial/console channel with a FIFO | removes the single biggest physical blocker (one-byte 6551) for logins and networking | A2Pico SSC firmware exists; a VirtIO-65 console class allows several channels per slot |
| 2 | Block storage | 5x cheaper per byte than today's path; asynchronous reads | as a ProDOS-shaped unit, so maux and ProDOS see it unchanged |
| 3 | Raw Ethernet frames | lets Agent 1's native TCP/IP run on real Ethernet with buffering | Uthernet II (W5100 MACRAW) covers this without VirtIO-65 |
| 4 | Offloaded TCP/UDP sockets | TLS, DNS and long-latency work stay off the 6502 | same socket file kind as native TCP |
| 5 | Entropy, real-time clock, timers | cheap, simple first devices to qualify the transport | |
| 6 | Remote filesystem / compile service | development workflow | service-level protocol over class 4 or a dedicated class |
| 7 | Trace, profiling, compression | developer tools | compression only below 115200-class links (see compression study) |
| — | Graphics acceleration | low value for a Unix workload | deferred |

**Peripheral-side data movement** (for example, Ethernet to SD on a
card) is attractive but must keep the filesystem coherent. A card
that writes files behind ProDOS' back invalidates whatever maux or
ProDOS has cached. Rules if this is ever built:
- the card owns a separate volume while it writes;
- maux mounts it only after the card publishes a completion;
- or the card exposes the result as a new, immutable file, and maux
  learns about it through the device's completion queue.

## 6. Open questions (verify before building)

- **A2Pico firmware limits:** can the PIO firmware answer a
  register read within the 6502's read window for every register?
  The A2Pico library suggests yes; measure with a test firmware.
- **`/IRQ` sharing:** does it work with the SSC and the A2FPGA's
  virtual Mockingboard (shared wired-OR line), and does the A2FPGA in
  slot 7 affect it?
- **Slot space:** one slot for several logical devices conserves
  slots, and the owner's plan has none spare.
