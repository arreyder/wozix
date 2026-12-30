# Wozix Architecture
<!--
SPDX-License-Identifier: CC-BY-4.0
-->

Wozix is a Unix-like, multitasking operating system for the Enhanced Apple //e (65C02, 1.023 MHz) built on the `maux` lineage. It uses the machine's 64 KiB main memory, auxiliary memory, Language Card, and RamWorks-style extended RAM as one managed system. This document describes the architecture as implemented in the public source tree at the documentation snapshot and marks experimental work clearly.

## 1. Design constraints and invariants

- **No MMU, no memory protection.** The 65C02 can address 64 KiB at a time and switch memory banks and soft switches, but it has no protected-user/supervisor mode or paging MMU. Wozix uses one 64 KiB auxiliary bank per process and keeps kernel state in main RAM, auxiliary bank 0, and dedicated banks; isolation is for correctness, not a security boundary. Any process can still flip soft switches.
- **Small, budgeted kernels.** The direct kernel is assembled with Merlin32 and linked with ca65/LLVM-MOS segments into the A2K1 container. Every byte has an address window; host gates assert free-byte floors and exact maps before images are built.
- **Capability selection, not card-specific apps.** Applications use interfaces such as WozGL, networking, and driver calls. The kernel or graphics layer selects a backend from discovered capability (CPU reference, A2Pico2 WPU, Open CoGS, FPGA) rather than baking a physical slot or card model into the app.
- **Physical hardware is the top evidence class.** Emulator and host-model passes are useful gates, but design decisions distinguish **PHYSICAL**, **EMU**, **SIM/HOST**, and **MODEL/SYNTH** evidence ([PERFORMANCE.md](PERFORMANCE.md)).

## 2. Memory map and RamWorks banking

### Direct-boot physical map

The Apple //e provides 64 KiB main RAM, 64 KiB auxiliary RAM, a Language Card (LC) bank window at `$D000-$FFFF` with bank 1/2 switching, and RamWorks-style paged auxiliary memory selected at `$C073`. Wozix probes installed RamWorks banks at boot rather than assuming a card.

The production direct-boot path (current A2K1 version 4 image) has these linked parts:

| Component | Size | Where / role |
|---|---:|---|
| `MAUXPLAY.SYSTEM` flat kernel | 33,765 B | Main RAM at `$2000` (flat segment); scheduler, syscalls, process, TTY, and core kernel |
| `MAUXPLAY_LSEG` | 2,048 B | Linked low segment at `$1300` (Language Card/soft-switch helpers) |
| `MAUXPLAY_LSEG2` | 1,024 B | Linked cold segment (non-blocking/serial cold paths) |
| `direct.res` | 768 B | Vectors/header residue |
| `direct.init` | 3,072 B | Run-once init, micro-driver loader, boot messages at `$A800` |
| `MAUXPLAY_KSEG` | 3,072 B | Kernel code segment at `$B400` |
| `copyin.page` | 512 B | Copy-in page at `$0A00` (copyin LC + bulk I/O page) |
| `b59.bin` | 43,816 B | Bank-59 VFS/zone cache image at `$0200` in its RamWorks bank |
| `bank1.bin` | 3,021 B | LC Bank-1 island at `$D000` (vectors/stubs and record/callers) |
| `kext.bin` | 6 B | Dedicated KEXT-bank leaf call gate at `$0200` (empty of cold modules in PR1) |

`maux.a2k` is **92,672 B** on disk: a 512 B A2K1 header, a 91,104 B payload of 10 segments, and 1,056 B of 512-byte alignment padding; entry point is `$A800`. A2K1 version 4 records segment kind, bank selector, load address, and payload. The direct boot also places `a2boot` (9,123 B: stage 1 437 B, stage 2 8,686 B) on the boot volume; `a2boot` is not part of `maux.a2k`.

### Bank allocation and boot probing

`a2boot` probes installed RamWorks banks and stages the A2K1 image into the right regions. The direct kernel reserves the top banks of the detected set (not fixed absolute numbers where possible):

