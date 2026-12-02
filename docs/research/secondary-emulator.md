# Independent Apple IIe emulator qualification

Use Apple2TS for an opt-in check of native maux behavior and CPU timing.
Its classic TypeScript CPU, IIe memory map, and SmartPort implementation
give us an execution path independent of MAME. The comparison booted
the original qualified disk images under both emulators. The existing
MAME acceptance and performance gates remain the release gates.

## Candidate assessment

The Apple2TS observations below apply to the pinned classic Enhanced
IIe core. AppleWin and MII entries are source and documentation findings.

| Requirement | Apple2TS | AppleWin | MII |
| --- | --- | --- | --- |
| Enhanced IIe and 65C02 | Boot and tested instructions qualified here. Classic core models instruction cycle totals. | Enhanced IIe and CMOS core with longstanding automated and debugger support. Run the same probe before using it to arbitrate timing. | Linux-native C core targets the Enhanced IIe and 65C02. The project credits Apple2TS for parts of the CPU and test design. |
| Language Card | Both banks, ROM mapping, and two-access write enable exercised here. | Language Card and IIe soft switches in the memory subsystem. No comparison measurements. | IIe MMU and banked RAM are modeled. Language Card latch fidelity remains to be measured. |
| RAMWorks | Slot 3 aux profile exposes 512 KiB–8 MiB configurations. The 1 MiB profile qualified bank isolation at 0, 1, and 15 and separate main RAM. | RAMWorks III supported. Recheck bank capacity and isolation on the chosen Linux build. | Advertises 1 MiB RAMWorks III and also describes 2 MiB expansion. Verify the usable bank range before adopting it. |
| Disk | Slot 7 SmartPort qualified for boot, filesystem read/write, and saved image export. Disk II support is documented. | Enhanced IIe SmartPort since 1.30.19 plus Disk II. Pin a Linux revision with the intended firmware. | SmartPort DMA card with scratch overlays and read/write Disk II. Its SmartPort design draws on Apple2TS. |
| Mockingboard and VIA | Slot 4 T1 interrupt delivery, status and RTI verified. Timing difference below. | VIA timer and Mockingboard coverage documented, including cycle-sensitive updates. | Mockingboard work is described as in progress and is absent from the documented driver list. A reliable maux clock path needs a live test. |
| Serial and networking | Slot 1 SSC and SY6551 modeling exist. This classic profile has no qualified lab SSC gateway or Ethernet path. | Windows supports SSC and Uthernet I/II. The Linux port documents network access via libslirp or pcap and lists serial as unsupported. | SSC supports Linux tty or loopback. No compatible Ethernet backend surfaced in the documented driver list. |
| Linux and headless | Pinned worker runs directly in Node. Official server also provides Linux headless Chromium and MCP. | Native Linux port has ncurses, SDL, Qt and libretro. A display-free fixed-cycle fixture needs a driver around the core. | Native C build and debugger. The documented hide-UI mode still comes from the graphical executable. Display-free scripted execution needs validation. |
| Repeatability, memory and trace | Explicit frame stepping, raw CPU-visible memory, and per-instruction cycle/PC/status records in this prototype. The official server exposes additional inspection and debugger operations. | Debugger, snapshots and trace facilities. Audit frontend scheduling and expose an instruction budget before comparing timing. | The telnet debugger exposes step, memory map, watchpoints, disassembly and a short trace history. Cycle-exact standalone automation is unverified. |
| Effort and licensing | MIT. Small adapter uses the worker interfaces and lab ROMs with no bundled browser. | GPL v2 or later in upstream core headers. Useful third witness with more Linux setup and automation work. | MIT. Attractive for native Linux and serial testing after a clock-path probe. CPU and SmartPort design overlap limit independence from Apple2TS. |

