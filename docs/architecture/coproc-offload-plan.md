# Coprocessor Offload Plan (A2-1618 / A2-1631, HOST+EMU)

Cycle-weighted `/bin/*` hotspot matrix and the Phase-2/3/4 offload decisions it
gates. Two bounded `-nothrottle` MAME `a2prof` captures of the direct
workstation card built at `85a0b86e`/`edcdd9be`:

- **A2-1618** (container `a2-1618-prof`): ten windows, 62,214,880 cycles, but
  the `/tmp` fixtures were invisible to the guest (Bank-58 tmpfs) so
  `sha256sum`/`cksum`/`bsort`/`awk` never reached their compute loops.
- **A2-1631** (container `a2-1631-prof`): fixtures under `/root/a1618-data`,
  64 text lines + 512 B/4 KiB binary inputs, 7 closed windows,
  **98,884,811 cycles / 29,153,490 instructions**; every executed workload
  reports `rc=0` in the persisted guest `run.log` and its output is verified
  against a host oracle. The runner's wall cap stopped the boot after `cksum`,
  so `df`/`diff` are still cited from A2-1618.

- **Card (pinned):** `build/disks/maux-direct-workstation.hdv`, 16,777,216 B,
  sha256 `50ca12cd1b6728408037d7687eddcc1efc0b9ed5c379bda2fe6323920a6b9af4`.
- **A2-1631 trace:** 1,896,156,709 B, 15 marks (7 closed windows + the `lsx`
  opening mark), computed on the `a2-1631` branch.
- **Harness:** `scripts/test-a1618-mame.sh` (window script
  `scripts/a1618-coproc.msh`, per-window a2prof with the trace-detected tool
  bank: `scripts/a1618-analyze.py`), cross-binary table:
  `scripts/gen-bin-hotspot-map.py --profile-root …/map-feed`.
- **Evidence:** `[internal-coordination]` (guest
  `run.log` + outputs, ranked.json/md, combined.json, map, logs, SHA256SUMS);
  A2-1618 evidence for the ten-window layout.

## 1. Measured windows

Each window is one command (marks `2k+1 → 2k+2`); it includes the tool's
startup, its VFS/SmartPort reads and the shell's return. `bank` is the tool's
execution bank detected from the `$C073` write before the tool's own `main()`
(every maux binary is linked at `$0800`, so bank identity cannot come from
symbol ranges).

| # | workload | cycles | measured compute evidence |
|---|---|---:|---|
| 0 | `rgrep -c e /root/a1618-data/w64.txt` | 14,532,551 | `add_pattern` 653,675 (2,684 calls); regex/scan loops below the top rows |
| 1 | `bsort w64.txt` (64 lines) | 11,188,553 | `qsort` 4,017 flat / 19 calls, `memcmp` 682; output 64 lines |
| 2 | `awk '/e/{n++} END{print n}' w64.txt` | 14,473,542 | `re_branch` 761,348 / `re_here` 549,291 (957 calls each) — the regex engine dominates |
| 3 | `tar -cf w3.tar w64.txt` | 11,515,767 | `archive_path` 615,913; `main` 248,852 |
| 4 | `tar -tf w3.tar` | 10,310,340 | `archive_path` 620,096; `main` 274,036 |
| 5 | `sha256sum r512.bin r4k.bin` | 24,542,542 | `sha256_update`/`sha256_sum`/`sha256_init`/`sha256sum_fd` executed; **both digests equal the host** |
| 6 | `cksum r512.bin r4k.bin w64.txt` | 12,321,516 | release tool (no ELF); **all three CRCs equal host POSIX `cksum`** |
| 7 | `lsx -l /root/a1618-data` | (opening mark only) | wall cap stopped the boot; A2-1618: 10,078,675 |
| 8 | `df` | not captured | A2-1618: 5,134,145 |
| 9 | `diff w64.txt w64b.txt` | not captured | A2-1618: 3,489,164 |

Dispatch-list mapping: `grep→rgrep`, `sort→bsort`, `ls→lsx`; `cksum`/`diff`
are release tools with no symbols in this tree (their window totals and the
host-verified outputs are still real evidence). Fixture sizes: 64 lines /
1,528 B text, 512 B and 4 KiB binary. Attempt 1 (1000 text lines) was aborted:
`rgrep`'s NFA engine spent ~137M traced cycles in one window (18,470
`addthread_nosub` calls), which no single-boot trace budget absorbs.

## 2. Where the 65C02 time goes

A2-1631 flat hotspots (all 7 windows, `flat` / calls), with A2-1618's
ten-window total (62.2M) for context:

