# Sequential Minix2/`tmpfs` → Slot-1 WPU cycle and data-copy ledger (`4abcc71c`)

- **Task:** A2-3763 (`P1-FS-THROUGHPUT-CYCLE-LEDGER`, `Refs: gh#12`), measurement/design audit only.
- **Base:** `4abcc71c5a18e698b0243e9ba72dbbec723c5106` (`git-host/main`).
- **Evidence labels:** **EMU** = MAME `apple2ee` trace/profiler run with a host Slot-1 WPU bridge; **HOST** = native host builds/tests; **PHYSICAL** = quoted from `coordination/evidence/a2pico2-REDACTED_DEVICE_ID/PHYSICAL-WOZIX-OS-QUAL-4abcc71c.md` (`a2e0`, W65C02 1.023 MHz).
- **Scope:** sequential 512 B reads from Minix2 (`/root/q64k.bin`) and `tmpfs` (`/tmp/q16k.bin`) through `wpu_s1_sha256_update` to the Slot-1 WPU stream port. No kernel or SDK production code was changed.

## 1. Executive summary

- **100.00% of the measured guest cycles are attributed** to named functions/loops in every mark window (sum of symbolized function flat cycles equals the window total exactly; unattributed residual **0.00%**, target was <5.0%). The dominant loops/glue are fully mapped to instructions and source files.
- **EMU marginal steady-state cost per 512 B block** (derived by differencing a 64 KiB/16 KiB window against a 512 B window of the same command; fixed per-command overhead cancels):
  - **Minix2 → WPU: `75,400 cycles / 512 B` (`147.3 cyc/B`) = `6.78 KiB/s` EMU.** PHYSICAL Minix2 WPU marginal is `6.82 KiB/s` (`75,020 cycles/block` at 1.023 MHz), a 0.5% match.
  - **`tmpfs` → WPU: `57,531 cycles / 512 B` (`112.4 cyc/B`) = `8.89 KiB/s` EMU.** PHYSICAL `tmpfs` WPU marginal from the receipt table is `7.06 KiB/s` (`72,463 cycles/block`); the EMU-vs-PHYSICAL gap and its SmartPort/measurement caveats are quantified in §2.3.
- **Every 512 B payload is copied 5 times on Minix2 and 3 times on `tmpfs`** (counting the SmartPort firmware write, RAM-to-RAM copies, and the userland FIFO store; §4). Minix2 performs three RAM-to-RAM copies through the LC copy engine (`24,719 cycles/block`, 1,596 B moved/read, 3.1× amplification); `tmpfs` performs two (`16,489 cycles/block`, 1,062 B moved/read, 2.1× amplification).
- **The single largest removable CPU cost is the userland WPU FIFO staging loop** (`aux.b11:s1_exec`, `41.5 cyc/B`, `21,769 cycles/block` = 28.9% Minix, 37.8% `tmpfs`), not a filesystem primitive. Rewriting it as a 256 B-page `(zp),y` loop is a userland-only 0-kernel-byte change with a projected **−14,550 cycles/block** (Minix → `8.40 KiB/s`, `tmpfs` → `11.90 KiB/s`).
- Reaching the **20 KiB/s objective (`25,575 cycles/block`)** requires stacking all four structural workstreams (direct transfers, bank/chunk amortization, larger-chunk/direct-stream syscall, plus the userland FIFO rewrite), at the optimistic end for Minix2 and with additional `tmpfs` backend work for `tmpfs`. The **40 KiB/s stretch goal (`12,788 cycles/block`) is not reachable in software on a 1.023 MHz 65C02** with the current one-byte FIFO port and software-driven card/FS loops: just the three unavoidable byte loops (SmartPort transfer 15 cyc/B + one RAM copy ≈10 cyc/B + FIFO staging ≈9 cyc/B) cost `34 cyc/B = 17,408 cycles/block`, already 36% above the 40 KiB/s budget before VFS, syscalls, bank switching or IRQs.

## 2. Method, fixtures and validation

### 2.1 Mark-window fixture (EMU)

A scratch copy of the built `4abcc71c` workstation card (`build/a2-3763/card-staged.hdv`, SHA-256 `e37c3f92f0df3617ea0823effb55a2ee05f98c54f76b831c604e38dc5ad76dd5`) was booted in MAME (`-nothrottle`, `apple2ee`, `target` profile with slot 7 `a2sd`, slot 1 served by the host WPU bridge). The staged `/root/a23763.msh` (290 B) ran one command per mark pair:

| Window | Marks | Command | Payload |
|---|---|---|---|
| W0 | mark 1 → 2 | `sha256sum /root/q64k.bin` | 64 KiB Minix2 `/root/q64k.bin` |
| W1 | mark 3 → 4 | `sha256sum /tmp/q16k.bin` | 16 KiB `tmpfs` `/tmp/q16k.bin` (copied from `/root`) |
| W2 | mark 5 → 6 | `sha256sum /root/q512.bin` | 512 B Minix2 `/root/q512.bin` |
| W3 | mark 7 → 8 | `sha256sum /tmp/q512.bin` | 512 B `tmpfs` `/tmp/q512.bin` (copied from `/root`) |

Additional fixed activity before mark 1 (`cp` of fixtures, `sha256sum /root/q512.bin`, `mkmark`) is outside all windows. The full script also ends with `echo A23763-DONE; sync; shutdown`. Fixtures are `xorshift32` binaries with host SHA-256 `q64k=2b69753bf2f575ecbd772294257282f1bb182111d579fe4ce66a5fd03ca7854a`, `q16k=125297f178a1a2dfe6d8eb07b0544178d15928f75eac2b136942c293ced608ae`, `q512=e9fda68f3e6f12df26ad473449c949fb6a47bb31ee96f4f6d5127973a3d5678f`.

Two MAME captures were made (the 2-boot cap is fully consumed). Run 2 (`build/a2-3763/run2/`, `trace` 495.0 MB, `result.json` `complete:true`, 12,152 frames, 202.53 s EMU, 61.91% speed) captured all marks 1–8; run 1 captured marks 1–6 only because its idle watchdog (`A2_POST_FRAMES=3000`) expired 0.5 s before mark 7. **W0–W2 cycle totals are identical between run 1 and run 2**, so run 2 windows are used throughout.

Mark-to-mark EMU durations in run 2: W0 `14.411 s`, W1 `6.679 s`, W2 `5.040 s`, W3 `4.934 s`. Fixed per-command overhead dominates the 512 B windows (≈4.9–5.0 s); the marginal slopes isolate the per-block cost.

### 2.2 Slot-1 WPU bridge validation (EMU/HOST)

Because MAME has no Slot-1 WPU device, `build/a2-3763/hil/a23763_slot1_bridge.c` (HOST native) was attached through `emulator/mame/wpuhil.lua` (`A2_WPUHIL_SLOT=1`). It compiles and runs the real portable fast-plane model `firmware/wpu-rp2350/src/wpu_a2pico2_slot1_fast.c` (DEVselect `$C090–$C09F`, FIFO `$C096`, STATUS `$C094`, CTRL START `0x80`/RESET `0x01`, 4096 B staged-input cap) and applies the A2-3672 measured poll latency (21 polls for a ≤1 KiB SHA op, 27 for CRC). HOST self-test produced two SHA-256 streaming digests equal to Python `hashlib`.

Run 2 bridge results (`build/a2-3763/hilrun2/bridge.log`):

- `starts=170 finals=4 reg_reads=3734 reg_writes=83635 fifo_wr_bytes=82946 fifo_rd_bytes=129 devsel_rd=334 devsel_wr=83635`.
- Four streams: `2b69753b…` (q64k), `125297f1…` (q16k), `e9fda68f…` twice (`/root/q512.bin` and `/tmp/q512.bin`); all stop with `OP_START op=4 len=512` chunks and `op=5` final; OP values are `3=INIT`, `4=UPDATE`, `5=FINAL`.
- Start count `170 = 130+34+3+3` matches `s1_exec` call counts for INIT + UPDATEs + FINAL.

