# Physical maux: hardware matrix and minimum deployment path (2026-12-01)

Evidence classes follow [maux-architecture.md](../research/maux-architecture.md):
- **[M]** measured here (emulator or sim65);
- **[P]** physical measurement from earlier work;
- **[S]** read from source;
- **[D]** a maux document's claim;
- **[V]** vendor or project documentation, not tested here;
- **[?]** unverified assumption to check on hardware.

## 1. Requirements maux imposes

| Requirement | Why | Evidence |
|---|---|---|
| **65C02** | about 820 65C02-only instructions in the kernel (549 `STZ`, 247 `BRA`, `PHX`/`PLX`/`TSB`, `(zp)` mode) and about 4,400 in utilities. A port to NMOS would be a rewrite | [M] source count |
| Enhanced IIe ROM | maux's stated target; no specific ROM dependency was found in this study | [D], [?] |
| RAMWorks-family aux card with **≥ 3 distinct banks** | bank 0 = annex, bank 1 = shell; the free list needs more; 128 KiB gives zero process banks | [S] `PRC_BANKPROBE` |
| Practical RAM | 256 KiB (4 banks) boots but cannot schedule a shell; **448 KiB (7 banks) is the operational floor** (8 banks / 512 KiB with the tmpfs); 1 MiB+ for normal use; 4 MiB = 47 processes plus a 16-bank pool (A2-1122) | [S][D] |
| Timer | Mockingboard 6522 **in slot 4**, or AppleMouse in slot 4 or 5; otherwise cooperative scheduling only | [S] `timer.s` (`MB_SLOT 4`) |
| Boot and storage | ProDOS boot of `MAUX.SYSTEM` from a block device holding the play image (4 MiB, 8,192 blocks) or the release image (32 MiB); 140 KiB floppies are not supported | [D] SUPPORT.md |
| Serial (optional) | SSC found by its **slot ROM signature**; interrupt receive (0005) needs the SSC IRQ switch ON | [S] `ser.s`, `procnet.s` |
| Display | built-in 80-column, or 40-column | [D]; physical unverified |

## 2. Hardware compatibility matrix

| Hardware | Status | What it unblocks | Risks and checks |
|---|---|---|---|
| Rev A IIe, NMOS 6502, 128 KiB (current) | physically qualified for A2MON, native IPv4/TCP, 115200 SSC [P] | nothing for maux (no 65C02, no banks) | keep as the NMOS reference |
| 65C02 + enhanced ROMs (ROMXe path) | not installed | **the CPU blocker** | A2MON's cycle-counted 115200 engine was qualified on NMOS: 65C02 timing differs for some instructions, so requalify [?]; ROMXe boot-slot behaviour unverified (target-config.md) |
| Rev B motherboard | not installed | DHGR (not needed by maux text consoles) | Rev A is enough for maux if RAMWorks IIII works in it [?] |
| RAMWorks IIII 4 MiB | not installed | **the memory blocker**: 47 processes + 16-bank pool | bank count and aliasing unverified (`bankprobe.po`, `ramtest.po` ready); MAME's rw3 models 128 banks, not this card [D] |
| A2FPGA Multicard (slot 7) | not installed | preemptive scheduling via its Mockingboard at slot 4; HDMI capture for observability | virtual slot-4 decoding from slot 7 is source-derived and unverified; it doesn't pass the INT/DMA daisy chains [V] |
| A2Pico + A2retroNET (slot 5) | not installed | **the storage blocker**: SmartPort volume large enough for the play image | autostart reaches Disk II (slot 6) first, so boot with `PR#5` [V]; 65,535-block volume acceptance untested [D] |
| A2Pico + softSP + Disk II controller + FujiNet | not installed | FujiNet storage and N: network device | softSP needs the Disk II controller in slot 6 [V]; network device needs a maux SmartPort driver (none exists) [S] |
| SSC (moved to slot 2) | qualified in slot 3 at 9600/19200/115200 under A2MON [P] | maux `/dev/ttya0`, gateway networking | **in slot 3 maux cannot see it**: the IIe maps its internal 80-column ROM at `$C3xx`, where maux reads the signature [S]. IRQ switch is a DIP change (owner approval). One-byte receive register: see §4 |
| Uthernet (variant to confirm) | not installed | buffered Ethernet: CS8900A (frame buffer, raw frames) or W5100 (16 KB, TCP offload or MACRAW) [V] | **identify the chip before any driver work.** MAME's `uthernet` is the CS8900A, so it only covers the original |
| A2Pico2 WE | not purchased | one card with SD, Ethernet and radio [V]; a natural VirtIO-65 V2 host | which firmware drives all three at once is unverified; A2Pico has `/IRQ` but no DMA [V] |
| A2Pico SSC firmware | exists upstream [V] | a second serial port; a candidate for a buffered serial channel | whether it buffers beyond one byte: unverified |

