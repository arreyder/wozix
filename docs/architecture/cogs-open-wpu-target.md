# Clean-Slate Open CoGS Target — Engineering Spec (A2-1866)

Status: **specification only**. No firmware, carrier, or bench work is
authorized by this document. The installed Slot-6 original CoGS Pico
(fw 1.51) is production equipment and remains untouched; this target
is for the spare socketed Pico 2 WH only, and carrier installation
requires a separate owner-gated step.

## 1. Purpose and reuse boundary

- Reuse the common WPU architecture (`firmware/wpu-rp2350/`): board
  descriptor (`wpu_board_t`), logical pin map (`wpu_pinmap_t`), bridge
  protocol, and host-side ROCK contracts. The new target is one more
  board descriptor, not a fork of the bridge.
- Conservative defaults inherited from `wpu_board_cogs.c` (pin commit
  `a900db9a`): every destructive operation owner-gated
  (`WPU_CAP_OWNER_GATED_RESET`), resident-firmware guard
  (`coGS_guard = 1`), recovery = UF2 + BOOTSEL + owner-only
  (`WPU_REC_UF2 | WPU_REC_BOOTSEL | WPU_REC_OWNER_ONLY`). No automated
  flash path may exist.
- Slot assignment follows the existing bench layout
  (`docs/hardware/cogs/phase-c-runbook.md` at `a900db9a`): Slot 6 =
  CoGS, Slot 3 = Uthernet II (W5100), Slot 2 = SSC. The open target
  must not change Slot-3 networking expectations.

## 2. Carrier pinout and electrical requirements

**Every physical pin assignment for this carrier is
`NEEDS-PHYSICAL-CONTINUITY-CHECK`.** The existing CoGS board pin map
is explicitly UNPROBED (`wpu_board_cogs.c`: `.gpio = {0u}`,
`WPU_PINMAP_FLAG_UNPROBED`; `docs/hardware/wpu/rp2350-bsp-architecture.md`
at `a900db9a`: "Do not build a decoder against unprobed GPIOs"). This
spec therefore invents **no** GPIO numbers. Before any carrier spin:

1. Continuity-check each Pico 2 WH header pin against the carrier
   schematic/netlist with the board unpowered; record meter readings
   per net. Any net that cannot be proven is marked unsensed
   (inferred/oracle-only in the visibility sense of ROCK-177/180),
   never silently treated as physical.
2. Confirm slot-edge levels are 5 V-tolerant-through-translation:
   every //e bus line crossing to RP2350 GPIOs (3.3 V rail) must pass
   the carrier's level translation; direct connection of a 5 V bus
   signal to an RP2350 GPIO is a design error, not a configuration
   choice. Exact translator part/values: `NEEDS-PHYSICAL-CONTINUITY-CHECK`.
3. Confirm I/O$SEL / DEVSEL decoding for the target slot with a
   scope/logic analyzer on the bench //e before firmware asserts any
   bus driver (see §4).
4. Power: confirm the carrier regulator delivers the RP2350 +
   W5500 worst-case draw from the slot 5 V rail within the slot
   budget; measure, do not assume. Exact budget:
   `NEEDS-PHYSICAL-CONTINUITY-CHECK`.
5. The pin map lands in firmware only as a probed descriptor
   (`WPU_PINMAP_FLAG_UNPROBED` cleared) with the continuity record
   attached; descriptor validation (duplicate/out-of-range GPIO
   rejection, per `rp2350-bsp-architecture.md`) must pass host-side
   before flashing.

## 3. GPIO-safe startup invariants

Before Apple II bus timing lock, firmware must guarantee:

- All GPIOs high-impedance (no output enables, no pull-ups fighting
  //e lines) from reset until the pin map is validated and the bus
  clock relationship is locked. A boot that drives the bus before
  lock is a failed boot, not a degraded one.
- No //e-visible register (MMIO window) responds until the descriptor
  validation passes; an invalid descriptor leaves the target in
  silent high-Z (descriptor-validation failure path), never in a
  half-decoded state.
- The resident-firmware guard (`coGS_guard`) is checked before any
  update path is reachable; BOOTSEL/UF2 recovery is the only
  sanctioned recovery and is owner-initiated only.
- Watchdog/reset during a bus transaction returns GPIOs to
  high-impedance before any re-initialization writes.

## 4. Modular separation: W5500 networking vs WPU compute

- Networking (W5500 SPI Ethernet) and compute (WPU bridge execution)
  are separate modules behind the bridge's service boundary:
  networking owns link/socket state and NTP/DHCP-style bring-up;
  compute owns slot execution, the FIFO/queue, and reply framing.
  Neither module may call the other's internals; interaction is via
  the existing service-request/reply contract only.
- A networking fault (link down, no lease, NTP unreachable — cf. the
  Slot-3 W5100 budgets in the Phase-C runbook) must degrade only
  network-backed services; compute services that need no network
  keep working, and vice versa. The guest-visible reason strings
  (`offload_disabled`, `too_large`, `no_card`, `busy`,
  `card_error` family) stay the single fallback vocabulary.
- Each module evolves and is bench-released independently: a W5500
  driver change never requires reflashing compute, and a compute
  change never touches network state. Shared config is limited to
  the board descriptor.

## 5. Reversible standalone bench verification (spare Pico 2 WH)

All steps run on the spare socketed Pico 2 WH **off-carrier and
off-slot** until step 6; every step is reversible (unplug/reset to
BOOTSEL restores the prior state):

1. **Descriptor validation (host):** build the BSP host tests; the
   probed pin map passes duplicate/out-of-range validation.
2. **High-Z audit (bench, unpowered bus):** power the target alone
   on the bench supply; measure every header pin with a meter/DMM —
   no pin drives a level before firmware lock (§3). Record readings.
3. **BOOTSEL/UF2 smoke:** flash a known-good image via BOOTSEL,
   confirm the ping/caps/echo caps answer over USB-UART; reflash the
   previous image and confirm identical answers (reversibility).
4. **Loopback compute:** run the bridge loopback/echo tests with the
   bus side unconnected; confirm owner-gated reset refuses without
   the owner token.
5. **W5500 independence:** with Ethernet unplugged, compute caps
   still answer; with compute halted in reset, link state still
   reports correctly.
6. **Carrier installation (separate owner-gated step, not covered
   here):** only after 1–5 pass and the continuity record (§2) is
   complete. Slot insertion, first bus lock, and any guest-visible
   test (e.g. the test-a21841-style MAME/bench harness) each need
   their own authorization and lease.

## 6. Non-goals

- No change to the installed Slot-6 fw 1.51 card, its driver
  (`/lib/drv/cogs.drv`), or its NTP sync.
- No new guest-visible protocol: the open target speaks the existing
  WPU bridge contract so ROCK-175/176/178 and the CoGS host tests
  keep applying unchanged.
- No uncommented pin numbers anywhere in firmware or docs until the
  §2 continuity record exists.