| function | context | flat | % of 98.88M | calls | cyc/call |
|---|---|---:|---:|---:|---:|
| `copy` (bulkio `$E190` byte copy) | `lc.main` | 18,294,923 | **18.50%** | 11,343 | 1,613 |
| A2SD SmartPort ROM | `c8.slot7` | 12,004,596 | 12.14% | 6,684 | 1,796 |
| Bank-59 VFS read/miss helpers | `aux.b0E`/`aux.b11` | 5,826,102 | 5.89% | 19,407 | 300 |
| `main:$1000` (VRES syscall hub) | `main` | 3,962,525 | 4.01% | 19,326 | 205 |
| `copyin_lc` (LC overlay staging) | `lc.main` | 1,615,025 | 1.63% | — | — |
| `processblock` (sbase block reader) | `aux.b11` | 10,089,431 | 10.20% | 74 | 136,344 |
| `archive_path` (tar) | `aux.b0E` | 1,236,009 | 1.25% | 5,253 | 235 |
| `fputc` (stdio) | `aux.b0E` | 940,928 | 0.95% | 4,030 | 233 |
| `re_branch` + `re_here` (awk regex) | `aux.b11` | 1,310,639 | 1.33% | 957 | 685/574 |
| `add_pattern` (rgrep NFA) | `aux.b0E` | 653,675 | 0.66% | 2,684 | 244 |
| `cryptmain` (sha256sum driver) | `aux.b0E` | 625,174 | 0.63% | 2,634 | 237 |
| `qsort` (bsort) | `aux.b0E` | 4,017 | 0.00% | 19 | 211 |

The 17.1%/17.87% `lc.main:copy` hotspot (A2-1523, A2-1618) persists at
**18.50%** with a mean **1,613 cycles/call** — the single stable #1 target.
The A2-1631 `sha256sum` window also shows that the dominant cost of a
checksum tool is **reading the file** (`processblock` 10.09M of its 24.54M
cycles), not the hash math: the crypto bookkeeping symbols are small
(`sha256_update` 15,981 flat, `sha256_sum` 8,904, `sha256sum_fd` 2,585) and
the compression loop is not separately symbolized in the ports ELF.

Cross-binary tool symbols by measured cycles
(`benchmarks/bin-hotspot-map.md`, 7 profile sources, 98,884,811 cycles):
`main` 1,256,844 (1.27%), `archive_path` 1,236,009 (1.25%), `fputc` 940,928
(0.95%), `re_branch` 761,348 (0.77%), `add_pattern` 653,675 (0.66%),
`cryptmain` 625,174, `re_here` 549,291, `prep_write` 507,580,
`maux_mkpath` 221,705. Even the hottest single tool function is 1.3%: the
wallet is in the kernel/flat copy and VFS paths, not per-tool arithmetic.

## 3. Slot-I/O model and break-even math

Guest cost of moving one byte over an I/O slot (measured or checked-in):

| path | cycles/byte | source |
|---|---:|---|
| `cogs.drv` 8× unrolled MMIO loop | **11.5** | A2-949 (playbook row 5) |
| `COPYIN_LC` 4× bank copy | 12.25 | A2-909 |
| `COPYIN`/`COPYOUT` pair | 12.8–14.5 | A2-1057 |
| `bulkio` copy (the 18.5% routine) | 15.0 + 177/call | A2-1057 |
| `PRC_STMP_BANK` 16× unroll | 11.46 | A2-1186 |
| A2FPGA DMA model (target) | **2–4**, ~200 setup | this plan |
| WPU `$C0nX` fast-MMIO model (target) | **4–6**/access, 10 accesses per 32-bit op | this plan |

Break-even is **N > T_setup / (c_sw − c_io)**; the per-op form compares
`T_sw(op)` against `T_setup + k·c_slot` with the RP2350's own latency hidden
behind the poll.

### 3.1 A2FPGA bulk copy — **winner, Phase 4**
`lc.main:copy` is 18.29 M cycles (18.50%) at **1,613 cycles/call** for a mean
~120 B. DMA at 200 setup + 3 cyc/B: a 120 B call goes 1,613 → ~560 cycles
(**−65%**); break-even **N ≈ 200/(12.25−3) ≈ 22 B**, so every call wins. At
the observed call mix this is worth **~9–11 M cycles** over these workloads —
an order of magnitude more than every tool-local candidate combined.

**A2-1652 model correction (spec `a2fpga-bulkio-spec.md`, HOST complete).**
The 200 setup / 3 cyc/B estimate was pre-model. The executable model plus
a matched vrEmu6502 A/B (the real `bulkio.s` loop shape vs a real 65C02
MMIO driver + engine, a2emu65 cross-checked cycle for cycle) gives an
**exact engine of 2.06 cyc/B + 131 wall cycles** including the 105-cycle
CPU setup/poll. Measured: 120 B copy **1,950 → 376 cycles (5.19×)**,
4,096 B **57,801 → 8,576 (6.74×)**, 24-row 80-col scroll **28,575 →
4,100 (6.97×)**; fill N\* = 3.9 B; copy wins at **every** size (N\* = 0
against the reconstructed loop, **≈12 B** against the most favourable
reading of the live 13.44 cyc/B mean). The contract is an executable
spec: registers `$C0C0–$C0CF`, the //e switch save/set/restore rules,
IRQ/LC safety and the config-guarded fabric budget (`a2f_budget_plan_check`).