- **Bank N-1:** Minix v2 VFS bank (the top bank), with zone cache and metadata.
- **Bank N-2:** kernel main segments parked across the top bank region as required.
- **Bank N-3:** RAM-backed `tmpfs`, when the card has enough banks.
- **Bank N-4 (`banks-4`):** dedicated KEXT bank on cards with at least 9 banks; the 6-byte leaf call gate lives at `$0200`, and Option C/DHGR work reserves `$8000-$BFFF` for relocated console stores.
- **Banks 1..N-2 (excluding reserved banks):** process pool, one 64 KiB bank per process. Alt-ZP and stack switching are bank-local.
- **Aux Bank 0:** kernel annex — process control blocks, pipes, virtual-console stores (legacy), history/alt-screen buffers, and other kernel-owned state.

Minimum memory for the direct image: **7 RamWorks banks (448 KiB)** to boot with VFS and kernel segments; **8 banks (512 KiB)** adds `tmpfs`; **9+ banks** adds the dedicated KEXT bank. Four banks (256 KiB) can boot but cannot schedule a shell; that low-memory path is routed toward the Wozix-128 swapping design. The 4 MiB (64-bank) RamWorks configuration is the physical reference target; RAMWorks bank counts from 8 to 128 have been probed in emulator/host matrices.

### DHGR Option C relocation (experimental / in progress)

The flat kernel at `$2000` occupies both hires pages (`$2000-$3FFF` and `$4000-$5FFF`) completely, and DHGR page 1 additionally needs Aux Bank 0 `$2000-$3FFF`, where the virtual-console stores historically live. The planned native-graphics substrate is **Option C profile 1**:

- Relocate the flat kernel from `$2000` to `$6000-$A21F` (subject to the verified headroom gate; profile 0 at `$2000` fails closed for DHGR).
- Move cold modules into the dedicated KEXT bank at `$0200` (linker window ends at `$7FFF`), leaving main `$2000-$5FFF` free.
- Reserve KEXT-bank `$8000-$BFFF` for `VCS_C0..C3` (four 4,096 B console stores); relocate them at boot before any console store is used, so no runtime migration window exists. Below 9 banks or without verified profile 1, DHGR is unavailable and fails closed.
- Use one `$C073` bank selector plus disciplined IRQ masking around `80STORE`/`PAGE2` brackets. Scanner reads Main + Aux Bank 0 while CPU auxiliary accesses follow `$C073`; leaked-switch sanitization must cover IRQ/BRK doors as well as syscall entry.

The first Option C step (dedicated KEXT bank + 4-byte headroom reclaim) landed on 29 December 2026; native HGR/DHGR presentation under live Wozix remains work in progress.

## 3. Direct boot and A2K1

`a2boot` is a two-stage bootloader:

1. **Stage 1** is a 437 B Apple II boot-sector image (installed into a 512 B block by the installer).
2. **Stage 2** is 8,686 B stored as `/boot/a2boot`; it loads A2K1 images from the Minix v2 volume on SmartPort storage.

A2K1 version 4 is a compact segmented kernel container: 512 B header, up to ten segments with load addresses/bank selectors, and 512-byte alignment. `a2boot` validates the image, probes/places banks, and transfers to the entry point. The direct boot path does not require ProDOS code on the volume or in memory.

## 4. Bank-59 native Minix v2 VFS

The filesystem on direct boot is a **Minix v2** implementation running in the top RamWorks bank (**Bank 59** on the 4 MiB card, or `N-1` in general), implemented in Wozix-new code (C compiled with LLVM-MOS/ca65 plus assembly entry). It is not a ProDOS filesystem engine and contains no ProDOS code.

Key mechanisms:

- **SmartPort block transport:** the VFS uses 512 B SmartPort callbacks through the boot-probed device list. Read/write units and device paths are exposed under `/dev`; raw block reads and writes go through the resident glue.
- **Compatibility glue:** the kernel's `$BF00` MLI entry is redirected to glue at `$1000` (`pdos.c`) that maps ProDOS-style MLI calls onto Minix operations. File descriptors are Minix inodes; `lseek` maps to `SET_MARK`; paths are Minix paths from `/`. The `pdos`/Minix layer is host-testable.
- **Cache and memory discipline:** a 512 B block cache with a 4 KiB LRU zone cache, no `malloc`, bounded buffers, explicit page/cache-slot ownership, and bank-local stack. Metadata and directory operations were tuned against real access patterns (cached-directory walk, negative-entry path cache, shared copy/zero helpers).
- **Storage policy:** direct filesystem has read/write support with explicit flush/sync points; write-back cache behavior matches ordinary filesystem semantics, with the inherent power-loss window for dirty blocks since the last sync. The optional `tmpfs` stores files in reserved banks for fast scratch; it is omitted below 8 banks.
- **Utilities:** DOS 3.3 catalog/extract helper `dos33cp` handles `.do`/`.dsk` images; ProDOS/FAT read-only copy tools are available separately; standard tools come from patched `maux` userland and native `sbase` ports.