**Unresolved bridge pre-mark anomaly (disclosed):** before mark 1 the instrumented bridge logged two `CTRL_WR 0x00` writes, one `CTRL_WR 0x80` that left STATUS `0x22` (`ERR|LENGTH`), one rejected `OP_START_IGNORED op=0 len=0`, then `CTRL_WR 0x01`/`CTRL_RESET`, after which the first accepted `CTRL_WR 0x80 status=0x40` + `OP_START op=3` starts the q64k stream. The pre-mark `sha256sum /root/q512.bin` produced no stream/fallback digest in the bridge log. This is outside all eight marked windows (which have four exact digests and no further CTRL writes), and no further MAME boot is available to pin the guest caller; it does not affect the per-512 B ledger, which is measured entirely inside marks 1–8.

### 2.3 PHYSICAL baseline and EMU-vs-PHYSICAL reconciliation

**PHYSICAL (quoted/derived from `PHYSICAL-WOZIX-OS-QUAL-4abcc71c.md`)** — Wozix `4abcc71c` on `a2e0`, W65C02 1.023 MHz, Slot-1 A2Pico2 firmware `412f79da`, 512 B chunk:

| PHYSICAL measurement | Raw receipt values | Implied per 512 B | Implied throughput |
|---|---|---|---|
| Minix2 `cat > /dev/null`, warm marginal (`64k−4k = 60 KiB`) | `7.93−0.85 = 7.08 s` | `59.0 ms` = `60,357 cyc` | **8.47 KiB/s** |
| Minix2 Slot-1 WPU SHA-256, warm marginal (`60 KiB`) | `15.98−7.18 = 8.80 s` | `73.33 ms` = `75,020 cyc` | **6.82 KiB/s** |
| `tmpfs` `cat > /dev/null` marginal (`16k−4k = 12 KiB`) | `1.80−0.65 = 1.15 s` | `47.92 ms` = `49,019 cyc` | **10.43 KiB/s** (assignment notes ≈10.9; ±0.01 s timer rounding gives 10.3–10.9) |
| `tmpfs` Slot-1 WPU SHA-256 marginal (`12 KiB`) | `8.80−7.10 = 1.70 s` | `70.83 ms` = `72,463 cyc` | **7.06 KiB/s** |

Guest `/bin/time` user-time deltas: Minix2 WPU `4.46−1.43 = 3.03 s / 60 KiB` = `25,810 cycles/block` (`50.4 cyc/B`), consistent with `s1_exec` (21,769) plus userland wrapper; `tmpfs` WPU `2.25−1.58 = 0.67 s / 12 KiB` = `28,559 cycles/block`. Guest `sys` time is reported as `0.00`, so PHYSICAL guest time cannot separate kernel/IRQ cycles from wall time.

**Reconciliation and SmartPort latency delta:**

1. **Minix2 total WPU slope matches within 0.5%:** EMU `75,400 cyc/block` (`6.78 KiB/s`) vs PHYSICAL `75,020 cyc/block` (`6.82 KiB/s`). The total validates the EMU model end-to-end.
2. **The split inside Minix2 does not match one-for-one, and must be treated as a trust boundary:** EMU's slot-7 `a2sd` is a ProDOS block device with its own firmware, not the physical Slot-5 A2Pico2 SmartPort/A2retroNET card. EMU's measured a2sd transfer loop is `15 cyc/B` (`7,680 cyc` per 512 B) + `1,119` firmware/protocol = `8,799 cyc/block` (`9,423 cyc/read` after metadata zone misses). In PHYSICAL, the marginal Minix2 null-cat path is `60,357 cyc/block` while EMU's Minix2 non-WPU components sum to `53,631 cyc/block` (`75,400 − 21,769`), i.e. EMU filesystem/non-FIFO work is `~6,726 cyc/block` faster than the PHYSICAL null-cat slope; conversely the PHYSICAL WPU-only increment from subtracting null-cat is only `14,663 cyc/block` vs EMU's `21,769`. The PHYSICAL null-cat and WPU runs use different binaries/paths (`cat > /dev/null` adds a `/dev/null` write per chunk; `sha256sum_fd` does not), so that subtraction is not a clean decomposition. EMU's SmartPort transfer cost and the physical card's wait/transfer latency should be separated with a physical trace on `a2e0` before trusting the a2sd-cycle projection as PHYSICAL.
3. **`tmpfs` EMU is ~26% faster than the PHYSICAL receipt slope** (`57,531` vs `72,463 cyc/block`). The `tmpfs` data path touches only CPU/RAM bank switches and the same shipped code; plausible contributors are the single 24-block PHYSICAL subtraction (fixed intercept ≈6.5 s, 0.01 s timer quantization, file placement/page layout inside b58 versus the EMU copy of `/root/q16k.bin`), and `/dev/null` write differences in the null-cat baseline. EMU `tmpfs` still correctly shows the expected 31% advantage over Minix2; PHYSICAL WPU shows only 3.5%. Treat the EMU option rankings as structural CPU-cycle estimates; re-measure any chosen change on `a2e0`.
4. **EMU fixed per-command intercept** is ≈`5.0 M cyc` (`4.9 s`) vs PHYSICAL ≈`6.5 s`; both are dominated by loader/msh/lease work and are excluded from marginal throughput.

## 3. Complete guest cycle ledger (EMU, 100% attribution)

Tooling: `a2prof` on sliced traces (`build/a2-3763/slices2/window{0..3}.trace`) plus a custom `profprobe` using `internal/prof`. Symbols combine generated kernel `.lbl` from `scripts/a2947-labels.py` (3,072 labels from `build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt`), LC window claims (`$E000–$E0C0` copyin, `$E100–$E200` bulkio on `lc.main` and `lc.aux.b*`), `build/direct/obj/*.lbl`, and real LLVM-MOS ELF symbol sizes for `b59`, `b58`, `sha256sum`, `msh`, and `mshwrap` (`aux.b03` was proved to be `mshwrap` by byte-identical bank-3 trace execution and card `/bin/msh` hash). `A2_PROFILE_MEM=io` was kept throughout.

### 3.1 Absolute mark-window ledger (100% cycles)

Every function's flat cycles sum to the window total; residual is **0 cycles (0.00%)**.

| Module | W0 q64k Minix | W1 q16k tmpfs | W2 q512 Minix | W3 q512 tmpfs |
|---|---:|---:|---:|---:|
| Kernel LC main | 3,859,438 (26.21%) | 1,089,220 (15.96%) | 559,195 (10.86%) | 541,405 (10.74%) |
| `sha256sum` userland | 3,327,731 (22.60%) | 1,182,472 (17.33%) | 493,750 (9.59%) | 491,810 (9.76%) |
| `a2sd`/SmartPort firmware (slot 7) | 1,970,976 (13.38%) | 756,714 (11.09%) | 774,312 (15.04%) | 756,714 (15.01%) |
| Kernel main other (K_CPY/entry2/bankcopy/syscall/IRQ/loader) | 1,697,838 (11.53%) | 1,315,592 (19.28%) | 1,250,121 (24.28%) | 1,219,846 (24.20%) |
| Minix2 VFS (Bank 59 / `aux.b7F`) | 1,574,155 (10.69%) | 527,802 (7.73%) | 486,684 (9.45%) | 465,554 (9.24%) |
| Kernel main pages (`$0100/$1000/$1100/$1200/$BF00`) | 1,143,754 (7.77%) | 604,393 (8.86%) | 440,893 (8.56%) | 443,322 (8.79%) |
| `msh` userland (`aux.b0F`) | 847,699 (5.76%) | 827,590 (12.13%) | 858,066 (16.66%) | 830,554 (16.48%) |
| `tmpfs` VFS (Bank 125 / `aux.b7D`) | 232,720 (1.58%) | 479,086 (7.02%) | 232,720 (4.52%) | 254,305 (5.04%) |
| Kernel LC aux/bank | 37,745 (0.26%) | 23,288 (0.34%) | 20,554 (0.40%) | 19,183 (0.38%) |
| `mshwrap` userland (`aux.b03`) | 33,518 (0.23%) | 18,393 (0.27%) | 33,512 (0.65%) | 18,393 (0.36%) |
| **Total cycles / instructions / functions** | **14,725,574 / 4,290,031 / 1,013** | **6,824,550 / 2,024,040 / 1,000** | **5,149,807 / 1,531,282 / 1,005** | **5,041,086 / 1,498,608 / 1,002** |

