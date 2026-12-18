# Coprocessor Offload Plan (A2-1618, HOST+EMU)

Cycle-weighted `/bin/*` hotspot matrix and the Phase-2/3/4 offload decisions it
gates. One bounded `-nothrottle` MAME `a2prof` capture of the direct
workstation card built at `85a0b86e` (container `a2-1618-prof`, 0 left over),
ten measured commands in ten mark windows, one boot.

- **Card (pinned):** `build/disks/maux-direct-workstation.hdv`, 16,777,216 B,
  sha256 `50ca12cd1b6728408037d7687eddcc1efc0b9ed5c379bda2fe6323920a6b9af4`.
- **Trace:** `build/a1618-mame/run/trace`, 1,037,063,001 B, 20/20 marks,
  **62,214,880 cycles / 18,471,767 instructions** across the ten windows.
- **Harness:** `scripts/test-a1618-mame.sh` (window script
  `scripts/a1618-coproc.msh`, per-window a2prof with the trace-detected
  tool bank: `scripts/a1618-analyze.py`), cross-binary table:
  `scripts/gen-bin-hotspot-map.py --profile-root …/map-feed`.
- **Evidence:** `[internal-coordination]` (ranked.md,
  ranked.json, combined.json, bin-hotspot-map.{md,json}, run logs, self-tests).

## 1. Measured windows

Each window is one command (marks `2k+1 → 2k+2`); it includes the tool's
startup, its VFS/SmartPort reads and the shell's return, which is the real
cost of "running that command". `bank` is the tool's execution bank detected
from the `$C073` write before the tool's own `main()` (every maux binary is
linked at `$0800`, so bank identity cannot come from symbol ranges).

| # | workload | cycles | tool-symbol evidence (flat) |
|---|---|---:|---|
| 0 | `rgrep -c e /tmp/w1k.txt` | 6,451,569 | `add_pattern` 293,369, `main` 143,648 |
| 1 | `bsort /tmp/w1k.txt` | 6,485,912 | `fputc` 119,067, `main` 94,472 |
| 2 | `awk '/e/{n++} END{print n}'` | 7,853,853 | `__memset` 150,651 (interpreter loops not resolved) |
| 3 | `tar -cf /tmp/a1618-w3.tar /tmp/w1k.txt` | 7,149,461 | `archive_path` 260,882, `main` 141,239, `fill_header` 4,870 |
| 4 | `tar -tf /tmp/a1618-w3.tar` | 4,789,234 | `archive_path` 298,195, `main` 134,263 |
| 5 | `sha256sum /tmp/r4k.bin` | 7,936,877 | `cryptmain` 220,522, `prep_write` 177,461, `fputc` 240,658 |
| 6 | `cksum /tmp/r4k.bin /tmp/w1k.txt` | 2,845,990 | release tool, no ELF (see limits) |
| 7 | `lsx -l /tmp` | 10,078,675 | `print_entry` 176,902, `write` 138,574 |
| 8 | `df` | 5,134,145 | `write` 135,286, `__udivmodsi4` 2,910, `__mulsi3` 581 |
| 9 | `diff /tmp/w1k.txt /tmp/w1k2.txt` | 3,489,164 | release tool, no ELF |
| | **total** | **62,214,880** | |

Dispatch-list mapping: `grep→rgrep`, `sort→bsort`, `ls→lsx` (this card also
ships release `grep`/`sort`/`ls`, but only the lab ports have ELFs); `cksum`
and `diff` are release tools with no symbols in this tree; the window totals
and every kernel row are still exact for them.

## 2. Where the 65C02 time goes

