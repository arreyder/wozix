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

## ADR-0014 The maux C SDK supplies POSIX headers, and is honest about them

`sdk/maux/include` overrides each libc's `unistd.h`, `errno.h`,
`sys/stat.h`, `signal.h` and friends (both compilers honour `-I` first;
two LLVM-only wrappers use `#include_next`). One header set and one C
implementation serve cc65 and LLVM-MOS. Where maux lacks a mechanism the
SDK builds the nearest equivalent from maux calls and documents the
difference call by call (sdk/maux/POSIX.md): `exec*` is spawn + wait +
exit (new pid), signal handlers run when a call returns EINTR (maux holds
caught signals), `.`/`..` are resolved in the SDK. Rejected: a full
POSIX shim library claiming conformance, and per-libc header sets.

## ADR-0015 Differential tests compare against GNU, normalise only maux text

`a2test difftest` runs a command on maux in MAME and on the host and
compares stdout, stderr, status and files. The reference is GNU coreutils
(`gnu*` names on Ubuntu 26.04, whose plain names are uutils). The single
normalisation is maux's own text convention (all bytes high-bit, `$8D`
line ends); mixed output is a mismatch. Known differences are recorded
per case and reported as KNOWN, never counted as passes. docs/difftest.md.

## ADR-0016 maux keeps 47 processes; banks past the free list become a data pool