All four module columns sum exactly to their totals (`14,725,574`, `6,824,550`, `5,149,807`, `5,041,086`).

**Symbol coverage proof (flat cycles, descending):**

| Window | Functions for 50% | 80% | 90% | **95%** | 99% | Total attributed | Unattributed |
|---|---:|---:|---:|---:|---:|---:|---:|
| W0 | 3 | 25 | 66 | **142** | 329 | 14,725,574 / 14,725,574 | **0 (0.00%)** |
| W1 | 9 | 42 | 101 | **185** | 388 | 6,824,550 / 6,824,550 | **0 (0.00%)** |
| W2 | 12 | 54 | 123 | **210** | 422 | 5,149,807 / 5,149,807 | **0 (0.00%)** |
| W3 | 12 | 52 | 118 | **202** | 407 | 5,041,086 / 5,041,086 | **0 (0.00%)** |

Top flat functions per window (EMU cycles, % of window):

| Function | W0 | W1 | W2 | W3 | Meaning |
|---|---:|---:|---:|---:|---|
| `lc.main:copy` | 3,369,703 (22.88%) | 727,235 (10.66%) | 230,400 (4.47%) | 216,076 (4.29%) | LC bulk bank copy engine (`$E190–$E1FD`) |
| `aux.b11:s1_exec` | 2,787,456 (18.93%) | 697,632 (10.22%) | 22,793 (0.44%) | 22,793 (0.45%) | Slot-1 WPU FIFO staging/poll |
| `c8.slot7:$CA00` | 1,788,192 (12.14%) | 686,538 (10.06%) | 702,504 (13.64%) | 686,538 (13.62%) | `a2sd` ROM block-transfer loop |
| `main:$1000` | 745,711 (5.06%) | 394,831 (5.79%) | 282,426 (5.48%) | 284,826 (5.65%) | VRES, `dv_mli`, `vfs_irq_gap` |
| `aux.b7F:xfer` | 471,872 (3.20%) | 171,478 (2.51%) | 153,977 (2.99%) | 149,406 (2.96%) | Bank-59 P1 chunk copy loop |
| `aux.b7F:__bank59_run` | 298,847 (2.03%) | 102,258 (1.50%) | 91,163 (1.77%) | 88,618 (1.76%) | VFS request entry/exit |
| `aux.b0F:strlen` | 286,802 (1.95%) | 278,762 (4.08%) | 286,804 (5.57%) | 278,762 (5.53%) | msh lexer/parser |
| `main:$0100` | 225,702 (1.53%) | 126,129 (1.85%) | 93,407 (1.81%) | 93,880 (1.86%) | Page-1 P1/COPYIN/COPYOUT helpers |
| `aux.b11:print` | 154,962 (1.05%) | 154,651 (2.27%) | 156,002 (3.03%) | 156,002 (3.09%) | digest formatting/output |
| `aux.b0F:kw_at` | 118,490 (0.80%) | 118,490 (1.74%) | 118,490 (2.30%) | 115,000 (2.28%) | msh keyword scan |
| `lc.main:copyin_lc` | 298,264 (2.03%) | 269,497 (3.95%) | 265,956 (5.16%) | 261,736 (5.19%) | COPYIN page/keyword copy |
| `aux.b11:__memset` | 112,793 (0.77%) | 112,793 (1.65%) | 112,793 (2.19%) | 112,793 (2.24%) | CRT/init zeroing (once) |
| `aux.b0F:strchr` | 107,174 (0.73%) | 107,184 (1.57%) | 107,184 (2.08%) | 103,531 (2.05%) | msh separator scan |
| `aux.b0F:compound_kind` | 70,600 (0.48%) | 70,600 (1.03%) | 70,600 (1.37%) | 68,482 (1.36%) | msh compound parsing |

### 3.2 Marginal per-512 B ledger (slope, fixed overhead cancelled)

Derived exactly from the four windows:

- **Minix2:** `(W0 − W2) / (128 − 1) = (14,725,574 − 5,149,807) / 127 = 75,399.74 cyc/512 B` → `147.27 cyc/B`, `6.78 KiB/s` @1.023 MHz.
- **`tmpfs`:** `(W1 − W3) / (32 − 1) = (6,824,550 − 5,041,086) / 31 = 57,531.10 cyc/512 B` → `112.37 cyc/B`, `8.89 KiB/s` @1.023 MHz.

| Component (marginal function groups) | Minix2 cyc/512 B | Minix2 % | `tmpfs` cyc/512 B | `tmpfs` % |
|---|---:|---:|---:|---:|
| Userland WPU FIFO staging + poll (`aux.b11:s1_exec`) | 21,769.0 | 28.9% | 21,769.0 | 37.8% |
| LC copy engine (`lc.main:copy`: RAM copies + metadata) | 24,718.9 | 32.8% | 16,489.0 | 28.7% |
| `a2sd`/SmartPort firmware transfer/protocol | 9,422.6 | 12.5% | 0.0 | 0.0% |
| Minix2 VFS Bank 59 (`aux.b7F:*`) | 8,562.8 | 11.4% | 2,008.0 | 3.5% |
| `tmpfs` VFS Bank 125 (`aux.b7D:*`) | 0.0 | 0.0% | 7,251.0 | 12.6% |
| Kernel main pages (`$1000/$0100/$1100/$1200/$BF00`) | 5,534.3 | 7.3% | 5,195.8 | 9.0% |
| Kernel main other (K_CPY/entry2/bankcopy/IRQ/syscall glue) | 3,525.3 | 4.7% | 3,088.6 | 5.4% |
| Kernel LC other (COPYIN/file_copy/tmpfs/P1 dispatch/bulk IRQ) | 1,267.3 | 1.7% | 1,182.4 | 2.1% |
| Kernel LC aux/bank | 135.4 | 0.2% | 132.4 | 0.2% |
| `sha256sum` userland other (`sha256sum_fd/read/call/maux_syscall`) | 546.0 | 0.7% | 510.4 | 0.9% |
| `msh` userland (window-context residual) | −81.6 | −0.1% | −95.6 | −0.2% |
| **Total** | **75,399.7** | **100.0%** | **57,531.1** | **100.0%** |

Breakdown of the largest rows (all values are EMU slope cycles per 512 B read):