### 3.2 WPU fast MMIO 32-bit math — **conditional, Phase 2**
A2-1631 shows the 32-bit helpers barely register in these workloads:
`__udivmodsi4` 732 flat, `__mulsi3` under 1 k, `__udivhi3`/`__umodhi3` small
(A2-1618 measured `__udivmodsi4` **181 cycles/op** over 30 calls;
`__mulsi3` 4,097 flat over three windows). The modeled path (4 operand
stores + 4 result loads + 2 control strobes ≈ 10 accesses at 4–6 cycles +
~60 cycles marshal ≈ **100–180 guest cycles/op**) is therefore **at
break-even for small operands**: only wide-operand `mul`/`div`/`mod` and
64-bit helpers win. Phase 2 must publish operand-bucketed `vrEmu6502` A/B and
dispatch on both the capability bit and the operand class.

### 3.3 Streaming CRC16/CRC32 — **winner, Phase 2/3**
A2-1631 verifies the caller end to end: `cksum` over 512 B + 4 KiB + 1,528 B
produced the **exact host POSIX CRC-32 values** in a 12.32 M-cycle window —
but that window is dominated by the VFS/SmartPort read path, so the CRC core
itself is not separately symbolized (release tool). Using the checked-in
checksum measurements (`net.c` table CRC 4×-improved, A2-956; `checksum65.s`
folds 41–58% fewer cycles at 64–576 B, A2-1030) at a conservative 20 cyc/B
software, WPU streaming at 200 setup + 6 cyc/B breaks even at
**N ≈ 200/(20−6) ≈ 15 B** and is 2–3× faster on the 1–4 KiB files the tools
checksum. `cksum`/CRC32 callers are `/bin` tools, so this lands in
`sdk/maux/common/wpu_svc.c` with 0 kernel bytes.

### 3.4 CoGS SHA-256 (`HASH $30`) — **winner for large inputs, Phase 3**
A2-1631's `sha256sum` window proves the caller with **both digests equal to
the host** (512 B and 4 KiB in one process) at 24.54 M cycles total, but
10.09 M of that is the block reader (`processblock`, 74 calls of ~62 B
through the VFS) — i.e. **file I/O dominates the checksum tool**. The crypto
bookkeeping is small (`sha256_update` 15,981 flat over 4,608 B; the
compression loop is not separately symbolized). The CoGS card is an RP2350
(fw 1.51) whose SHA-256 runs on the MCU over the measured 11.5 cyc/B
transport; even if the 65C02 hash core were free, streaming 4 KiB to CoGS
costs ~47 k+ cycles, so offload pays when the input is already being moved
or the software hash core is >15 cyc/B. Keep the sbase CoGS fallback
(patch 0008) and extend it to a WPU SHA/CRC stream when CoGS is absent; the
next capture should bind the ports ELF to **both** observed banks
(`aux.b0E` and `aux.b11`) to name the compression loop.

### 3.5 Below break-even / non-winners
- **`bsort`/`rgrep`/`awk`/`diff`** — `qsort` over 64 lines is 4,017 cycles;
  awk's regex engine is 1.31 M of a 14.47 M window; rgrep's NFA builder is
  0.65 M of 14.53 M. These are data-dependent control loops with no
  homomorphic slot operation; their window cost is dominated by
  `lc.main:copy`, VFS and SmartPort, which the copy/CRC items already address.
- **`tar` header checksum** — ~12 cyc/B after A2-1080; `archive_path` is the
  only tar-local cost (1.24 M over both windows).
- **`lsx`/`df` formatting** — I/O and formatting bound (A2-1618:
  `print_entry` 176,902, 0.28%).
- **`__udivmodsi4` small-operand callers** — below the conservative WPU
  marshal model; dispatch on operand class or leave alone.
- **The checksum file-read path** — `processblock` 10.09 M (10.20%) is VFS +
  SmartPort work; a coprocessor cannot help a disk read (caching would).

## 4. Phase recommendations (what this authorizes)

1. **Phase 2 (WPU):** implement the `$C0nX` fast-MMIO window for 64-bit
   `mul`/`div` and **streaming CRC16/CRC32 first** — the CRC item has the
   largest per-byte margin; publish operand-bucketed `vrEmu6502` A/B for the
   math helpers before claiming them. Keep the capability bit + 0-cost
   fallback.