On a 4 MiB RamWorks IIII (64 banks) the probed kernel (local patches
0001-0003) runs at most 47 processes (`PCB_COUNT` 48, free list capped at
46). Raising `PCB_COUNT` to 64 is possible (PSTAT's mode bits cap it at
64) but grows the annex by ~1.4 KB (the per-pid cwd table alone +1 KiB)
and every per-pid array in the kernel's tight main-memory image, for a
47th-to-63rd process on a 1 MHz machine. The banks the free list does not
take (16 on a 64-bank card, 80 on MAME's 128) are worth more as data
memory: a kernel-managed pool that processes borrow through a syscall,
which the bank-aware memory library (BACKLOG N7) builds on. Card size and
aliasing are probed, never assumed; tests cover 8-128 banks with a MAME
model (`A2_RW_BANKS`) that is explicitly not a model of the IIII.

## ADR-0017 Data pool: whole banks in the kernel, bytes in the SDK

The kernel (local maux patch 0004, `SYS_POOL` = 27, one dispatch entry
with an op byte) lends WHOLE pool banks: ALLOC/FREE/READ/WRITE/COPY/STAT,
both address ranges checked against $0200-$BFFF (BankCopy only checks each
chunk's start page), handle checked against the caller's pid, a dead pid's
banks returned in `PRC_FREE_BANK`. Tables cost 161 bytes of kernel main
memory (80-entry cap = 128 probed numbers - 2 - 46). Byte offsets, multi-
bank allocations and chunking live in the SDK (`bankmem.h`): page = off>>8,
bank = page/190, so no 32-bit division per access. Rejected: sub-bank
allocation in the kernel (main-memory budget, fragmentation policy in the
wrong place), a power-of-two 32 KiB window (wastes a third of each bank),
mapping pool banks into the caller's address space (no MMU; $C073 switches
the whole 48 KiB, code and stack included). The ownership check is a
software convention: native code can write $C073 itself.

## ADR-0018 Serialize SSC frames and let the receiver pace replies (2026-11-30)

Patch 0005 reuses the maux serial ring and adds optional interrupt-driven
receive in the play kernel. A process holds the line only during a frame
exchange and sleeps while waiting. The gateway holds remote connections
and performs their I/O independently. Keep the gateway allowlisted and
verify TLS on Linux. Give each reply byte one explicit credit from the
Apple. A 6551 can retain one byte while maux has interrupts masked. The
paced-byte protocol also works when MAME runs faster than wall time or
pauses between host writes. Pinning a larger wall-time gap still caused
receive overruns. See `docs/architecture/networking.md`.

## ADR-0019 Separate TCP connection lifetime from serial exchanges (2026-11-30)

Each frame owns the SSC until its paced reply completes or expires. Give
contending processes a round-robin kernel handoff. Keep TCP connection
state on the allowlisted gateway, with bounded queues and replay scoped to
an exact request and epoch. V3 widens the generation and sequence checks.
The native SDK owns one handle per process for now. Preserve existing
file-descriptor semantics until the kernel can track network reference
counts across duplication and fork. Keep A2MON and native serial shells
in exclusive SSC modes, and design SSH behind host-owned credentials
only after the TCP lifecycle is established.

## ADR-0020 Account hosted timer ticks at syscall boundaries (2026-11-30)

Hosted IRQs continue to service timers and the serial receiver while
ProDOS is active. Charge hosted ticks to the running quantum and defer
dispatch until the complete syscall returns. Use the existing FIFO and
trap-frame switching machinery at that boundary. The scheduler retains
the existing ProDOS reentrancy and bank-copy constraints. Maintain one
serial reply credit for deployed applications while evaluating other
credit windows through the native benchmark. The measured limits and
the effects of the switched-return fix are recorded in the
[performance investigation](../research/native-net-performance.md).

## ADR-0021 Call a diskless NMOS A2MON from ROM Applesoft (2026-11-30)

Keep the stock IIe on its working slot 3 SSC firmware console. Upload
a raw, byte-verified RAM image through Applesoft. The NMOS foreground
build shares A2MON v1 framing and command handlers with the ProDOS
builds. It polls the slot-selected 6551, bounds stalled transfers and
restores the caller on EXIT or idle return. It leaves the BASIC I/O
vectors and the scratch page in place. The MAME test checks returning
to ROM BASIC and reads its results from the text page.

The physical MCP backend checks the installed entry bytes and opens
a foreground monitor session per memory operation or CALL. The BASIC
echo and prompt mark the console side of each transition. This adds
entry overhead and leaves the console immediately available between
operations. Use a single native session for bulk traffic. The
[stock IIe runbook](../hardware/stock-iie-serial.md) records the physical
measurements and recovery procedure.


## ADR-0022 Keep physical observers outside the SSC owner (2026-11-30)

The uploader, monitor client and physical MCP backend copy bytes and
events to a bounded asynchronous recorder. Live spectators, playback
and the loopback metrics exporter follow the file independently.
Use the optional `$7000` NMOS image for A2TOP and retain the verified
`$6000` recovery monitor. Borrow and restore the visible main text
page while the dashboard is enabled. Advance rendering by one field
while the UART waits for input. The host supplies measured throughput.
[Runbook and measurements](../hardware/physical-observability.md)

## ADR-0023 Carry native IPv4 in bounded A2MON transactions (2026-11-30)

Add one capability bit and two commands to the optional NMOS image
at `$9000`. The packet core edits one datagram in place and has
no link-specific I/O. A2MON keeps a single request outstanding,
reuses its existing framing and restores ROM Applesoft on exit.
Use a 240-byte MTU and a private Linux peer interface. The bridge
copies packets and schedules management reads between packets.
Keep console and MCP exclusive while the serial bridge owns the
port. Retain the `$6000` and `$7000` firmware images and the
existing maux socket gateway.
[Native IPv4 runbook](../hardware/native-ipv4.md)

## ADR-0024 Share one httpd connection loop across socket backends (A2-995)

Each client owns one slab slot from accept through close. Chip socket
descriptors and gateway connection IDs participate in the same poll
loop. The gateway uses its FIN acknowledgement before dropping the
connection. The chip driver owns the TCP close.

A chip listener and three clients can occupy four of the five
allocatable descriptors. File responses wait when those sockets and
open files fill the table. The idle and lifetime limits also apply
while a request waits for a file descriptor.

## ADR-0025 SDK callers opt into raw IPv4 TCP (A2-999)

The SDK preserves the gateway connection contract by default. A caller
can opt into chip sockets when it uses raw IPv4 and full close. Chip
IDs map back to kernel descriptors for poll and fcntl. Gateway IDs
retain their existing frame representation.

A single-service inetd releases the chip listener during a session to
make four pipe descriptors available, then reopens it. Multi-service
configurations use the gateway to keep their listeners open while a
child runs.

## ADR-0011 Trusted-revision CI privilege and explicit provenance (A2-2981)

Status: accepted (2026-12-21; amended 2026-12-22). Only a push on
`refs/heads/main` of the allowlisted repository may run the privileged
`trunk-ci` step; an in-step trust gate and dedicated-runner isolation
(no ambient secrets, restricted mounts, isolated network) are
mandatory, and git checkout trust is an explicit two-path
`safe.directory` allowlist rather than a wildcard. The bwrap
exception remains until a narrow userns profile or dedicated build VM
exists. Second privileged exception: the `pr-qualify` landing gate
(`queue/pr-*` refs, created only by the `merge-bot` integrator
after policy/preflight/judge pass on the exact head SHA) runs
privileged on unmerged code; its boundary is server-side (branch
permissions, ci privilege settings, dedicated runner), since
in-repo YAML comes from the revision under test. Artifact/source
manifests use canonical sorted JSON with SHA-256/bytes for installed
binaries, sources, artifacts and provenance inputs, checked
fail-closed; manifest generation is not yet wired into any pipeline
step and is operator-run at release. Details:
`docs/integration/ci-isolation-provenance.md`.