- **`lc.main:copy` cost model (derived):** `14.49 cyc/B + 130.8 cyc/call` (residuals within ±4.3k cycles across the four windows). Minix2: `1,596.3 B` copied and `12.28` calls/read (three 512 B data passes = 1,536 B + ≈60 B metadata), `24,719` cycles. `tmpfs`: `1,062 B` and `10.0` calls/read (two 512 B passes = 1,024 B + ≈38 B metadata), `16,489` cycles. The inner loop at `$E1DD–$E1F0` is `cli / lda src,x / sta dst,x / inx / bne` with page-bump/loop tail; annotation W0 shows `213,308` byte iterations and `2,261` page bumps.
- **`aux.b11:s1_exec`:** `41.53 cyc/B` inner push loop (`lda ($02) / sta $C096 / inc $02 / ldy #$ff / dec $04 / cpy $04 / bne / bra`; computed 21,265 cycles/512 B) + ≈504 cycles control and `21` modeled STATUS polls (`lda $C094` 21 times for the UPDATE op). `s1_exec` call counts: W0 130 (128 UPDATE + INIT + FINAL), W1 34, W2/W3 3 each; marginal slope is one 512 B UPDATE per block. W0 annotation counts: 65,536 FIFO writes, 65,536 pointer increments, 2,730 STATUS polls (`21 × 130`).
- **`a2sd`/SmartPort:** `9,422.6 cyc/block` = `1.071 blocks/read × 8,799 cyc/block`; each 512 B block is `7,680` cycles of device-to-RAM loop (`15 cyc/B`, `sta ($44),y` style ROM loop at `$CA00`, annotated `88` calls per 512 B read in W2) plus `1,119` firmware/protocol. The extra `0.071` blocks/read is metadata zone traffic (`mx_cache_miss` 0.535 misses/read × 2 blocks/miss; see VFS).
- **Minix2 VFS (`aux.b7F`, `8,562.8`):** `xfer` 2,503.1; `__bank59_run` 1,635.3; cache/zone lookup `mx_zone_at` 613.7 + `mx_zone_slot` 512.7 + `mx_cache_miss` 538.1 + `mx_cache_fetch` 429.4 + `by_ref` 153.0 + `ref_node` 114.0 + `mx_touch` 91.8 + `mx_flush_slot` 78.2 + `mx_copy` 26.9 + `bufchk` 26.8 + `mx_cache_get` 11.6 + `mx_read_inode` 8.5 + `lookup_child` 7.7 + `cache` 33.0 ≈ 2,640; `bank59_body` 486.0; `chkw` 470.9; `xfer_done` 111.0; `pd_cout` 90.0; `b59_read_blk512` 72.8; `tmpfs_route` 66.0; `allowed` 66.0; `eof_of` 59.0; `reply` 49.0; `xfer_args` 46.0; `pd_cin` 37.0; `pd_zone_src` 33.9; `b59_copy_in` 33.8; `mx_perm` 33.5; `mnt_use` 27.0; `wr16` 21.0; `b59_copy_out` 16.0; remaining ≤10k each (`mx_dirfind`, `mx_dir_scan`, `mx_lookup`, `opnd`, etc.). `mx_cache_miss` slope = `0.535/read` (W0 72 misses vs W2 4 fixed; one data zone per two reads plus ~0.07 metadata misses/read); `mx_zone_at` `1.13/read`; `xfer`/`chkw` are the Bank-59 stub chunk loop over `RW_CHUNK=128` and its range checker.
- **`tmpfs` VFS (`aux.b7D`, `7,251.0`):** `transfer` 2,148.0; `xfer` 2,012.0; `backend_call` 1,595.9; `backend_entry` 929.0; `chkw` 420.0; `allowed` 104.0; `b59_copy_out` 24.0; `b59_copy_in` 22.0. `read_path` is a fixed 54,504 cycles/command (path/lease walk; slope 0); the sequential data page-map/pointer arithmetic is inside `transfer` + `xfer` + `backend_call`. `tmpfs` backend calls: W1 62 vs W3 31 → one data backend call per block (`31/31`) plus fixed lease calls.
- **Kernel main pages (`5,534.3` / `5,195.8`):** `main:$1000` 3,647.9 / 3,548.5 (mostly `vfs_irq_gap`: 17.46 calls/block Minix, 16.97 `tmpfs`; per-call ≈197 cycles = 6-byte `K_CPY_PROC..K_CPY_ERR` save/restore at `$1085/$1099`, `RWBANK` set, `cli/nop/sei`), `main:$0100` 1,041.7 / 1,040.3 (page-1 P1 dispatch / COPYIN/COPYOUT), `main:$1100` 565.7 / 510.0, `main:$1200` 276.0 / 94.0, `$BF00` 3.0 / 3.0.
- **Kernel main other (`3,525.3` / `3,088.6`):** top functions `_nf2` 275.8/221.5, `TTY_TICK` 253.9/203.9, `MAIN_IRQ_SHIM` 150.8/109.7, `ozunid_13` 123.0/148.9 (K_CPY tail), `_nf1` 126.9/102.3, plus syscall/parameter marshalling (`PADV_FL_PTRS` 84, `KRN_ENTRY` 53.4, `PCPI_CALLPARM` 51.4, `PCPO_PARM_LEN` 51, `PRC_FILE_BULK` 36, `PMLI_RD_CALL` 34, `PRC_SEL_CRBNK` 28.3, etc.), IRQ/serial/TTY/scheduler (`SER_GATE`, `SER_POLL`, `SER_TICK`, `NET_ISR`, `[irq entry]`, `SCH_TICK`, `SCH_WAKECHK`, `RUNQ_POP/PUSH`, ...). This is the kernel syscall/IRQ/scheduler glue remainder.
- **Kernel LC other (`1,267.3` / `1,182.4`):** `tmpfs_bulk_bank` 499.0/476.1; `copyin_lc` 254.4/250.4; `tmpfs_cpx_bank` 172.5/168.7; bulk IRQ/return (`irq` 75.4/54.2, `bulk_irq_entry` 69.3/63.9, `irq_return` 65.9/46.3); `file_copy` 72.0/72.0; `vfs_copy` 52.4/50.9; `vfs_firmware` 6.4/0.
- **`sha256sum` other (`546` / `510`):** `sha256sum_fd` 286, `read` 171, `call` 71, `maux_syscall` 26, print residual −8/−44.

### 3.3 Per-block operation counts (EMU slope)

| Event | Minix2 / 512 B | `tmpfs` / 512 B | Evidence |
|---|---:|---:|---|
| User `read()` syscall (512 B) | 1.0 | 1.0 | `sha256sum_fd` 1 call/block; `read` calls W0 132 vs W2 5 |
| WPU `s1_exec` UPDATE ops (512 B) | 1.0 | 1.0 | `s1_exec` count deltas 127/127, 31/31 |
| SmartPort 512 B block reads | 1.071 | 0 | `a2sd` loop; `mx_cache_miss` 0.535 × 2 |
| `lc.copy` calls / bytes | 12.28 / 1,596 B | 10.0 / 1,062 B | cost-model fit, §3.2 |
| Bank/mapping switch stores (`BANKSEL`/`RAMRD`/`RAMWRT`/`ALTZP`/`80STORE`/card RAM) | **≈136** | **≈127** | annotated instruction-slope sum, §4.3 |
| `P1_MAINCALL` / `vfs_irq_gap` entries | 17.46 | 16.97 | `main:$1000` / `vfs_copy` annotation counts |
| `tmpfs` backend calls | 0 | 1.0 | `backend_entry` W1 62 vs W3 31 |
| WPU STATUS polls | 21 | 21 | `s1_exec` model/A2-3672, `$C094` reads |

## 4. Byte-copy and data-path ledger

### 4.1 Minix2 path (5 byte passes per 512 B payload)