## 3. Slot allocation (revised 2026-12-01, integration)

**Physical connectors and logical slots are different things.**
- **Connector:** what a card plugs into.
- **Logical slot:** the address ranges software sees: `$C0n0–$C0nF`
  registers, the `$Cn00` ROM page, the shared `$C800` window and the
  slot's `/IRQ` use.
- **The two can differ:**
  - an FPGA card can answer another slot's addresses (A2FPGA's
    Mockingboard at slot 4 from connector 7);
  - the IIe's internal 80-column firmware takes slot 3's **ROM**
    space (`$C3xx`, and `$C800` while selected) away from a card in
    connector 3.

| Logical slot | Connector | Card / function | What maux uses | Verified? |
|---|---|---|---|---|
| 1 | 1 | A2Pico softSP (FujiNet SmartPort through the Disk II controller) | ProDOS block units | no [V] |
| 2 | 2 | **SSC** (moved from 3) | `/dev/ttya0` and gateway; maux finds it by the ROM signature at `$C2xx` | slot 3 works under A2MON [P]; slot 2 untested |
| 3 | 3 | internal 80-column firmware (ROM space); connector 3 free for a **register-only** card | console | see test V3 |
| 4 | — (empty) | A2FPGA virtual Mockingboard, answered from connector 7 | timer 1 tick (`MB_SLOT 4` in `timer.s`) | see test V4 |
| 5 | 5 | A2Pico A2retroNET | boot and storage (`PR#5`) | no [V] |
| 6 | 6 | Disk II controller (needed by softSP) | — | — |
| 7 | 7 | A2FPGA (HDMI, Mockingboard emulation) | — | no [V] |