The companion **a2boot + A2K1 + Bank-59 VFS** design is why the direct image is ProDOS-free even though the historical patched `play.po` build recipe used a ProDOS carrier: the direct builder imports only `/bin`, `/etc`, `/usr` and constructs a fresh Minix volume.

## 5. Drivers and micro-drivers

Micro-drivers are small binaries in `/lib/drv/*.drv`, loaded at boot into free card RAM from the filesystem. They run on the main 65C02 and expose device hooks to the kernel:

- `nsc.drv` — No-Slot Clock (Dallas RTC) support; optional boot-time clock.
- `w5100.drv` — W5100 Ethernet chip driver for Uthernet II; exposes hardware TCP/UDP sockets and control/config tools.
- `cogs.drv` — A2CoGS Slot-6 bus/FIFO driver for the RP2350/W5500 bridge; paired with `/bin/cogsctl` and higher-level services.

The kernel maintains a device descriptor/table model and socket descriptors (`ksock_*`) for chip sockets, with quota-aware socket control operations and cleanup on process reap. A serial gateway transport (`a2netgw` / `net.h` v3 frames over the Super Serial Card) remains the fallback for HTTP(S), loopback/named hosts, and allow-listed TCP when chip sockets are unavailable.

## 6. Networking

Networking is split by where the work is cheapest:

- **W5100 chip sockets (Uthernet II):** the kernel exposes socket file descriptors on W5100 hardware sockets. `httpd` uses a nonblocking loop for chip sockets plus serial-gateway fallback; clients can opt into chip sockets for raw IPv4 TCP clients/servers. MACRAW/buffer paths are bounded by the 16 KB W5100 card buffer.
- **A2CoGS Slot-6 offload:** the Apple II sees sixteen registers plus two FIFOs at the card's slot window, not W5500 registers directly. Frames are `[OPCODE][LEN_LO][LEN_HI][PAYLOAD]` with bounded payload sizes; stock firmware 1.51 processes TLS, HTTP/JSON, SHA-256, time, and socket work on the RP2350/W5500 side. The physical FIFO ceiling is roughly 12-15 KiB/s on the 1 MHz bus, so the architecture emphasizes compact results and local processing. Open CoGS firmware is an experimental clean-room alternative; keep stock-card recovery paths intact.
- **Serial gateway (`net.h`, v3 frames):** a framed serial protocol over the Super Serial Card provides TCP, HTTP(S), DNS, and TLS through a host gateway. It uses escaping for frame/flow-control bytes, per-process connection IDs, sequence/epoch validation, bounded credits, timeouts, and retry limits. The gateway listens on loopback by default and requires destination allow rules; it has no authentication and is intended for a local, dedicated serial link.
- **A2PXE / network boot:** optional network boot infrastructure over Uthernet II exists for loading test/loader payloads; it is experimental tooling, not part of the base boot requirement.

TLS and heavy protocol processing are intentionally offloaded to a coprocessor or gateway; native TCP/IP on the 6502 exists in test/firmware paths and the kernel socket path, but not as a promise of internet-facing security.

## 7. WozGL, WozGPU, and unified graphics backends

### WozGL facade

WozGL is an **experimental fixed-point drawing facade, not an OpenGL implementation**. It exposes compact geometry requests (mesh handles, transforms, lines/triangles, framebuffer targets) and can run geometry on the 65C02 reference or on a WPU/FPGA coprocessor. Fixed-point transforms use a 256-entry sine LUT and stage-wise `>>7` operations with a depth clamp (`>= 40`), and project to a 280x192 viewport using the same 0.9/1.5 scale factors as the legacy path. Four meshes (including a 32-vertex torus wireframe) have host oracle tests.

### Native HGR / DHGR and lower-resolution backends

