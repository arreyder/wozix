# Architecture decision records

Short ADRs; newest last. Status is `accepted` unless noted.

## ADR-0001 Repo-local toolchains plus a container for MAME (2026-11-29)

Host: Ubuntu 26.04 x86_64, Docker usable without sudo, Go 1.27, gcc 15,
no Java/MAME/cc65. Decision: install cc65 (built from a pinned commit),
the LLVM-MOS SDK tarball, AppleCommander's native `acx` and tnfsd into
`toolchains/.install` (SHA-256 / commit pinned in
`toolchains/versions.lock`), and run MAME from the `apple2-lab:dev`
container (Ubuntu package 0.285). Nothing installed globally. Rationale:
fast native edit/compile loops; MAME's dependency surface stays
containerised; `make bootstrap` recreates everything.

## ADR-0002 cc65 from master, not V2.19 (2026-11-29)

V2.19 (2020-11) is the last tag; master is actively maintained (sim65
counter peripheral, `c_sp` rename). Pin a master commit; bump deliberately.

## ADR-0003 MAME is the primary emulator; apple2ts evaluated only

MAME: headless (`-video none`), Lua automation (frame notifiers, write
taps, natural keyboard, ioport toggles), RAMWorks III, Mockingboard, SSC,
AppleIISd, Disk II, snapshots. maux already uses it as a second rig.
apple2ts (MIT) bundles Apple ROM images in its repository and is
browser-first; not adopted for automation.

## ADR-0004 ROM sources (2026-11-29, owner direction)

Use the hardware vendors' published images (ReActiveMicro downloads; JD
Micro ROMXe factory images) as local, git-ignored emulator inputs for an
owner of the hardware; verify every file against MAME CRC32+SHA1; never
commit or redistribute ROM bytes. Dump the rest from the owner's machine
(ROMDUMP over the SSC; chip reader for non-CPU-visible parts). Details:
`docs/references/roms.md`.

## ADR-0005 Three execution layers for tests

1. Host oracle (gcc) for expected results.
2. Cycle-exact simulators (sim65, mos-sim): no ROMs, exact cycles.
3. MAME full-system runs (ROMs) verified via the $0300 mailbox, exact
   screen text and soft switches.
Physical hardware becomes layer 4 via the same mailbox contract.

## ADR-0006 Exact screen text by glyph matching, not OCR

MAME renders from the same character ROM we have, so 7x8 cells are matched
bit-for-bit (`internal/screen`). Works for 80 columns even when the text
lives in a RAMWorks bank we cannot safely read. Physical capture will need
a calibration step to recover the 560x192 grid before reuse.

## ADR-0007 Batch emulator sessions first

Each `apple2_execute` cold-boots a scratch copy of an image. Simple,
deterministic, parallel, and impossible to corrupt the source image. Live
sessions (memory writes, breakpoints, stepping) are reported unsupported
until a persistent MAME control channel exists.

## ADR-0008 Content-addressed, immutable publishing

Published images live at `images/<name>/<sha256[:16]>/` and are never
rewritten, so a mounted version cannot change under a target. Reproducible
images (normalized timestamps) make ids stable across rebuilds.

## ADR-0009 tnfsd: FujiNet fork + local bind patch

Use FujiNetWIFI/tnfsd (current releases). Upstream binds INADDR_ANY with no
option; we carry `third_party/patches/tnfsd/0001-add-bind-address-option.patch`
(`-b <ipv4>`, also fixes `htons(INADDR_ANY)` -> `htonl`) and default to
127.0.0.1, read-only. Candidate for upstreaming.

## ADR-0010 Assemble for the 65SC02 baseline

ca65's `65C02` mode accepts Rockwell bit instructions that NCR/GTE
enhancement-kit 65C02s lack; MAME's W65C02 would run them anyway, hiding
the bug. All handwritten code assembles with `.setcpu "65SC02"`;
LLVM-MOS uses `-mcpu=mos65c02` (base CMOS; `mosr65c02`/`mosw65c02` add the
extensions). Output was byte-identical after the switch.

## ADR-0011 Lease every target operation that changes state

Execute, write, reset require an exclusive TTL lease (max 30 min) and are
written to `build/run/audit.jsonl`. Writes to $C000-$CFFF need
`allow_io=true`. Firmware flashing is not a capability on any target.

## ADR-0012 Profile from MAME's debugger trace, not a MAME fork

Per-instruction cycles come from the stock debugger: `trace` with a
`tracelog` action logging `totalcycles` and registers, `wpset` watchpoints
on $C000-$C0FF for the memory map, and a conditional `bpset` to start at the
program entry, all driven headless (`-debug -debugger none`) from the Lua
harness. Go (`internal/prof`) reconstructs stacks, contexts, symbols and
pprof offline. A fork would need rebasing on every MAME release, and
rmsk2/6502profiler lacks the Apple II machine (firmware, ProDOS, interrupts,
banking). Cost: ~40 bytes of trace per instruction and slower emulation, so
captures are bounded by marks, entry, or done. See docs/profiling.md.

## ADR-0013 Interactive debugging through MAME's gdbstub

MAME 0.285's `-debugger gdbstub` speaks GDB RSP for the 6502 family (a x y
p sp pc), with Z0 breakpoints, Z2-Z4 watchpoints, step, continue and ^C
halt. `internal/gdbrsp` is a small client; `target.Debug`
(`emulator-debug`) adds byte-conditioned breakpoints (the ProDOS loader
and the program both run at $2000) and the shared I/O write policy. The
Lua harness cannot do this: while the CPU is halted no frame callbacks
run. Quirks: register reads return E01 until the target description has
been fetched; the stub serves one connection per MAME run, so reset
restarts the session and re-arms breakpoints.