| # | Stage | Code / addresses | Bytes per 512 B | Cycles/block (EMU) | Loop / notes |
|---|---|---|---:|---:|---|
| 1 | SmartPort block → Main bounce | slot 7 ROM `c8.slot7:$CA00` loop; `SP_BOUNCE=$0800` | 512 data (+≈36 metadata amortized) | 9,423 (incl. protocol; 1.071 blocks) | device read + `sta ($44),y`; `7,680 cyc` data loop = 15 cyc/B + 1,119 protocol/block |
| 2 | Main bounce → Bank 59 zone cache | `b59_read_blk512` → `b59_copy_in` → `xfer`/`chkw` → P1 `COPYIN`/`lc.copy` | 512 (4×128 B chunks) | ~8,000 in copy/xfer/VFS | `b59stub.s` `xfer` chunks at `RW_CHUNK=128`; `chkw` bounds `$0200..$C000`; `lc.copy` byte loop |
| 3 | Bank 59 cache → Main `PMLI_XFER_BUF=$B800` | `b59_copy_out`/`pd_cout`/`reply` → P1 `COPYOUT`/`lc.copy` | 512 (4×128 B) | ~8,000 in copy/xfer/VFS | same chunker; `$B800` buffer is in main page segment |
| 4 | Main `$B800` → user aux `SHA_DATA` (Bank 17/`aux.b11`) | kernel `file_copy` (`$E160`) → `lc.copy $E190` | 512 | ~7,550 | `file_copy` calls `copy` once per 512 B; `K_CPY_PROC`=user ptr, `K_CPY_MAIN=$B800`, `K_CPY_LEN` byte count; page loop inside `copy` |
| 5 | User buffer → WPU FIFO `$C096` | `sha256sum_fd` → `wpu_s1_sha256_update` → `s1_exec` (`$6574`) | 512 | 21,769 | 512 one-byte `sta $C096`; 21 `lda $C094` polls; 41.5 cyc/B |

Stage cycle entries marked “≈” are derived allocations of the exact measured rows in §3.2 (`lc.copy`, Bank-59 VFS, `a2sd`, and main-page dispatch); the stage sum is reconciled by those rows, not a separate per-stage counter.