Context shares across all windows (a2prof `by_context`): `main` 27.6%,
`lc.main` 22.5%, `aux.b0E` 15.4% (the foreground process bank: its tool, the
bank-59 VFS dispatcher staged into it, and the syscall returns), `aux.b7F`
11.2%, `c8.slot7` 10.1% (A2SD SmartPort card ROM under MAME's `-sl7`),
`aux.b11` 4.4%.

Flat hotspots (all windows, `flat` cycles / calls):

| function | context | flat | % | calls | cyc/call |
|---|---|---:|---:|---:|---:|
| `copy` (bulkio `$E190` byte copy) | `lc.main` | 11,116,307 | **17.87%** | 9,295 | 1,196 |
| A2SD SmartPort ROM | `c8.slot7` | 5,923,386 | 9.52% | 2,968 | 1,996 |
| `main:$1000` (VRES syscall hub) | `main` | 3,539,537 | 5.69% | 17,008 | 208 |
| `copyin_lc` (LC overlay staging) | `lc.main` | 2,006,896 | 3.23% | — | — |
| `mx_cache_miss` (Bank-59 VFS) | `aux.b0E` | 2,664,373 | 4.28% | 11,888 | 224 |
| `__bank59_run` (VFS dispatch) | `aux.b0E` | 2,731,779 | 4.39% | 8,505 | 321 |
| `main:$0100` (bank-switch trampoline) | `main` | 1,143,900 | 1.84% | 48,750 | 23 |
| `tmpfs_bulk_bank` (`/tmp` bank copy) | `lc.main` | 475,567 | 0.76% | — | — |
| `PRDPAR_BYTE` (ProDOS param byte) | `c8.slot7` | 453,105 | 0.73% | 10,069 | 45 |

The RC3 capture's `lc.main:copy` 17.1% (A2-1523) reproduces here at
**17.87%** on an unrelated build — it is the stable #1 hotspot, and its
1,196-cycle mean call shows why: most calls copy <100 B through a
per-call setup.

Cross-binary tool symbols by measured cycles (from
`benchmarks/bin-hotspot-map.md`, `% cycles` = share of the 62,214,880 profiled
cycles): `main` 805,918 (1.30%), `archive_path` 559,077 (0.90%), `fputc`
366,901 (0.59%), `add_pattern` 293,369 (0.47%), `cryptmain` 220,522 (0.35%),
`prep_write` 177,461, `print_entry` 176,902, `__memset` 152,292,
`write` 152,247, `maux_mkpath` 104,261, `processblock` 65,505, `list_dir`
55,102. Even the hottest single tool function is 1.3%: **the wallet is in the
kernel/flat copy and VFS paths, not in per-tool arithmetic.**

## 3. Slot-I/O model and break-even math

Guest cost of moving one byte over an I/O slot (measured or checked-in):

| path | cycles/byte | source |
|---|---:|---|
| `cogs.drv` 8× unrolled MMIO loop | **11.5** | A2-949 (playbook row 5) |
| `COPYIN_LC` 4× bank copy | 12.25 | A2-909 |
| `COPYIN`/`COPYOUT` pair | 12.8–14.5 | A2-1057 |
| `bulkio` copy (the 17.9% routine) | 15.0 + 177/call | A2-1057 |
| `PRC_STMP_BANK` 16× unroll | 11.46 | A2-1186 |
| A2FPGA DMA model (target) | **2–4**, ~200 setup | this plan |
| WPU `$C0nX` fast-MMIO model (target) | **4–6**/access, 10 accesses per 32-bit op | this plan |

Break-even is **N > T_setup / (c_sw − c_io)**; the per-op form compares
`T_sw(op)` against `T_setup + k·c_slot` with the RP2350's own latency hidden
behind the poll.

### 3.1 A2FPGA bulk copy — **winner, Phase 4**
`lc.main:copy` is 11.12 M cycles (17.87%) at 1,196 cycles/call for a mean
~80–100 B. DMA at 200 setup + 3 cyc/B: a 90 B call goes 1,196 → ~470 cycles
(**−61%**); break-even **N ≈ 200/(12.25−3) ≈ 22 B**, so every call wins.
Target: `firmware/wpu-fpga/` bulkio/DMA with the 65C02 fallback being exactly
today's `copy`. At the observed call mix this is worth **~6–7 M cycles** over
the same workload — an order of magnitude more than every tool-local
candidate combined.

### 3.2 WPU fast MMIO 32-bit math — **conditional, Phase 2**
Measured software cost in these windows: `__udivmodsi4` **5,441 / 30 calls =
181 cycles/op**, `__mulsi3` 4,097 flat (w1/w7/w8), `__udivhi3` 2,846 flat for
one call, `__umodhi3` 1,245. Operand-size mix matters: these are mostly small
values, where LLVM-MOS's shift-subtract loops already win. Model of the
proposed path: 32-bit mul = 4 operand stores + 4 result loads + 2 control
strobes ≈ 10 slot accesses at 4–6 cycles + ~60 cycles call/marshal ≈
**100–180 guest cycles per op**. Therefore:
- `__udivmodsi4` at 181 cycles/op is **at break-even** — a fast MMIO path may
  save nothing unless the operands are large (worst-case calls are 500+).
- `__mul` with large operands and `__udivmoddi4`-class 64-bit helpers win;
  small-operand callers must stay on the fallback.
Phase 2 must publish a per-op A/B over operand-mix buckets, not a single mean,
and gate dispatch on the capability bit **and** the operand width.

### 3.3 Streaming CRC16/CRC32 — **winner, Phase 2/3**
No per-byte cksum number survived this capture (see limits), so use the
checked-in checksum measurements: `net.c` CRC 4×-improved by a byte table
(A2-956), `checksum65.s` folds cut 41–58% at 64–576 B (A2-1030). At a
conservative 20 cyc/B software, WPU streaming at 200 setup + 6 cyc/B breaks
even at **N ≈ 200/(20−6) ≈ 15 B** and is 2–3× faster on the 1–4 KiB files
the tools actually checksum. `cksum`/CRC32 callers are `/bin` tools, so this
is SDK-level (`wpu_svc.c`), 0 kernel bytes.

### 3.4 CoGS SHA-256 (`HASH $30`) — **winner for large inputs, Phase 3**
The capture's `sha256sum` window is a workload miss (no `sha256_*` rounds
executed; see limits), so the software baseline is not from this run. The
CoGS card is an RP2350 (fw 1.51) whose SHA-256 runs on the MCU, while the
transport is the measured 11.5 cyc/B `cogs.drv` path. For a 4 KiB input:
offload ≈ 4,096×11.5 + setup ≈ 47 k+ cycles; the 65C02 sbase path is
several times that, so break-even is **N ≈ 64–128 B** even before the digest
return (32 B). Keep the existing sbase CoGS fallback (patch 0008) and extend
it to a WPU CRC/SHA stream when CoGS is absent.

