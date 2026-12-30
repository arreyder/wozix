# Hardware and Compatibility
<!--
SPDX-License-Identifier: CC-BY-4.0
-->

Wozix targets an **Enhanced Apple //e** (65C02 at 1.023 MHz). The reference configuration in the public retrospective is the development machine, not a minimum or a warranty of compatibility. This document separates **verified on physical hardware**, **emulated**, **experimental**, and **planned/research** so readers do not mistake a host model or an emulator pass for a physical capability.

## 1. Reference machine (as published in the December retrospective)

- Enhanced Apple //e, 65C02, 1.023 MHz
- 4 MiB RamWorks (64 banks)
- A2Pico2 SmartPort for direct boot / Minix storage
- Super Serial Card for serial console/gateway
- Uthernet II (W5100) for Ethernet chip sockets
- A2FPGA Multicard: virtual Mockingboard-compatible timer and HDMI capture
- A second A2Pico2 with experimental WPU firmware for compute/graphics offload

The project goal is application independence from a particular card: discover capability and select a backend rather than hard-coding one slot or vendor.

## 2. Compatibility matrix

| Hardware / capability | Role | Status and evidence | Notes / requirements |
|---|---|---|---|
| **Enhanced Apple //e, 65C02, 1.023 MHz** | Target CPU/bus baseline | **PHYSICAL: verified baseline**; **EMU: MAME 0.285 apple2ee** | 128 KiB unexpanded is not enough for full direct Wozix. Requires RamWorks + SmartPort + timer for the direct workstation image. No MMU; no memory protection. |
| **Stock Apple //e (NMOS) serial / A2MON** | Early serial, dashboard, native TCP/HTTP checkpoints | **PHYSICAL: verified** for specific serial/A2MON firmware baselines | Separate firmware/OS lineage from Wozix direct boot. 9600 8N1 baseline; 115200 SSC transport qualified in dedicated physical tests with flow control; not a guarantee for every SSC/cable. |
| **RamWorks III/IIII-class cards — 1 MiB tier** | Extended RAM for process banks/VFS | **EMU/host matrix**: bank counts from 8 to 128 probed; upstream minimum 1 MiB | Direct Wozix needs at least **7 banks (448 KiB)** to boot with VFS, **8 banks (512 KiB)** for `tmpfs`, and **9+ banks** for the dedicated KEXT bank. 4 banks (256 KiB) boot but cannot schedule a shell; routed toward Wozix-128 swapping design. |
| **RamWorks 4 MiB (64 banks)** | Physical reference memory | **PHYSICAL: verified** one-boot 4 MB/64-bank qualification; MAME `rw3` reports 128 banks | Reference configuration uses 4 MiB. Bank allocation is probed (`N-1`, `N-2`, `N-3`, `banks-4`, process pool), not hard-coded to 64. |
| **RamWorks 8 MiB / 128-bank class** | Larger process/storage pool | **EMU/host: 128-bank probe**; physical 4 MiB is the qualified reference | Do not assume every >4 MiB card behaves identically; run the bank probe and report results. |
| **Super Serial Card (SSC)** | Console, serial gateway, firmware dashboard | **PHYSICAL: verified** 9600 8N1 baseline; 115200 dedicated transport test qualified | maux scans for the SSC signature; standard maux practice uses slot 2 (slot 3 is invisible to one upstream signature scan). The serial gateway has no authentication and must stay local/dedicated. One protocol owner on the card at a time. |
| **Uthernet II (W5100 Ethernet)** | Hardware TCP/UDP/IP sockets, HTTP, network tools | **PHYSICAL: verified** reference baseline (Slot 3); **EMU** device model for tests | Driver `/lib/drv/w5100.drv` + config tool; kernel chip socket descriptors. Not TLS-capable on its own; no internet-facing security guarantee. W5100 socket behavior differs in some emulator models; verify hardware. |
| **A2Pico2 SmartPort storage** | Direct boot, Minix v2 volume, program loading | **PHYSICAL: verified** reference baseline (Slot 5 in reference machine) | A2Pico2 SmartPort with direct `a2boot`/A2K1 boot and 512 B block VFS; SmartPort timing is not identical to MAME's slot-7 `a2sd` model. Keep a recovery card/image. |
| **A2Pico2 Slot-1 WPU / GFX coprocessor** | Portable RP2350 graphics and compute offload | **PHYSICAL: verified** read-only Slot-1 firmware baseline (`412f79da` class) for hashing offload and safety; **EXPERIMENTAL** for graphics/fast mailbox paths | RP2350 firmware is experimental; `make pico-slot1` requires Pico SDK 2.x and no `.uf2` is shipped. WozGPU core SRAM fit is linked-image audited; physical native HGR/DHGR under live Wozix is still in progress. Follow pre-flash/Slot-1 safety docs; do not overwrite stock cards without recovery plan. |
| **A2CoGS Slot-6 (stock firmware 1.51)** | RP2350 + W5500 coprocessor: TLS/HTTP/JSON/hash/time, W5500 sockets | **PHYSICAL: verified** stock-card baseline (factory firmware 1.51, `/lib/drv/cogs.drv`) | Apple II sees 16 registers + FIFOs, not W5500 registers; stock firmware supports outbound TCP sockets 0-3, no UDP/listen on that path. Physical bus FIFO ceiling roughly 12-15 KiB/s; process locally and exchange compact results. Keep stock firmware immutable unless a recovery plan exists. |
| **Open CoGS firmware (clean-room replacement)** | Open RP2350/W5500 firmware for CoGS-style hardware | **EXPERIMENTAL / host-tested**; RP2350 build requires Pico SDK; physical qualification not established | Do not treat Open CoGS as identical wiring/electricals to A2Pico2 or as a drop-in stock-card replacement. Test on isolated hardware; do not overwrite stock A2CoGS firmware without recovery. |
| **A2FPGA Multicard (A2N20v2 / Gowin)** | Virtual Mockingboard timer, HDMI capture, optional acceleration/gateware research | **PHYSICAL: verified** reference baseline for virtual Mockingboard 6522 timer + HDMI capture; **EXPERIMENTAL/RESEARCH** for passive bus-trace, reducer, flight recorder, framebuffer and bulk-I/O gateware | No `.fs` bitstream is published; Gowin EDA/bitstream redistribution terms are unresolved and a2fpga_core is layered MIT + GPL-3.0/GPL-2.0-or-later. Physical slot placement in documentation has historical conflicts; reconcile slot ownership and disable virtual decoders that conflict with installed cards. WozGL Slot-4 FPGA backend is research/prototype, not yet a qualified public path. |
| **A2Mega (GW5AT-60/138 FPGA boards)** | Larger FPGA experiments / resource baselines | **RESEARCH only**: resources/PSRAM/framebuffer baselines; no WPU integrated in baselines | No A2Mega+WPU production path or bitstream is published. Do not list as compatible hardware without a qualified build and board test. |
| **A2Heaven RamFactor 8M (Slot 7)** | High-capacity storage/RAM card prototype | **RESEARCH/EMULATED MODEL only** for a 512 B block driver prototype and cache-policy evaluation | Not integrated into the shipping direct-boot image; no physical RamFactor qualification recorded. Do not assume it is a supported Wozix volume or cache device yet. |
| **Mockingboard 6522 / AppleMouse timer** | Preemptive scheduling tick | **PHYSICAL: verified** via A2FPGA virtual Mockingboard in the reference machine; standard card/AppleMouse tiers exist in maux | Direct boot requires a timer (Mockingboard 6522 or AppleMouse) or the keyboard scheduler cannot run; direct boot messages state which was found. Without a timer, scheduling is cooperative only. |
| **No-Slot Clock (Dallas RTC)** | Optional real-time clock | **PHYSICAL: supported** via boot-time `nsc.drv` micro-driver in the source tree | Optional; time can be set manually/network side. Do not depend on it for security timestamps. |
| **FujiNet / TNFS** | Network storage/publishing prototype | **EMULATED/TESTED HOST**: TNFS publish server and deployment tooling tested against a fake FujiNet API and loopback TNFS | Not a qualified physical Wozix boot storage path. TNFS has no authentication/encryption; keep on a trusted segment, never port-forward. |
| **A2PXE network boot** | UDP boot loader over Uthernet II | **EMULATED/EXPERIMENTAL** tooling for loaders and test payloads | Not required for normal direct boot. Network boot is a lab/tooling convenience; verify slot/ROM/card requirements before relying on it. |
| **Apple ROMs / Proprietary cards** | Required only for emulator and some firmware tests | **USER-SUPPLIED ONLY** | Apple //e ROMs, Video ROMs, keyboard/controller ROMs, ProDOS 8 images, and A2osX images are not distributed. No ROM bytes are in the public tree. |