2. **Phase 3 (SDK callers):** `wpu_svc.c` auto-detect via `SYS_KSTAT`;
   wire `cksum`/CRC32 and the SHA path (CoGS `HASH`, else WPU stream);
   leave `bsort`/`rgrep`/`awk` alone (below break-even); for `sha256sum`,
   improve the read path or stream directly from the VFS rather than
   optimizing the hash.
3. **Phase 4 (A2FPGA):** the DMA copy/fill/scroll engine is the single
   largest win (18.50% at ~22 B break-even). Model it against `lc.main:copy`
   exactly as measured here (1,613 cycles/call, mean ~120 B).

## 4.1 Phase 2 implemented (A2-1650, HOST+EMU)

`firmware/wpu-rp2350/wpu_mmio.{h,c}` implements the zero-framing
`$C0n0..$C0nF` window (ID, STATUS.READY/ERR, CTRL strobe, FEED,
A/B operands, R result; divmod remainder reuses B) for `mul`,
`divmod` (div0: q=`0xFFFFFFFF`, r=a, ERR set) and streaming
CRC16-CCITT/CRC32-IEEE. The framed WPU protocol is untouched.
`sdk/maux` dispatch (`common/wpu_offload.c`, `include/wpu.h`) is
gated on the SYS_KSTAT op-3 `MAUX_CAP_WPU` bit (or a
`MAUX_HW_SLOT_WPU` slot), the shared `maux_offload_enabled()` env
override (`WOZIX_NO_OFFLOAD=1` / `WOZIX_OFFLOAD=0`), wide operands
only for math, and `len >= 16` for CRC; every other path returns
bit-identical 65C02 software results. 0 kernel bytes.

Cycle proof (`scripts/bench-wpu-mmio.py`, a2emu65 total profile
cycles, x2 deterministic; MMIO result registers seeded in RAM with
host-model values — the emulator models the bus, not the RP2350
die, and STATUS.READY is pre-set as the synchronous model
guarantees; divmod remainder equivalence is proven in the HOST
model tests because RAM cannot rewrite B on exec):

| case | 65C02 sw per op | MMIO per op | speedup |
|---|---:|---:|---:|
| mul32 wide | 2,629 | 260 | 10.11x |
| mul32 small | 2,074 | 260 | 7.97x |
| divmod32 | 4,719 | 292 | 16.15x |
| CRC32 16 B | 2,372 | 412 | 5.75x |
| CRC32 64 B | 9,188 | 1,180 | 7.78x |
| CRC32 255 B | 36,311 | 4,236 | 8.57x |
| CRC16 16 B | 1,558 | 365 | 4.26x |
| CRC16 64 B | 6,022 | 1,133 | 5.31x |
| CRC16 255 B | 23,786 | 4,189 | 5.68x |

Fits: CRC32 sw ~142 cyc/B, MMIO ~16 cyc/B + ~156 fixed; CRC16 sw
~93 cyc/B, MMIO ~16 cyc/B + ~110 fixed. MMIO wins at every measured
length (>= 16 B); the linear-fit cross-over is ~1-2 B, but the SDK
keeps a conservative 16 B dispatch floor because the C call path
(KSTAT cache check, poll) is not in the asm driver. Math MMIO wins
even for small operands in the asm sequence (260 vs 2,074 cyc/op);
the SDK nevertheless gates math to wide operands, per 3.2, until
the C-level dispatch cost is measured on target. Phase 3 callers
(`cksum` etc.) still need the POSIX length-augmented CRC variant
on top of the raw CRC32 stream proven here.

## 5. Limits and attribution

- **Two boots, one completed capture.** A2-1631 attempt 1 aborted (1000-line
  fixture → ~137 M traced cycles in window 0, no `rc` lines); attempt 2
  completed 7 of 10 windows before the runner's wall cap stopped the boot
  after `cksum`. `df`/`diff` therefore remain cited from A2-1618. Both
  containers were removed; 0 leftovers.
- **Persisted guest evidence:** inputs, outputs and `run.log` live under
  `/root/a1618-data` on the Minix volume (the card's Bank-58 `/tmp` tmpfs
  hides host-staged files — see `apple2-profile-binding`); `sync` runs before
  the closing mark so the log survives the stop. All seven executed workloads
  report `rc=0`, and the sha256sum/cksum/awk/rgrep/bsort outputs match host
  oracles. The wall-cap kill leaves the volume dirty (`a2minix fsck rc 1`,
  block 0 identical).
- `aux.b0E`/`aux.b11` can each carry a tool **and** the staged Bank-59 VFS
  dispatcher; the analyzer runs a tool pass and a VFS pass so neither view
  double-counts. `cksum` and `diff` are release tools with no ELF here.
- `%` shares and break-evens are from this card/build; re-verify after any
  kernel or tool rebuild.