- **HGR:** 280x192 monochrome/color hires, with Apple II interleaving (`row offset` formula) and byte palette/bit rules; native HGR presentation, an HGR test pattern, and a CPU-reference WozGL wireframe landed on 29 December 2026.
- **DLo-Res / Mixed-Mode Lo-Res:** 80x48 nibble-packed 16-color backends; 16-color mixed-mode Lo-Res and Double Lo-Res landed for `wozcube`.
- **DHGR (in progress):** 560x192 monochrome / 140x192 16-color single-page page 1 requires Main `$2000-$3FFF` + Aux Bank 0 `$2000-$3FFF`; Option C profile 1 and VCS re-homing are the prerequisites. Dual-page DHGR is not in the current phase. Native HGR/DHGR under live Wozix remains work in progress, and emulator transfer timings are not physical frame rates.

### WozGPU portable core

The RP2350/portable graphics core is board-agnostic C99 with zero heap and a caller-owned static arena:

- Owner-scoped, generation-tagged 32-bit resource handles for meshes, 8-bit textures, and framebuffers; stale/wrong-owner handles rejected; `owner_exit` invalidates all owner handles.
- Static pool defaults (compile-time overridable): 16 slots, 64 mesh vertices, 128 mesh edges, 128 triangles, 1,024 texels per slot; packed 4-bpp 280x192 framebuffers (`WPU_GFX_FB_BYTES = 26,880` each, low nibble even pixel / high nibble odd pixel) and a full 16-bit Z-buffer.
- Fixed-point transform and projection, guard-band rejection, Bresenham wireframe, scanline flat-shaded solid rendering with backface culling and optional 4x4 Bayer dithering, and a synthetic corridor/maze scene foundation.
- Native encoders for HGR 280x192 interleave and DLo-Res 80x48; HGR dirty-span wire records (`row u16le, byte_off u8, len u8, payload...`, <=255 B per span, configurable `merge_gap` default 4). Per-destination-page HGR shadows (page 1 `$2000`, page 2 `$4000`, 2 x 8,192 B) diff against the frame from **N-2 presentations ago**, not the immediately previous frame, to avoid trails after dropped frames; explicit invalidation forces a full 8,192 B resync.

**HAL and SRAM budget:** one core binds to one HAL capability table with async submit/poll/cancel and explicit IRQ capability (never assumed polarity). Reference transports are A2Pico2 Slot-1 (register mailbox + burst FIFO) and Open CoGS Slot-6 (shared A/D-bus PIO); a network framebuffer transport is parked behind local CRT-first work. The measured core arena is 219,728 B; with the live Slot-1 A2Pico2 `copy_to_ram` image and stacks, a linked-image audit measured **56,016 B** of SRAM headroom (15,056 B above the 40,960 B floor), correcting an earlier 81.8 KB estimate. A second 20,480 B wire buffer would leave 35,536 B, below the floor.

### A2FPGA gateware track

The A2FPGA Multicard (Gowin FPGA, with an A2N20v2 target) provides a physical virtual-Mockingboard timer and HDMI capture in the reference machine. Gateware prototypes include passive bus-trace capture/replay, a streaming reducer with configurable 1/2/4 lanes, an in-flight crash-ring/flight recorder, and framebuffer/bulk-I/O specs. These are optional acceleration/research tracks; bitstream redistribution terms are unresolved, so no `.fs` is published. A2Mega FPGA baselines exist only as resource measurements; WPU integration is not present in those baselines.

## 8. Build and verification structure

- **Host gates:** deterministic Python/Go/shell checks (`scripts/check-*`, `scripts/test-host-scripts.sh`) verify memory maps, linker windows, ABI contracts, patch application, and image recipes.
- **Cycle emulators:** `a2emu65` and `sim65`/`mos-sim` model the W65C02, Apple MMU, and selected devices for exact local checks; they do not model every soft switch or the video scanner, which are labelled separately as trusted/tested where applicable.
- **Emulator:** MAME 0.285 Apple IIe/RamWorks/Mockingboard configurations provide system-level tests; emulator results are **EMU** evidence.
- **Physical hardware:** the Enhanced //e reference machine verifies boot, serial/network baselines, WPU hashing offload, and low-resolution graphics. Physical `.hdv` direct-boot images are the intended distribution path once release publication is authorized.

See [BUILDING.md](BUILDING.md), [HARDWARE.md](HARDWARE.md), [PERFORMANCE.md](PERFORMANCE.md), and [ROADMAP.md](ROADMAP.md).