### 3.5 Below break-even / non-winners
- **`tar` header checksum** — after A2-1080 the ustar header sum is already
  ~12 cyc/B; the whole `tar -cf` window is 7.15 M cycles but only `fill_header`
  4,870 flat is checksum work. Offload overhead would exceed it.
- **`bsort`/`rgrep`/`awk`/`diff`** — data-dependent compare/parse/interpreter
  loops with no homomorphic slot operation. Their window time is dominated by
  `lc.main:copy`, VFS and SmartPort, which the copy/CRC items already address.
- **`lsx`/`df`/`print_entry` formatting** — I/O and formatting bound; 0.28%
  of cycles in `print_entry`, no arithmetic of consequence.
- **`__udivmodsi4` small-operand callers** — at 181 cycles/op, below the
  conservative WPU marshal model; dispatch on operand class or leave alone.
- **`main:$1000` VRES hub / `$0100` trampoline** (208 and 23 cycles/call) —
  a kernel ABI cost; no coprocessor can absorb a mode switch.

## 4. Phase recommendations (what this authorizes)

1. **Phase 2 (WPU):** implement the `$C0nX` fast-MMIO window for 64-bit
   `mul`/`div` and **streaming CRC16/CRC32 first** — the CRC item has a large
   per-byte margin; publish operand-bucketed `vrEmu6502` A/B for the math
   helpers before claiming them. Keep the capability bit + 0-cost fallback.
2. **Phase 3 (SDK callers):** `wpu_svc.c` auto-detect via `SYS_KSTAT`;
   wire `cksum`/CRC32 and the SHA path (CoGS `HASH`, else WPU stream); leave
   `bsort`/`rgrep`/`awk` alone (below break-even); re-measure `sha256sum`
   with an input-visible workload before touching it.
3. **Phase 4 (A2FPGA):** the DMA copy/fill/scroll engine is the single
   largest win (17.87% at 22 B break-even). Model it against `lc.main:copy`
   exactly as measured here (1,196 cycles/call, mean ~90 B), not against a
   theoretical block size.

## 5. Limits and attribution

- **One boot**, no result.json (the runner stops MAME at mark 20), so the
  guest screen was not captured; per-command output files live in the card's
  Bank-58 `/tmp` and do not survive shutdown.
- **Workload misses, disclosed:** the `sha256sum` window executed
  `cryptmain`/`prep_write`/`fputc` but **no `sha256_*` rounds**, and the
  `cksum`/`diff`/`bsort`/`awk` windows show startup + read paths at most; the
  fixtures were staged into the disk's `/tmp`, which the guest overlays with
  its tmpfs, so the tools' input files were not reliably visible. Their
  window totals, context rows and kernel attribution are valid; **no
  per-byte software cost is claimed from them.**
- `aux.b0E` carries both the foreground tool and the staged Bank-59 VFS
  dispatcher; the analyzer keeps two attribution passes (tool ELF and
  b59) so neither double-counts the other.
- `%` shares and break-evens above are from this card/build; re-verify after
  any kernel or tool rebuild.