Primary sources include the [Apple2TS hardware profiles](https://github.com/ct6502/apple2ts#dynamic-expansion-slot-configuration), [classic worker CPU tests](https://github.com/ct6502/apple2ts/blob/6b94cf82cdce90b10998bfeb58c72a32dc248856/src/worker/cpu6502.test.ts), [Apple2TS headless server](https://github.com/ct6502/apple2ts-server/tree/b19235fb9c06f87c5b132c1ea08cf7e1ac038809), [AppleWin memory source](https://github.com/AppleWin/AppleWin/blob/master/source/Memory.cpp), [AppleWin hardware history](https://github.com/AppleWin/AppleWin/blob/master/bin/History.txt), [Linux AppleWin port](https://github.com/audetto/AppleWin#what-works), and [MII hardware and debugger documentation](https://github.com/buserror/mii_emu).

### Upstream maux infrastructure

Upstream's cross-check targets name `check-apple2ts`. The public
Makefiles at `b74daf55a7df7738a761ff8d33f4401ad5601aaa` and the lab's
pinned maux base `599db109a251b7e774198aaeadbb632b77592975` have no
recipe for that name. The public checkout also has no matching adapter.
The pinned Makefile's supervisor-driven checks name `verilogapple`
as their default supervisor. Upstream publishes a browser demo of
maux. This experiment uses the available Apple2TS worker test hooks
and reuses the lab's existing guest acceptance programs. Revisit the
upstream target if a callable recipe becomes available. [Public maux
Makefile](https://github.com/maux-os/maux/blob/b74daf55a7df7738a761ff8d33f4401ad5601aaa/Makefile), [pinned maux Makefile](https://github.com/maux-os/maux/blob/599db109a251b7e774198aaeadbb632b77592975/Makefile), [upstream maux browser demo](https://maux-os.github.io/try/index.html)

## Reproduction

The isolated `exp/secondary-emulator` branch starts at
`e53f53e42c030e0e4e2b02e1be3df05672663b20`, the [hardening
qualification](../integration/hardening-qualification.md) checkpoint with
72 required MAME cases previously passing. Start from this experimental
branch. Use Linux with Python 3, curl, Node 22.22.1 and npm 9.2.0,
Go, the lab's MAME container, and native ca65/ld65 2.19
(`2fa92f9`). Apple2TS worker source is pinned to
`6b94cf82cdce90b10998bfeb58c72a32dc248856` (v3.8.0). The official
browser build has its own Node requirements.

Use the already provisioned local ROMs in `roms/mame`. The worker verifies
the enhanced IIe CD and EF ROMs against the manifest and stitches them
into its classic memory image. `setup.sh` verifies 94 allowlisted upstream
source blobs and installs locked npm packages in the worktree's ignored
build directory. The setup excludes upstream ROM modules, save states,
and the browser module with an embedded hard disk image. The bundle
exports the existing worker frame-step function. Its adapter inspects
RAM directly and disables asynchronous browser timers. Both emulators
use Enhanced IIe mode with RAM expansion and a slot 4 Mockingboard.
The disk tests use Apple2TS SmartPort or MAME AppleIISd in slot 7.
Disk II, serial, networking and speech are outside this fixture. MAME
reports the lab's existing zero-filled speech ROM warning.
[Lab ROM provisioning](../references/roms.md)

| Preserved input | SHA-256 |
| --- | --- |
| `maux-system.po`, integrated 0001–0010 kernel and userland | `2f00aa876a3742b81953f737756fa0a1158e26e4ef384a58bd18daa229cafd4a` |
| `maux-sdk.po`, stock kernel with qualified SDK overlays | `733a16b50316aa0a9e0f810677aa372a8b5e91e64345b2e191fea95b43084bfb` |
| Assembled standalone probe, 604 bytes | `a9913bb2c03d01c72e86b1aa326622dccc8f0e2cd1df72e309e3d139cd459e0d` |

Supply the preserved files from the qualification worktree or from a
local artifact archive. The runner checks their hashes before and after
execution and verifies the staged copies. It runs MAME with container
networking disabled and uses unique output directories for every
invocation. The replay leaves the original kernel, applications, and
disk images intact. The following paths refer to the local qualification
worktree used for this result.

```sh
cd apple2-lab-secondary-emu
tests/secondary-emulator/setup.sh
python3 tests/secondary-emulator/run.py \
  --media ../apple2-lab-hardening-qual/build/disks \
  --cc65-bin ../apple2-lab-hardening-qual/toolchains/.install/cc65/bin
```

The runner prints its `build/secondary/run-*` evidence directory.
`comparison.json` contains the independent checks, cycle counts and known
differences. `apple2ts-instructions.jsonl` records the raw CPU fixture
trace, and `mame-probe.json` contains the cycle results from MAME's
marker write taps. Guest runs save both consoles, per-step Apple2TS
snapshots, MAME frame counters and screenshots, and writable scratch
disks. The MAME run used `0.285 (unknown)`, `apple2ee` with its
1,021,800 Hz W65C02, container image ID
`sha256:c4f4a89961f2cb1b21b4c94373dbb02f5fe6853b314ad2340f19412154d7c2db`.
Host elapsed seconds include tooling and different input pacing and
serve as a runtime budget, with guest instructions and ticks recorded
separately. [Machine-readable measured report](secondary-emulator-results.json)

## Measured differential results

The same standalone binary executes at `$6000`. Both adapters time the
instructions between `STA $0380` markers after subtracting the four
cycles for one marker. The probes agree on the tested result bytes and
status flags, including decimal `$49 + $51` yielding `$00` with V, D,
Z and C set.

| Instruction or marker interval | Apple2TS | MAME |
| --- | ---: | ---: |
| ASL, LSR, ROL, ROR abs,X, no crossing | 6 each | 7 each |
| Same four shifts or rotates, crossing | 7 each | 7 each |
| INC and DEC abs,X | 7 each | 7 each |
| LDA abs,X, no crossing | 4 | 4 |
| Decimal ADC immediate | 3 | 3 |
| VIA T1 start-to-ISR software markers | 166 | 169 |

Both report Language Card bytes `A1 B2 A1 8F 8F`, including the
unchanged bank byte after only one prewrite access and equal ROM bytes
before and after. RAMWorks reads `11 22 33 AB` from aux banks 0, 1 and 15
and main zero page. Each timer fires once with IFR `$C0`. The IRQ handler
sees I set and D clear, and RTI restores D. The timer markers include
software instructions and interrupt entry. Their three-cycle delta
does not identify the source of the timing difference.

The indexed shifts and rotates independently reproduce E9. The Apple2TS
counts agree with the documented W65C02S behavior. The actual timing
and bus accesses on an Enhanced IIe's specific 65C02, and the VIA
difference, remain hardware-verification candidates. [E9 candidate and
MAME microcode analysis](../upstream/E9-mame-w65c02-shift-absx/README.md), [WDC instruction table](https://www.westerndesigncenter.com/wdc/documentation/w65c02s.pdf)

| Native test | Observed in both |
| --- | --- |
| Cold boot and process lifecycle | Reached maux 1.0 through SmartPort. `uname -a` returned `maux apple2e 1.0 1.0 65c02`. Child invoked through `sh -c` exited 7 and the parent printed that status. |
| Filesystem | Created a directory, redirected output to a file, and read it with `cat`. The host independently extracted the exact 12 bytes `c1b2d1add0c1d9cccfc1c48d` from both scratch disks. |
| Poll, timers and wakeups | Readiness, selective wake, EOF, closed/TTY rejection and 100 ping-pongs passed. Timeout took 30 ticks and a delayed writer woke the reader after 20 ticks. The 100 ping-pongs took 129 ticks in Apple2TS and 128 in MAME. |
| Pipe restart behavior on stock maux | Existing `cposix2` and `lcposix2` report 51 and 54 checks and exit zero. Their blocking 8 KiB transfer, split header/body reads across ring wrap, EOF and partial-write/EPIPE cases exercise the restart-sensitive paths. The fixture checks user-visible outcomes and does not count kernel restart entries. |

Two consecutive runs and a third run with freshly fetched source agreed
on all oracle results, guest end state fields, and timing counts. The Apple2TS instruction trace was
byte-identical with SHA-256
`22179bd1101e0a53b26df5dd6270255cb899fdeea97237fe1f881414da280fe3`.
Host elapsed seconds varied. An initial short wait before the cc65
program completed let the next input echo over the exit status line.
The paired replay now waits a larger fixed number of emulated frames
between commands and checks both shell status lines independently of the
program's PASS messages. No maux changes were needed.

The original MAME cases also passed with the preserved host oracle and
the same two disk artifacts using
`build/tools/a2test emu -j 2 -only integ-poll,maux-sdk-posix2`.

## Recommended acceptance boundary

Keep these four advisory checks available for kernel, SDK, and emulator
changes. Share the exact input media, CPU binary, guest workloads, and
host-side oracles. Keep worker input scheduling, ROM/card setup,
instruction trace collection, and screen extraction in per-emulator
adapters. If a recorded timing difference changes, inspect the trace
and refresh the pinned expectation only after review. A changed number
on either emulator is evidence to investigate.

MAME continues to own the broad acceptance suite and throughput
thresholds, especially those involving SSC, Ethernet, the host gateway,
and physical-card approximations. An independent timing check is
most valuable for CPU changes, scheduler wakeups, memory mapping, and
blocking I/O. Start a new adapter only when it provides a distinct
witness for an unresolved issue. AppleWin's Linux core is a reasonable
next witness for CPU/MMU and VIA timing.

Locally reviewable upstream candidates are an E9 evidence update for
MAME, a supported step-and-snapshot API or example for Apple2TS, and
clarification of the maux `check-apple2ts` target. The VIA delta needs
instruction-phase and bus-level evidence before proposing a correction.