**Facts that constrain this** (documented, not yet tested on this
machine):
- **ProDOS hides slot-3 card ROM.** ProDOS 8 switches in the IIe's
  internal 80-column firmware unless a slot-3 card carries all five
  80-column identification bytes
  ([ProDOS 8 TN #15](https://prodos8.com/docs/technote/15/)). maux boots
  through ProDOS, so the SSC's slot-3 ROM is hidden and maux's
  signature scan can't find it. **This is why the SSC moves to slot 2.**
- **The switches cover the ROM page only.** The IIe's `SLOTC3ROM`
  switches select the `$C300` ROM page between internal firmware and
  the card ([Apple IIGS TN GS/OS #2](https://apple2.gs/technotes/tn-gsos-002)).
  Slot 3's hardware range is `$C0B0–$C0BF`
  ([Apple IIe TN #10](https://discmaster.textfiles.com/view/32707/Dev.CD%20Nov%2094.toast/Apple%20II/Essentials/Essentials.sea/Technical.Notes/AIIe/TN.AIIE.010)).
  Whether a card's `$C0Bx` registers stay usable while the internal
  firmware owns `$C3xx` isn't stated in the sources found. The
  register-only plan rests on it, so it's test V3, not an assumption.

**Hardware verification tests** (need the lease; each is quick and
non-destructive):

| Test | Procedure | Pass |
|---|---|---|
| V3 slot-3 registers under internal firmware | boot ProDOS with the SSC still in connector 3 (internal `$C3` firmware active, confirm by reading `$C300`), then through A2MON read the 6551 status at `$C0B9` and write/read the command register `$C0BA` | status reads a stable non-floating value; command write reads back |
| V4 virtual slot-4 timer | connector 4 empty, A2FPGA in 7; boot maux; KSTAT `timer_mode` = 2 (VIA); 300 ticks against a host stopwatch; then remove the A2FPGA and confirm `$C404` floats | 59.9 ± 0.5 Hz; nothing else answers at `$C4xx` |
| V2 SSC in slot 2 | move the SSC to connector 2 (a hardware move: owner approval); boot maux; `/dev/ttya0` opens; 0005 gateway with one credit | maux detects the card; byte-exact `nget` |
| VI `/IRQ` sharing | with the SSC interrupt switch on (owner approval) and the virtual Mockingboard ticking, run the 0005 receive test | tick rate unchanged; SSC IRQ counters advance; zero overruns at one credit |

**Space for networking.** The plan still has no free connector. If V3
passes, connector 3 can take a register-only card such as an
Uthernet; maux then needs a driver that doesn't expect slot ROM. If
V3 fails, consolidating storage frees connectors 1 and 6: A2retroNET
alone covers maux's boot and storage, and FujiNet's network functions
can come through another path. Decide after V3 and after the Uthernet
variant is identified.

## 4. Physical risks that emulation hides

1. **Serial receive loses data under maux.**
   - Stock maux polls the 6551 at 60 Hz, so at most ~60 received
     bytes per second survive [E].
   - With 0005's interrupts, service is late by more than one 9600
     character for 9.2% of arrivals under a light workload [M].
   - The one-credit gateway protocol avoids loss, but on a physical
     FT232R each byte waits for a USB round trip (16 ms default, 2.2
     ms at 1 ms latency [P]).
   - **Remote logins and native TCP over the SSC under maux need a
     buffered device.**
2. **The 6551's sticky error flags** ([findings](../research/sy6551-physical-findings.md)).
   Patch 0005's ISR reads data only on RDRF and so handles them
   correctly [S]. The stock polled driver should be checked against
   the same rule before physical use.
3. **Timer slot:** the Mockingboard must answer at slot 4. With the
   A2FPGA that relies on its decoding of slot 4's space from slot 7.
4. **Large volumes:** physical acceptance of a 65,535-block volume by
   A2retroNET is untested [D]. The 4 MiB play image avoids the
   question.

## 5. Minimum viable deployment path

Shortest path to native maux on the owner's machine, with no temporary
infrastructure that incoming hardware makes unnecessary.

| Stage | Needs | Do | Pass criterion |
|---|---|---|---|
| 0 (now) | nothing new | build the maux play image and an SD image for A2retroNET; add a MAME profile matching stage 1 (65C02, RAMWorks, SmartPort, no SSC); keep NMOS work on A2MON | image boots in that profile |
| 1 | 65C02 + enhanced ROMs, RAMWorks IIII | `bankprobe.po` and `ramtest.po` (both exist); requalify A2MON standalone images on the 65C02 | bank count and aliasing recorded; RAM clean; A2MON qualified on 65C02 |
| 2 | + A2Pico A2retroNET (slot 5) | boot the maux play image with `PR#5`; cooperative scheduling is acceptable here | `uname -a`, `ls /bin \| wc -l`, `ps` on the CRT; first physical row for maux's SUPPORT.md |
| 3 | + A2FPGA (slot 7, slot 4 empty) | boot again; the timer probe must report the Mockingboard | 59.9 Hz tick (measure with `SYS_KSTAT` ticks against wall time); background jobs preempt |
| 4 | SSC moved to slot 2; IRQ switch ON (owner approval) | 0005 gateway at 9600, one credit; `nget`, `anc`; record overruns | byte-exact transfers; overrun counters; the physical throughput number |
| 5 | Uthernet (variant identified) or a buffered A2Pico serial/VirtIO-65 device | buffered network path for Agent 1's native TCP under maux | remote login session and a pipeline observed from a second session |

A diskless maux is **not recommended**. maux's filesystem is the
ProDOS MLI on a block device. Without one, it would need a serial
block device (VirtIO-65 V1 block over the SSC) plus a ProDOS driver
for it: real work that A2retroNET makes unnecessary. A2MON remains
the diskless tool.

**Decide now:**
- the 65C02 path (ROMXe plus a 65C02, or an enhancement kit) is the
  first purchase dependency;
- the SSC moves to slot 2 when maux runs;
- slot 4 stays empty.

**Can wait for hardware:**
- Rev A versus Rev B for daily use;
- Uthernet driver design (chip unknown);
- the VirtIO-65 V2 card;
- the 32 MiB release volume.

## 6. Physical acceptance ladder (integration, 2026-12-01)

The ten acceptance steps for native maux on the physical IIe. Each step
requires the previous ones and an exclusive hardware lease. **Not
required for any step:** VirtIO-65, A2Pico accelerators, the logic
analyzer, high-speed SSC.

| Step | Proves | Cards needed (beyond a working IIe, 80-column card, Disk II) | Test |
|---|---|---|---|
| 1 | known-good inventory and recovery | none new | photograph slots and switches; boot the **recovery image** (stock ProDOS 2.4.3 + A2MON standalone, on a separate SD card and a floppy) and record checksums |
| 2 | memory bank discovery and validation | **65C02 + enhanced ROMs**, **RAMWorks IIII** | `bankprobe.po`, `ramtest.po`: bank count, aliasing, a clean pass |
| 3 | reliable maux boot | + **A2retroNET** (slot 5) | 10 cold boots of the play image; `uname -a`; no hangs |
| 4 | native shell | same | `msh`, `ls /bin \| wc -l`, `ps` on the CRT |
| 5 | file read/write integrity | same | `filestress 5 4` and three concurrent `filestress 4 2` (the `integ-files` case); `cmp` against host copies |
| 6 | process creation, exec, exit | same | `ipcbench` fork/spawn; 100× `sh -c true` loop; `ps` shows no leaks |
| 7 | pipes and timers | + **A2FPGA** Mockingboard tick (slot 4 empty) for preemption | `polltest`, `pollstress`, `ipcbench pingpong`; 59.9 Hz tick against wall time. Without a tick source: cooperative mode only, so pass the pipe half and defer the timer half |
| 8 | native networking | + **SSC** (slot 2, IRQ on) for 9600 gateway; **or** Uthernet II for native TCP | `nget`, `anc`, `netprobe`; byte-exact; overrun counters |
| 9 | interactive editing | same as 7 | `vi` and `evi` sessions from `maux-dev-e2e` steps 2 and 7 |
| 10 | remote compile and native run | same as 8, plus a2cc host on an **isolated network** | `maux-dev-e2e` steps 3–9 |

**Minimum hardware for a native maux system (steps 1–7):** 65C02 +
enhanced ROMs, RAMWorks IIII and A2retroNET. Add the A2FPGA for
preemptive scheduling. Steps 8–10 add networking.

**Recovery:**
- keep the recovery image unchanged and versioned with checksums in
  `docs/hardware/`;
- every step's image is a separate SD card file;
- if a stage fails, return to the recovery image before any change.

**Current blockers:** the 65C02, the RAMWorks IIII and the enhanced
motherboard configuration haven't been commissioned. Steps 2–10 can't
start until they are.

**Instrumented runs (optional):** a `TRACE_MARKS` build
([agent1-virtio65-and-markers.md](../integration/agent1-virtio65-and-markers.md))
measures fork masking, IRQ latency and wakeup-to-run on steps 6–7. It
needs the known-signal and trigger-placement qualification that Agent 1
still has pending. Production images never contain markers.
