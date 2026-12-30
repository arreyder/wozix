# maux evaluation (v1.0)

maux (https://maux-os.github.io/, https://github.com/maux-os/maux, MIT) is
an early-Unix recreation for the enhanced Apple IIe in which **each 64K
RAMWorks auxiliary bank is a process**. Evaluated 2026-11-29 against the
v1.0 release (2026-11-02). Facts below cite maux's own docs (paths are in
the maux tree) or our measurements; where they are maux's claims we say so.

## What we verified here

| item | result |
|---|---|
| release image | `maux-1.0.po` fetched, matches the release `SHA256SUMS`, pinned in `scripts/fetch-third-party.sh` |
| boot on our target profile | **boots to `sh`** under MAME 0.285 `apple2ee -aux rw3 -sl4 mockingboard -sl7 a2sd`, built-in 80-column console, **no UltraTerm** (maux's own `check-mame` always used an UltraTerm). `uname -a` -> `maux apple2e 1.0 1.0 65c02`; `ps` shows one bank per process (init 1, idle 2, sh 3); pipes work (`ls /bin \| wc -l` = 92). Automated as `a2test emu` case `maux` |
| build from source | `os/maux/build.sh`: maux "build tier" (no ROMs, no emulator) with merlin32 v1.1.10 and ACME 0.97 (SVN r266) built repo-locally, PLASMA and a2til as locked by maux. Builds `maux.po`, `play.po`, `full.po` in ~2.5 min |
| reproducibility | **`build/full.po` is byte-identical to the released `maux-1.0.po`** (first 65,535 blocks; the release's extra pad block is zeros) |
| host gate sweep | `make check-all-host`: 25 PASS, 4 FAIL - see below |

### `check-all-host` failures (v1.0 public tree, this host)

| gate | cause | upstream-worthy? |
|---|---|---|
| `check-host-sweep` | maux's own self-check: `check-plasma-examples` needs no emulator but is missing from `CHECK_HOST_TARGETS` | yes - one-line Makefile fix |
| `check-dialect`, `check-stagebin` | listed in the build-tier sweep but need `build/ascore-process-as.obj`, which only the test tier (real Merlin in verilogapple) can make | yes - README says check-all-host is the build-tier sweep |
| `check-e2e-host` | needs a host `cal` binary (Debian `ncal`) and refuses PATH fallback; not in the documented host prerequisites | yes - document, or skip with a named reason |

Provenance caveat: the release `MANIFEST.json` names commit `497b85b`,
which is **not** in the public repository (six flattened commits); the
public tag `v1.0` (`599db10`) nevertheless reproduces the release bytes.

## Architecture summary

* **Process model**: one RAMWorks bank per process; ALTZP gives each bank
  its own zero page and stack, so a bank switch swaps address space, ZP and
  stack at once. User space is $0000-$BFFF + $D000-$FEFF; the kernel's
  per-bank footprint is the $FF00 page (vectors + entry stubs). Main 64K and
  aux bank 0 are the kernel's (docs/ARCHITECTURE.md, MEMMAP.md).
* **No memory protection** (stated axiom): isolation for correctness only;
  any process can flip soft switches.
* **Scheduler**: preemptive, tick probed at boot - AppleMouse VBL, then
  Mockingboard 6522, else cooperative only (docs/SCHED.md). Our run used
  the Mockingboard tier. Context switch = save SP to PCB, write $C073.
* **Syscalls**: `JSR $FF00`, 6-byte trapframe [PCH PCL P A X Y]
  (docs/SYSCALL.md); BRK in a user process = SIGTRAP. ProDOS MLI is the v1
  filesystem, called by the kernel under a lock; a $BF00 compat overlay
  serves ProDOS-style programs.
* **Executables**: flat binary loaded at **$0800** in the process's bank;
  argc/argv/envp staged per `inc/startup.equ`; objects are Merlin-8 REL
  (docs/REL-FORMAT.md) linked by maux's `ld` against liba (its C-less libc).
  liba's zero-page ABI is $E0-$FF (`inc/zp.equ`).
* **Toolchain**: host = merlin32 + ACME + PLASMA cross tools; native = `nas`
  (PLASMA-hosted assembler), `ld`, `make`, Merlin as `as`, `plasm`. maux
  rebuilds itself natively (docs/NAS.md; ~8.3 billion emulated cycles).
* **Console**: 40/80-column backends, VT102 emulation, virtual consoles;
  UltraTerm optional.
* **Serial**: SSC driver (`/dev/ttya0`, `tip`), finds the card by signature
  in any slot; emulator-qualified on verilogapple only; **never run on a
  real 6551** (docs/SUPPORT.md).
* **Networking**: none (KNOWN-LIMITATIONS: "There is no network stack or C
  compiler").
* **Physical hardware**: no configuration is release-verified on real
  hardware (docs/SUPPORT.md). Our IIe would be a genuinely new data point.

## Fit with our hardware

| our hardware | maux requirement | assessment |
|---|---|---|
| RAMWorks IIII 4 MiB | >= 1 MiB, banks 0-15 present; fixed free list 2-15; **max 15 processes** | works but uses 1 of 4 MiB. Sparse/aliased maps unsupported. `src/kernel/bankprobe.s` exists but is only linked into a test |
| A2FPGA Mockingboard (slot 4) | Mockingboard timer tier probes slots 4/5 | should work if A2FPGA's VIA emulation passes the two-value latch-echo probe - verify |
| SSC (slot 2) | signature scan | matches; first real-6551 run would be ours |
| A2retroNET SmartPort | ProDOS block device; release disk is one 32 MB volume | volumes > 65,535 blocks impossible (ProDOS); check A2retroNET accepts a 65,535-block image (MAME's a2sd needed padding) |
| ROMXe | enhanced ROM | fine; RTC only if ProDOS clock driver is loaded first |

## Contribution candidates (validated against what exists)

1. **Full 4 MiB / probed bank allocation**: link the existing
   `bankprobe.s` into `PRC_INIT`, size the free list from the probe, raise
   the 15-process cap (PCB array in bank 0 and pid shadows are sized for 48
   pids already). Needs a RAMWorks IIII-faithful emulator model or the real
   card; MAME rw3 behaviour must be checked first.
2. **Host-gate fixes** above (three small PRs).
3. **Physical-hardware qualification**: first SUPPORT.md row backed by a
   real machine (our IIe), including the first real-6551 serial run.
4. **cc65 / LLVM-MOS cross SDK**: a maux target = linker config at $0800
   (user ZP avoiding $E0-$FF and the kernel's reserved bytes), crt0 reading
   ARGC/ARGV, syscall shims for `JSR $FF00`, and either a REL emitter or a
   flat-binary loader path. Stock cc65/LLVM-MOS Apple II binaries **will
   not** run as native maux programs (they assume ProDOS SYS at $2000 and
   own the whole machine); they may run through the $BF00 overlay - untested.
5. **FujiNet networking**: maux has no network stack; a FujiNet SmartPort
   driver exposing socket-like fds is greenfield work (design with the
   maintainer first).

## Commands

```sh
make third-party            # release image (pinned)
os/maux/build.sh            # tools + clone + build + compare to release
os/maux/build.sh check      # maux check-all-host (expect the 4 failures above)
os/maux/build.sh patched    # git am third_party/patches/maux in a worktree -> build/disks/maux-patched.po
build/tools/a2test emu      # includes the `maux` boot case
```

## Local patches (2026-11-30)

`os/maux/build.sh patched` applies the patches to the `maux-patched`
worktree and builds a play image. The owner asked us to keep the patches
local. [Patch directory](../../third_party/patches/maux/)

1. `0001` -- `src/kernel/bankprobe.s` wrote signatures ascending, so on any
   aliasing card an alias of bank 0 (the annex) was free-listed. Reproduced
   with maux's own `probetest.po` under MAME `-aux ext80` (FREE=001, FIRST:7F);
   fixed by descending writes (FREE=000; rw3 unchanged at 127).
2. `0002` -- kernel `PRC_BANKPROBE` (process.s): non-destructive probe via
   BankCopy builds the free list (cap 46 = PCB_COUNT-2); sh `BGMAX` 14 -> 40;
   ARCHITECTURE/SUPPORT/check_doctruth/check_kbss/KLEDGER updated.
   MAME 0.285 rw3: **35 concurrent processes** (stock v1.0: ~12, "no more
   processes"). `check-all-host`: same 4 pre-existing failures, nothing new.
   Not validated on verilogapple or real hardware.
3. `0003` -- sh `BGMAX` 40 -> 46, the free list's own ceiling. With 64
   banks, after 40 background jobs sh refused every further command line,
   even a foreground `ps | wc -l` ("sh: too many jobs"), with banks free.

4. `0004` -- `SYS_POOL` (27): banks past the free list's cap become a data
   pool lent whole to processes (ALLOC/FREE/READ/WRITE/COPY/STAT,
   range- and owner-checked, reclaimed at exit). [ADR-0017](../../docs/decisions/README.md)
5. `0005` adds `SYS_NET` (28) and SSC interrupt-driven receive for the
   local play image. `a2netgw` and the SDK use it for byte-exact HTTPS
   and concurrent requests in MAME. [Networking design](../../docs/architecture/networking.md)
6. `0006` reserves the SSC lock for a waiting process at release.
   Cancellation and process reap remove waiters and release held locks.
   A peer can skip an unclaimed handoff after 16 ticks. The play kernel's
   flat image grows by 164 bytes, to 32,720 bytes.

`check-all-host` returned 25 passes and the same four failures listed
above for stock, patches 0001–0004, 0001–0005 and 0001–0006. NAS self-build
and KLEDGER passed with the full patch set. The physical SSC and RAMWorks
IIII still need qualification. [Regression results](../../docs/HANDOFF.md#regression-results)

Bank-count matrix (2026-11-30): the harness's `A2_RW_BANKS=N` masks MAME
rw3's bank register to N banks (a model of a card decoding fewer bank
bits; not a claim about the RamWorks IIII). Emu cases `maux-banks-N`: the
patched kernel allows exactly min(N-1, 47) processes -- 7, 15, 31, 47, 47
for N = 8, 16, 32, 64, 128 -- and the next spawn fails with "sh: no more
processes", never "too many jobs".