- **RAM-to-RAM copy total:** stages 2–4 = **1,536 B data** per 512 B payload (3.0×), plus ≈60 B metadata copies = **1,596 B / 3.12×** through `lc.copy`. Including the firmware write (#1) and FIFO store (#5), total bytes moved per payload = **2,560 B data = 5.0×** (plus metadata).
- Kernel parameter copy-in/out (`copyin_lc`, `PCPI_CALLPARM`, `PRDPAR_BYTE`, etc.) is a separate small per-read cost (`copyin_lc` 254 cyc/block) and is fixed-dominated on a per-command basis (266k cycles in W2).
- **Minix2 ledger by mechanism:** WPU FIFO staging 28.9% + LC copy engine 32.8% + SmartPort firmware 12.5% + Minix VFS/cache 11.4% + kernel page/dispatch/IRQ/glue 14.4% + userland wrapper 0.7% ≈ 100%.

### 4.2 `tmpfs` path (3 byte passes per 512 B payload)

| # | Stage | Code / addresses | Bytes per 512 B | Cycles/block (EMU) | Loop / notes |
|---|---|---|---:|---:|---|
| 1 | Bank 125 (`b58`) file page → Main `PMLI_XFER_BUF=$B800` | `backend_entry` → `backend_call` → `transfer`/`xfer`/`chkw` → P1 tmpfs branch (`tmpfs_cpx_bank` `$E13B`) → `lc.copy` | 512 (4×128 B) | 7,251 b58 overhead + copy share of 16,489 | `tmpfs_bulk_bank`/`tmpfs_cpx_bank` route `X=$53` to `P1_AUXCALL`; b58 bss includes `files[32]`, `handles[8]`, `dir_block[512]`, page arena `$4100–$BE00` |
| 2 | Main `$B800` → user aux `SHA_DATA` | kernel `file_copy` (`$E160`) → `lc.copy $E190` | 512 | ~7,950 | same `file_copy`/copy engine as Minix2 |
| 3 | User buffer → WPU FIFO `$C096` | `s1_exec` (`$6574`) | 512 | 21,769 | identical 41.5 cyc/B loop + 21 polls |

Stage-1 cycles are the exact measured `aux.b7D` slope; the stage-2 copy share is included in the exact `lc.copy` row and the split between stages 1–2 is derived from the copy model (the exact `lc.copy` total is 16,489 cycles).

- **RAM-to-RAM copy total:** stages 1–2 = **1,024 B data** per 512 B payload (2.0×), plus ≈38 B metadata = **1,062 B / 2.07×** through `lc.copy`. Including FIFO store (#3): **1,536 B data = 3.0×**.
- `tmpfs` removes the SmartPort firmware block loop and one RAM copy (bounce/zone cache) relative to Minix2, saving ≈`75,400 − 57,531 = 17,869 cycles/block` (`23.7%`) in EMU.
- `tmpfs` fixed per-command lease/path work is not in the slope: `aux.b7D:backend_entry` 26 fixed calls, `read_path` 54,504 cycles (14 calls), total `aux.b7D` 232,720 cycles in W2 (4.52% of the 512 B command).

### 4.3 Bank switches, syscall/return, and interrupt cost

- **Bank/mapping switch stores per block (annotated instruction counts, Minix / `tmpfs`):** ≈136 / ≈127. Dominant rows: P1 entry/exit (`sty $C073` at `$0153/$015B`, `sta RDCARDRAM/WRCARDRAM` at `$015E/$0161`, and `sty $C073` at `$1091`): 17.46/16.97 each; `E14A sta BANKSEL` (VFS bulk bank): 16.39/15.97; `E1D7 WRCARDRAM` 7.28/5.00; `E1CD RDCARDRAM` 5.00/5.00; `214F SETALTZP` 1.83/3.87; `7437 BANKSEL` 2.02/2.00; `E020 RDCARDRAM` 2.02/1.90; `E11B/E125` bulk IRQ bank restore 1.73/0; `27F6/2803` bank restore 1.52/1.49; `E133` file_copy set 1.16/0; `E169` file_copy bank set 1.05/0; `E182 80STOREOFF` 1.05/0; `1287/128C/1298` VFS bank 1.0; `E0AC` copyin set 1.02/1.00; `E13E stx $C073` 0/1.00; `E12D` 0.57/0. **Bank-switch + dispatch overhead cycles** are embedded in `lc.main` dispatch rows (`tmpfs_bulk_bank` 499/476, `tmpfs_cpx_bank` 172/169, `vfs_copy` 52/51, `file_copy` 72/72, bulk IRQ/return 211/164, `vfs_irq_gap` in `main:$1000` ≈3,448/3,350) — roughly **12k cycles/block (16%) Minix / ~10k (17%) `tmpfs`** including `vfs_irq_gap` save/restore and P1 dispatch, excluding copy-loop bytes.
- **Syscall dispatch/return:** one `read()` per 512 B chunk; user wrapper (`sha256sum_fd/read/call/maux_syscall`) ≈554/510 cycles/block; VFS request `__bank59_run`+`bank59_body`+route/path ≈2,207 Minix / `__bank59_run`440+`bank59_body`486+`tmpfs_route`78+tmpfs backend dispatch ≈7,251 (includes transfer/copy control); kernel parameter/MLI glue (`copyin_lc`254, `PCPI_CALLPARM`~51, `PADV_FL_PTRS`84, `KRN_ENTRY`53, `PCPO_PARM_LEN`51, `PMLI_RD_CALL`34, etc.) ≈0.7–1.0k; per-command fixed syscall/loader parameter activity is much larger (`copyin_lc` 266k cycles in W2).
- **Interrupt cost:** full run 1 profile (not just slope) reports `1602` interrupts, entry cycles 11,214, `interrupt_masked_cycles 15,559,750`, max masked run 40,391 cycles, min SP `$019A`, 101 bytes stack used. In marginal windows, IRQ class contributes 1,449.5 cycles/block Minix and 1,048.5 `tmpfs`; timer/serial/TTY handlers and `MAIN_IRQ_SHIM` are in the kernel-main-other rows above. **SmartPort firmware runs with I=1** (A2-817), so the a2sd 15 cyc/B transfer is part of the masked window; `copyin_lc`/`WS` boundaries and `vfs_irq_gap` are the interleaved interrupt-service windows.

## 5. Fixed per-command overhead (W2/W3 512 B commands)

W2 total 5,149,807 cycles (`5.04 s`); subtract one Minix2 block slope 75,400 → **5,074,407 cycles fixed** (`4.96 s`). W3 total 5,041,086; subtract one `tmpfs` block slope 57,531 → **4,983,555 cycles fixed** (`4.87 s`). Top fixed contributors (W2/W3):

| Fixed activity | Cycles (W2 / W3) | Notes |
|---|---:|---|
| Loader exec disk reads (80 blocks = 40 KiB) | `703,912` (a2sd portion alone; 80×8,799) | `pd_zone_src` direct loader path; 86 fixed blocks in W3 = 756,714 |
| `msh` parsing/execution (`aux.b0F`) | 858,066 / 830,554 | `strlen` 286,804; `kw_at` 118,490; `strchr` 104k; `free` 71,544; `compound_kind` 70,600; `is_sep` 26,470; root cause: `kw_at`/`compound_kind` scan with libc `strlen`/`strchr` |
| WPU lease file path (`aux.b7D` root `/var/run`) | 232,720 / 232,720 | 26 `backend_entry` calls, `read_path` 54,504; lease `/var/run/wpu-stream.lck` + `.rlk`; `sha256sum` userland fixed open/close/unlink counts: 6/9/2, writes 7 |
| `sha256sum` start/CRT/format (`aux.b11` total minus data slope) | 471,984 / 470,041 | `__memset` 112,793 once; `print` 156,002 (33 calls); `write` 7 calls; `maux_mkpath` 8 calls 22k |
| Kernel LC main fixed (`copyin_lc` 265,956; `copy` fixed 230,400; dispatch) | 559,195 / 541,405 | fixed parameter/loader copies; W2 `copy` 573 calls total including one block's data calls |
| Kernel main pages fixed | 440,893 / 443,322 | VRES/dv_mli/vfs_irq_gap + P1/COPYIN/COPYOUT |
| Kernel main other fixed | 1,250,121 / 1,219,846 | K_CPY templates (`_s4`, `_l1.._l4` etc ≈360k), bankcopy/loader, procspawn/procfd/entry/tty/sched |
| Minix2 VFS fixed | 486,684 / 465,554 | loader path/syscalls/lease tmpfs routing |
| `mshwrap` | 33,512 / 18,393 | console wrapper relay |
| **Total fixed** | **5,074,407 / 4,983,555** | matches module sums minus one block slope |

This fixed overhead is why small-file wall time is dominated by exec/shell/lease/loader costs; it is **outside the per-512 B sequential throughput target**, but the WPU lease (232,720) and msh parser (858,066) are the biggest fixed-cost opportunities for small files.

## 6. Ranked structural roadmap

**Current EMU marginal:** Minix2 `75,400 cyc/block` = `6.78 KiB/s`; `tmpfs` `57,531` = `8.89 KiB/s`.
**Targets:** 20 KiB/s = **`25,575 cyc/block`**; 40 KiB/s = **`12,788 cyc/block`**.
Projections below are EMU cycle estimates; option savings overlap and are not additive unless combined explicitly. PHYSICAL SmartPort latency re-measurement is required before committing any a2sd/copy assumption.

### 6.1 Ranked options

| Rank | Option (owner category) | Mechanism / measured target | Projected saving (cyc/512 B) | Projected KiB/s (standalone, EMU) | Bank-59/KSEG/other byte cost | Risk & correctness invariants |
|---|---|---|---|---|---|---|
| **1** | **SDK WPU FIFO staging loop rewrite** (userland SDK loop cost, cross-cutting; supports category 4) | Replace `s1_exec` 41.5 cyc/B byte/pointer/16-bit-decrement loop with a 256 B-page `(zp),y` tight loop (`lda (src),y; sta $C096; iny; bne`, ≈14.1 cyc/B) + page/length loop; keep 21-poll model and INIT/UPDATE/FINAL/lease/fallback semantics. | **−14,550** Minix + `tmpfs` (21,769 → ≈7,220) | **8.40** Minix, **11.90** `tmpfs` | **0 kernel/LC/bank bytes** (userland-only; `s1_exec` object only; toolchain staged card changes only if shipped) | **Low**; preserve exact byte count/FIFO order, `s1_modeled_polls`, `STATUS` error handling, 4096 B staging cap, lease/abort/software fallback, `WOZIX_OFFLOAD_TRACE`; use `(zp),y` scratch carefully in llvm-mos and handle arbitrary pointer alignment/length. Largest ROI per byte. |
| **2** | **Direct transfers / eliminating bounce copies** (category 1) | (a) Extend existing loader `pd_zone_src`/`UP_BUFHI` direct path (A2-2134/A2-2932) to sequential file reads: SmartPort firmware writes directly into kernel `PMLI_XFER_BUF=$B800` (or equivalent destination), bypassing Main bounce → Bank-59 zone cache → copy-out; eliminate two of three `lc.copy` data passes (`14,838` byte-loop + `1,046` call overhead + ≈3,000 xfer/chkw/P1/gap share). Conservative Minix saving ≈**18,900**, upper ≈**23,000** if direct path also bypasses `mx_cache_*`/zone lookup/flush overhead. (b) `tmpfs`: keep one bank-58→Main copy (cross-bank memory can only be copied through Main), but bypass `file_copy` when combined with direct stream (§6.1 #4); standalone direct-b58→user is hard because bank 125 and user bank 17 cannot both be mapped simultaneously. (c) K_COPY/copy loop unroll: current 14.49 cyc/B; unrolled `lda/sta` pair loop ≈10–12.25 cyc/B saves ≈1.1–2.2k per remaining copy. | Minix **−18,900 to −23,000**; `tmpfs` **−9,500 to −10,500** if direct copy path/one-copy bypass is implemented (or ≈−7,950 file_copy copy when combined with direct stream) | Minix **9.05–9.76**, `tmpfs` **10.65–10.88** (standalone; combined with #1 much higher) | **Minix:** ≈200–400 B in Bank-59 free region (`$B64E–$BCB0` = **1,634 B** for `--tmpfs` build; keep `$BCB0–$BCDF` ABI page and `$BCE0–$BFFF` 800 B soft-stack window intact); 0 main/LC bytes if existing `pdos.c`/`b59tb.s` hooks reused. **tmpfs:** Bank-58 has only **81 B** before `$4100` file arena (`__bss_end=$40AF`, arena `$4100–$BE00` ≈31.25 KiB); any b58 code growth shrinks tmpfs capacity or requires arena relocation; prefer main flat (1,027 B free below `$A7E8`) or LC bank1 island (1,824 B free to `$E000`). Copy-loop unroll in LC `$E100–$E1FF` has only ≈1 B free in BULK page (need relocate into main flat/LC bank1 or shrink other code). | **Medium-high**; preserve `$0200<=p && p+len<=$C000` bounds (exclude `$C0–$CF` source/err 1/2), 24-bit block numbers, zone-cache coherence/invalidation and dirty-write ordering, short/EOF/partial reads, SmartPort I=1 masking, loader `PD_F_EXEC` gating (prevent non-loader data writes to arbitrary buffers), A2-2134 ABI (`UP_BUFHI` restored before return), tmpfs mount scope/handles. |
| **3** | **Bank switching overhead & amortization** (category 3) | Increase copy chunk granularity and amortize P1/bank switches: raise `RW_CHUNK` 128 → 254 B (max 8-bit `K_CPY_LEN`) zero-code-size first step; then extend ABI to 16-bit/multi-page chunks (up to 512 B/1 KiB) using existing `pages` in `lc.copy`; save P1/vfs_irq_gap entries (17.46/block), per-call copy overhead (130.8/call), `xfer/chkw` per-chunk, and bank/mapping switch stores (≈136/127 per block). | ≈**3,300** Minix / **3,000** `tmpfs` (254 B chunks); ≈**4,800** / **4,300** (512 B/multi-page) | Minix **7.09–7.25**; `tmpfs` **9.38–9.61** | `RW_CHUNK=254` is a constant change in `b59stub`/`b58` builds (0 code bytes; rebuild `b58`/`b59`). 16-bit multi-page ABI needs ≈100–200 B in b59/b58 or main flat/LC bank1; LC E000–E0FF has 64 B clear socket ABI page at `$E0C0–$E0FF` and E100–E1FF bulk page nearly full; main flat 1,027 B or LC bank1 1,824 B available. | **Medium**; preserve 6-byte `K_CPY_PROC..K_CPY_ERR` save/restore in `vfs_irq_gap` and bulk IRQ (`BULK_BANK`/`BULK_MODE`), IRQ-enabled copy windows (`cli/sei` boundaries; `copy` intentionally enables IRQs inside mapping-live window), no copy across `$C0–$CF`, smart-port firmware masked, stack/ABI (`$0140–$017F`) untouched. Larger chunks reduce bank switches; do not extend I=1 masked regions. |
| **4** | **Syscall amortization / direct stream** (category 4) | (4a) Larger `read()` chunk (1–4 KiB) in `sha256sum_fd`/SDK + kernel `PRC_PCK_CHUNK`/`PMLI_XFER_BUF` expansion: amortizes user wrapper 554 + VFS request (`__bank59_run`+body/route ≈2,200) + kernel param/syscall glue (~0.7–1k) over 4–8 blocks; save ≈**3,300** Minix / **3,000** `tmpfs`. (4b) Kernel **direct stream syscall** to WPU: kernel reads file into `PMLI_XFER_BUF` (direct path from card or b58) and pushes directly from Main buffer to `$C096`, eliminating `file_copy` Main→user (≈7,950) + userland read/syscall wrapper (≈550); with #1 already optimizing FIFO staging, incremental ≈**8,500** (Minix; `tmpfs` same if kernel direct-stream replaces `file_copy` copy; additional b58→WPU direct path would require b58/LC code and space). | 4a: **−3,300** Minix / **−3,000** `tmpfs`; 4b incremental after #1: **−8,500** (direct stream removes remaining Main→user copy + syscall hop) | 4a alone **7.09** / **9.38**; 4b alone before #1 ≈**?** (can combine with optimized FIFO loop; without #1 it replaces 21,769 staging with kernel loop ≈7,200 plus saves copy/syscall) | (4a) needs 1–4 KiB transfer buffer; current `PMLI_XFER_BUF=$B800` is in IBUF (`$B800–$BB4B`, 844 B); main flat has 1,027 B free below `$A7E8`, `__init` 29 B; 4 KiB contiguous buffer is not available in main without relocation; LC bank1 island 1,824 B free; buffer/ABI expansion ≈200–500 B + buffer relocation. (4b) new syscall/stream ABI/kernel push loop ≈300–600 B in main flat/LC bank1/bank59; must preserve WPU lease ownership/fork guard/fallback and not expose raw WPU to unprivileged process without the same lease; 0 extra Bank-59 bytes if kernel main; small KSEG may exceed 72 B free. | **High** for direct stream (new kernel/user contract, WPU ownership/lease, fallback, interrupt-safe FIFO writes, ABI/fd stat/liveness semantics); **Medium** for 4 KiB chunk (buffer space/ABI, EOF/partial reads, `PRC_PCK_CHUNK` loop correctness, no over-read past EOF, `SYS_FDSTAT`). Keep 512 B compatibility and bit-exact digests. |
| **5** | **Buffering & sequential read-ahead** (category 2) | Increase Minix zone-cache `TB_SLOTS` from 2 to 4 to avoid metadata zone evictions, and/or prefetch next zone on sequential read. **Note:** disk transfer is CPU-driven (no DMA/overlap), so read-ahead cannot hide the 15 cyc/B a2sd transfer; it only reduces metadata misses (~`mx_cache_miss` 0.535/read; extra metadata ≈0.07 blocks/read ≈600 cyc/block) and may position for 4 KiB read chunks. | Pure read-ahead/cache slots **≈600** Minix / **0** `tmpfs` (≈0.8% / 0%); larger 4 KiB buffering overlaps with option 4a (−3,300/−3,000) | Minix **6.84**; `tmpfs` **8.89** (pure); with 4 KiB chunk see 4a | Bank-59 2 extra cache slots = `2 × 1,032 B = 2,064 B` > **1,634 B** free in `--tmpfs` b59 (requires cache relocation/shrink or code reclaim); larger kernel buffer overlaps 4a and needs main/LC bank1 space. | **Medium**; cache slot/tag layout (`SLOT_SIZE=1032`, `TB_SLOTS`, dirty/LRU, pinned A2-3699/3727 `.bss` offsets), stale-write coherence, `PRD` buffer bounds, no speculative reads past EOF/permissions. Lowest standalone ROI; defer unless paired with 4a or direct path. |

### 6.2 Combined path toward 20 KiB/s

The options are sequential dependencies in part (direct transfers create the buffer/offset needed for kernel streaming; larger chunks amortize what remains). A conservative additive trajectory (EMU, overlap-aware):

| Scenario | Minix2 cyc/block → KiB/s | `tmpfs` cyc/block → KiB/s | Cumulative mechanism |
|---|---:|---:|---|
| Current EMU | 75,400 → **6.78** | 57,531 → **8.89** | baseline |
| + #1 FIFO staging rewrite | 60,850 → **8.41** | 42,981 → **11.90** | userland loop 41.5→≈14 cyc/B |
| + #2 direct Minix copy elimination / `tmpfs` copy bypass | 41,950 → **12.19** | 33,481 → **15.28** | −2 copies Minix, −1 copy `tmpfs` (conservative) |
| + #3 chunk/bank amortization (≈254–512 B) | 38,150 → **13.41** | 29,981 → **17.06** | fewer P1/gap/bank switches |
| + #4a 4 KiB read chunk | 34,850 → **14.68** | 26,981 → **18.96** | amortize syscall/VFS request |
| + #4b direct stream (kernel Main→WPU; Minix removes last copy; `tmpfs` removes starter `file_copy` or equivalent) | Minix conservative `≈26,850 → 19.1`; optimistic direct-path cache bypass `≈21,250 → 24.1` | `tmpfs` `≈26,400 → 19.4` (one b58→Main copy remains; direct b58→WPU streaming can remove it but needs >81 B b58 code/arena trade) | all four + FIFO rewrite; **20 KiB/s is at the optimistic end for Minix2 and just above the modeled `tmpfs` path without a b58 direct stream** |

- **Minix2 20 KiB/s feasibility:** irreducible byte loops at the target are SmartPort transfer `9,423` (15 cyc/B + protocol) + optimized FIFO push `≈7,200` = `16,623`, leaving **8,952 cycles/block** for all VFS/zone/cache/syscall/bank/IRQ overhead. Current Minix overhead excluding `s1_exec`, `lc.copy`, `a2sd` is `19,489`; reaching 20 KiB/s requires cutting that by ~54% (direct path bypasses cache/zone lookup ≈2.6k, larger chunk/4 KiB syscall ≈4.8k, bank dispatch savings ≈3k, leaving little margin). It is plausible only with direct-path cache bypass and every optimization landing cleanly.
- **`tmpfs` 20 KiB/s feasibility (EMU ≥20, PHYSICAL currently slower):** after #1, unavoidable b58→Main/FIFO byte work is ≈`7,200` staging + one b58 copy `≈7,500` = `14,700`, leaving `10,875` for b58 backend (`transfer/xfer/backend_call/entry/chkw`, currently 7,251), syscall/bank/IRQ/glue. Removing the b58→Main copy itself requires a bank-58 stream-to-WPU loop (cannot map b58 and user bank simultaneously) and b58 has only 81 B before its file arena; this is a larger redesign than the Minix2 direct path.
- **40 KiB/s stretch (`12,788 cycles/block`):** impossible without changing the hardware data path. Even an idealized 3-loop floor (`SmartPort 15 cyc/B + one RAM copy 10 cyc/B + FIFO staging 9 cyc/B = 34 cyc/B = 17,408 cycles/block`) exceeds the budget by 36%; reaching 40 KiB/s requires eliminating at least one whole byte loop (e.g., card-to-RAM DMA/block FIFO, hardware burst WPU input, or co-processor snooping such as the A2FPGA passive path in the physical receipt, which is outside the Slot-1 WPU streaming path and needs its own bank-coherence boundary).

## 7. Evidence artifacts and reproduction commands

All scratch/evidence paths are under `~/wozix/worktrees/a2-fs-cycle-ledger/build/a2-3763/` (git-ignored; no production source edits):

- **Traces/profiles:** `run2/trace` (495 MB), `slices2/window{0..3}.{trace,json,folded,annotated.txt,log,probe.txt,callers.txt}`, `prof-sym2.json` (run 1 full-session 27,775,151 cycles / 8,175,418 insns), `run1/` (413 MB), `slices2/` 219+107+84+84 MB.
- **Bridge (HOST/EMU):** `hil/a23763_slot1_bridge.c`, binary `hil/a23763_slot1_bridge` (25,568 B; links `firmware/wpu-rp2350/src/wpu_a2pico2_slot1_fast.c`), logs `hilrun/bridge.log` and `hilrun2/bridge.log`.
- **Fixtures/card:** `data/{q64k,q16k,q512}.bin`, `a23763.msh`, `card-staged.hdv` (`e37c3f92…`); card `/bin/sha256sum` 4fe350e1…, `/bin/msh` 1b859135… (mshwrap 27,696 B), `/bin/msh.real` 0af1bcc3… (msh 46,552 B).
- **Tooling (scratch/HOST):** `tools/a2prof`, `tools/profprobe-bin` (source `tools/profprobe/main.go`, uses `internal/prof` with ELF+labels and CHAIN/stack attribution), `tools/a2minix`, `tools/a2screen`, `tools/ann_show.py`, `tools/slice_trace.py`.
- **MAME run 2 command (EMU):**
  ```sh
  MAME_ROMPATH=build/a2-3763/roms/mame scripts/emu-run.sh \
    -n a2-3763-prof2 -i build/a2-3763/card-staged.hdv -o build/a2-3763/run2 \
    -p target -d apple2ee -f 1000 -t 400 \
    -e A2_CAPS=off -e A2_KEY_DELAY=6000 -e A2_POST_FRAMES=5500 \
    -e $'A2_KEYS=\r{w:300}\r{w:300}msh /root/a23763.msh\r' \
    -e A2_PROFILE=build/a2-3763/run2/trace \
    -e A2_PROFILE_START=mark:1 -e A2_PROFILE_STOP=mark:8 \
    -e A2_PROFILE_MEM=io -e A2_HARNESS_EXTRA=emulator/mame/wpuhil.lua \
    -e A2_WPUHIL_DIR=/work/build/a2-3763/hilrun2 -e A2_WPUHIL_SLOT=1
  ```
  Run 1 used the same card/profile with `A2_POST_FRAMES=3000`, `A2_WPUHIL_DIR=/work/build/a2-3763/hilrun`, and stopped at mark 6.
- **Bridge build/self-test (HOST):**
  ```sh
  cc -O2 -I firmware/wpu-rp2350/include -o build/a2-3763/hil/a23763_slot1_bridge \
     build/a2-3763/hil/a23763_slot1_bridge.c firmware/wpu-rp2350/src/wpu_a2pico2_slot1_fast.c
  # HOST self-test: 2 streams matched Python hashlib; 21 polls each
  ```
- **Symbolization/profiling commands (HOST):** `scripts/a2947-labels.py build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt /tmp/wozix-3763-kernel.lbl`; `a2prof -trace build/a2-3763/slices2/windowN.trace -sym ... -sym-window ... -mem io ...`; `profprobe-bin build/a2-3763/slices2/windowN.trace ...`. `a2prof` totals and `profprobe` `TOTAL` lines agree exactly for every window.
- **Constraints:** at most 2 MAME captures (used 2/2), 0 Docker containers, 0 `/dev/ttyUSB0`/physical bench writes; `A2_MAKE_JOBS=4` respected for builds; no production kernel/SDK files modified.

## 8. Proven / Tested / Trusted / Out of Scope

**Proven (EMU + HOST evidence):**
- 100.00% cycle attribution for four marked windows (all function flat sums equal window totals; 0 unattributed cycles), exceeding the ≥95% requirement; all per-block slopes reconcile exactly to class/module sums.
- Four Slot-1 bridge streams bit-exact (host SHA-256 matching fixture hashes), 170 starts/4 finals, `s1_exec` call counts and 21-poll model match the trace (`2,730` polls / 130 starts; OP sequence INIT→UPDATE×N→FINAL).
- Minix2 EMU marginal total (`6.78 KiB/s`) matches PHYSICAL `4abcc71c` Minix2 WPU (`6.82 KiB/s`) within 0.5%.
- HOST bridge self-test matches Python `hashlib`; no production code changes (`git diff --stat <base> HEAD -- os/ third_party/ sdk/ src/` empty).

**Tested (HOST):** bridge self-test, trace profiler/ELF symbol window mapping, four-window slope arithmetic, MAME run determinism for W0–W2 (identical cycles across run 1/run 2).

**Trusted / unverified boundary assumptions:**
- MAME `a2sd` slot-7 firmware is **not** the physical Slot-5 A2Pico2 SmartPort/A2retroNET card; its 15 cyc/B transfer loop and protocol timing are not a cycle-exact physical SmartPort measurement. The EMU-vs-PHYSICAL Minix2/`tmpfs` decomposition delta (§2.3) must be resolved by a physical trace before treating per-component physical projections as exact.
- Slot-1 WPU is a host C model through `wpuhil.lua`, applying A2-3672 poll latency; it does not model physical RP2350 bus contention, FIFO timing/waits, or card power/IRQ behavior. Only the guest-visible RPC sequence and digests are verified.
- The pre-mark bridge `CTRL=0x80 status=0x22 / OP_START_IGNORED / RESET` anomaly (and no pre-mark q512 digest) is unresolved and outside the eight marked windows; the 2-boot budget is exhausted.
- Guest `/bin/time`/`screen.txt` 80-col decoding was not used for verdicts (known mis-decoding); all cycle claims come from trace/JSON, all digest claims from bridge log.

**Out of Scope:** fixing the pre-existing `stdin` 7-bit text-mode bug, implementing any of the ranked optimizations, modifying firmware, running more MAME captures, physical bench access, or remote push/tag/publication (none performed).

## 9. Capability feedback

- **Trace → symbolization gap:** `lc.*`/bank-context label assignment and ELF sized symbols required a custom `profprobe` + `-sym-window` claims; an `apple2-cpu-profiling` skill snippet for maux direct-kernel bank maps (`aux.b03=mshwrap`, `aux.b7F=b59`, `aux.b7D=b58`, `main:$1000=VRES`, `$0100` page-1 P1) would cut setup time and avoid mislabeling `lc.main:copy`/`copyin_lc` and `aux.b11:__memset`/`memmove`.
- **Fixture/tooling:** a reusable `mkmark` + multi-command msh profile harness with a `A2_POST_FRAMES` guard derived from command count (and bridge CTRL logging on by default) would have avoided the run-1 idle timeout and the unexplained pre-mark bridge reset; `profprobe` stack/CHAIN aggregation should be a normal skill recipe for eliminating context-merged annotation ambiguity.