## 3. Minimum configuration guidance

For a direct-boot Wozix workstation image:

- Enhanced Apple //e with 65C02, or a quality 65C02 accelerator/FPGA implementation known to preserve Apple IIe soft-switch behavior
- SmartPort storage (A2Pico2 or compatible)
- RamWorks-compatible extended memory: **1 MiB absolute minimum for upstream maux-style operation**, **448 KiB (7 banks) minimum for direct Wozix boot**, **512 KiB for tmpfs**, **576 KiB (9 banks) for the extra KEXT bank**; 4 MiB is the physical reference
- Mockingboard 6522 or AppleMouse timer in a supported slot (A2FPGA virtual Mockingboard also verified)
- Super Serial Card for serial console/gateway, and/or Uthernet II for W5100 chip sockets
- For graphics offload: A2Pico2 with WPU/GFX firmware or an Open CoGS/FPGA path, all experimental beyond the low-resolution physical demo

Hardware not listed as **PHYSICAL: verified** should be treated as experimental until it has a recorded physical test matching the claimed path.

## 4. Slot and coexistence cautions

- Apple II slots decode by physical slot number even when an FPGA provides virtual functions. Keep one owner per slot window and do not enable a virtual decoder that conflicts with an installed card (SSC, Uthernet II, SmartPort, A2CoGS, A2FPGA). The A2FPGA register window is slot-local (`$C080 + slot*16`), and historical docs disagree on A2FPGA physical vs virtual slot placement; verify the installed card and connectors before changing firmware.
- A2FPGA physical reference baseline uses a virtual Mockingboard timer function; virtual decoder conflicts with real cards must be disabled.
- A2Pico2 Slot-1 WPU work uses a reversible firmware overlay in experimental work; keep the stock/recovery image and follow the pre-flash qualification packet. Never flash a card that has not been identified and backed up.
- A2CoGS stock firmware 1.51 is a baseline card. Open CoGS experiments must not alter stock card state without a recovery procedure.
- Serial gateway, `tip`, login shells, and A2MON management framing each assume exclusive ownership of the SSC. Do not run two protocol owners on the same UART.
- The 1 MHz bus is slow. Card-side processing and compact FIFO/result exchange beat bulk byte streaming for coprocessors; physical bus measurements are the reference ([PERFORMANCE.md](PERFORMANCE.md)).

## 5. Evidence labels used in this document

- **PHYSICAL: verified** — exercised on the physical Enhanced //e reference hardware with a recorded baseline; version/card/firmware caveats apply.
- **EMU** — exercised in MAME 0.285 or another emulator model; not a substitute for physical silicon.
- **EXPERIMENTAL / RESEARCH** — source, host tests, or prototype measurements exist, but no physical qualification of that exact path is claimed.
- **USER-SUPPLIED ONLY** — protected third-party ROM/disk material that Wozix does not distribute.
