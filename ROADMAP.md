# Roadmap
<!--
SPDX-License-Identifier: CC-BY-4.0
-->

Wozix is an experimental development preview for the Enhanced Apple //e. This roadmap describes technical direction, not release dates or committed features. Priorities are local CRT-first graphics, practical OS speed and correctness, and optional acceleration tracks that do not compromise the machine's ability to run without them.

## Principles

1. **Local CRT first.** A native, responsive Wozix desktop/graphics experience on the original Apple II display comes before remote or network framebuffers. A second user should be able to keep working in text while a WozGL scene runs.
2. **Capability-selected hardware.** Applications target interfaces, not a specific card or slot. A feature can fall back to CPU or serial paths when acceleration is absent; accelerated paths must fail closed or degrade gracefully.
3. **Measure before claiming.** Every performance statement carries an explicit evidence label: PHYSICAL, EMU, SIM/HOST, or MODEL/SYNTH. A model ceiling is not a physical frame rate.
4. **No silent memory-protection claims.** The 65C02 has no MMU; Wozix isolation is for correctness. Security posture stays honest and local-network-first.
5. **Keep the source build independent.** Public builds use pinned upstream sources and public toolchains, with no private hosting/CI dependency. No Apple ROMs or ProDOS images are redistributed.
6. **No production release promise.** Interfaces, formats, and hardware support can change without notice until the owner explicitly announces otherwise. See [DEVELOPMENT.md](DEVELOPMENT.md) for the current non-solicitation status.

## Active focus: local CRT-first native HGR/DHGR + A2Pico2 WozGL

- **Banked kernel substrate (Option C profile 1).** Finish moving the flat kernel off main hires pages and cold modules into the dedicated KEXT RamWorks bank; retain hard host guards for flat/LSEG/LSEG2/KSEG/Bank-1/Bank-59 windows and free-byte floors. Profile 0 (flat at `$2000`) must continue to fail closed for DHGR.
- **Padlock the DHGR memory contract.** Relocate `VCS_C0..C3` to KEXT `$8000-$BFFF` before first console use on verified 9+ bank systems; enforce `$C073` + `80STORE`/`PAGE2` brackets with IRQ/BRK sanitization; prove no background-console loss and clean/SIGINT/SIGKILL restore; keep 4-8 bank and unverified systems on the legacy fail-closed path.
- **Native HGR presentation.** Grow the decoupled 280x192 HGR presentation, HGR test pattern, and WozGL CPU/WPU wireframe into a responsive frame loop with a working text shell beside it. Validate on emulator for regression checks and on physical CRT hardware for the actual demo.
- **Portable WozGPU/WPU core and A2Pico2 bind.** Maintain the board-agnostic C99 core with zero heap, owner-scoped handles, dual N-2 destination shadows, HGR dirty-span encoder, and explicit async HAL; qualify dirty-span blitting over the A2Pico2 Slot-1 mailbox/FIFO and keep the SRAM budget above the safety floor with the linked image measured, not estimated.
- **DHGR next steps.** Extend the single-page proof toward selected RGB/color and Multi-Hi-Res/16-color modes only after HGR is physically solid; dual-page DHGR is out of current scope. Do not publish emulator transfer timings as physical frame rates.

## Practical OS speed and correctness

- **Minix v2 VFS and storage:** continue Bank-59 cache and path/directory optimization, RAM-backed `tmpfs` where bank budget permits, bounded synchronous flush semantics, recovery/consistency tests, and read/write throughput measurement against SmartPort cards.
- **Scheduler and interrupt latency:** retain tick-source support (Mockingboard 6522/mouse/CoGS-compatible timer), reduce longest interrupt-masked stalls, verify fork/spawn/pipe/process-exit cleanup, and keep rejected scheduler experiments rejected unless new evidence changes the result.
- **Userland compatibility:** continue POSIX/GNU differential tests for sbase and maux-native utilities, fix known SDK/runtime edge cases, and improve interactive shell responsiveness and remote-terminal batching.
- **Networking:** harden direct chip-socket paths (W5100 and stock CoGS), keep serial gateway as fallback, document allow-list/serial ownership rules, and do not expose experimental services to untrusted networks. Outbound TLS/offload belongs on a coprocessor or host gateway.
- **Correctness and diagnostics:** deterministic host gates, cycle-emulator checks, cycle/error accounting for VFS and network paths, and clear failure reporting on unsupported bank counts/cards.

## Optional acceleration and coprocessor tracks

- **A2Pico2 Slot-1 WPU/GFX:** continue portable graphics/core HAL work, physical Slot-1 safety, and read-only/fail-closed behavior; publish `.uf2` only after reproducible cross-build qualification and owner approval.
- **Open CoGS:** continue clean-room RP2350/W5500 firmware prototypes and host tests without disturbing stock A2CoGS firmware; qualify any physical path on isolated hardware with recovery.
- **A2FPGA / A2Mega gateware:** keep passive trace, streaming reducer, flight-recorder, framebuffer reconciliation, and bulk-I/O work as source/RTL research; Gowin/bitstream redistribution terms and open-core license layering must be cleared before any `.fs` is published. A2Mega is research only until a board integration is qualified.
- **Deferred / parked:** a network framebuffer for the graphics coprocessor is parked behind local CRT-first qualification. Two-copy RamWorks VFS caching, 8x unroll variants, and custom bsort/vmstat rewrites remain rejected unless new measurements overturn the recorded results.

## Platform, documentation, and release engineering

- Complete public source-page hygiene, reproducible build instructions, third-party notices, and licensing/branding documentation (owner-approved MIT software, CC-BY-4.0 documentation, and `BRANDING.md` are now recorded in [LICENSING.md](LICENSING.md), [BRANDING.md](BRANDING.md), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
- Maintain the curated public history disclosure and verify that published trees contain no private host/infrastructure/identity data, ROMs/ProDOS images, GPL test programs, or MAME patches.
- Keep compatibility claims synchronized with [HARDWARE.md](HARDWARE.md) and performance claims synchronized with [PERFORMANCE.md](PERFORMANCE.md).
- Do not solicit external contributions or announce a production release until the owner explicitly changes project status; contribution motion remains governed by [CONTRIBUTING.md](CONTRIBUTING.md).
- AI-assisted development is disclosed transparently; Wozix grants licenses only for rights it actually holds, does not manufacture authorship claims, does not represent AI agents as legal copyright holders, and does not assert that every generated line is independently copyrightable. Authentic commit metadata is preserved subject to privacy and publication gates. See [LICENSING.md](LICENSING.md) and [CONTRIBUTING.md](CONTRIBUTING.md).

## Explicit non-goals for now

- Replacing OpenGL or promising a full OpenGL-compatible API; WozGL is an experimental fixed-point drawing facade.
- Running as a security-hardened multiuser system on untrusted networks.
- Shipping Apple ROMs, ProDOS disk images, A2osX images, or unresolved FPGA bitstreams.
- Claiming multiple simultaneous network logins before they are physically qualified.
- Providing a production support commitment or external contribution program.
