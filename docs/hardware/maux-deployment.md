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
| Practical RAM | 256 KiB runs a few processes (`CONFIG_INIT_IN_BANK0` exists for 4-bank cards); 1 MiB+ for normal use; 4 MiB = 47 processes plus a 16-bank pool | [S][D] |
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

## 3. Slot allocation

**The owner's plan** (`machines/owner-iie.json`) fills every slot:

| Slot | Card |
|---|---|
| 1 | softSP |
| 2 | SSC |
| 3 | internal 80-column |
| 4 | empty, used by the A2FPGA's virtual Mockingboard |
| 5 | A2retroNET |
| 6 | Disk II |
| 7 | A2FPGA |

**The Uthernet and any VirtIO-65 card have no slot.** Options:

1. **Slot 3 for a ROM-less card.** On the IIe the internal 80-column
   firmware takes slot 3's ROM space (`$C3xx`, and `$C800` while
   selected) but not its I/O registers (`$C0B0–$C0BF`) [V, standard
   IIe behaviour; verify on the board]. A card that needs only
   registers, such as the Uthernet or Uthernet II, can live there.
   maux would need a driver that doesn't expect slot ROM.
2. **Consolidate storage:** A2retroNET covers maux's boot and storage
   needs. softSP + Disk II (slots 1 and 6) exist for FujiNet. If the
   FujiNet's network services are reached another way, two slots free
   up.
3. **A2Pico2 WE** could later absorb storage and Ethernet on one card,
   behind VirtIO-65's several-devices-per-slot design.

**Decide now:** keep slot 4 empty (maux needs the Mockingboard there)
and the SSC in slot 2. **Defer:** the Uthernet and VirtIO-65 slots
until the Uthernet variant is known and A2retroNET is proven.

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
