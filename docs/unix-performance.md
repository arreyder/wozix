# maux Unix Performance Profiling & Optimization Report

This document presents deterministic cycle-accurate MAME 0.285 profiling data, toolchain comparisons (`cc65` vs `LLVM-MOS` vs hand-written `ca65`), and before-and-after optimization results for representative Unix workloads running natively on an emulated Apple IIe (1.023 MHz 65C02, 8 MiB RAMWorks, SmartPort ProDOS volume).

All measurements were captured via `build/tools/a2test profile` (`emulator/mame/harness.lua` instruction/cycle trace -> `internal/prof` -> `summary.json` + `profile.pb.gz` for `go tool pprof`) and compared with `build/tools/a2prof diff`. Every optimization was validated against our native differential regression suites (`tests/diff/rgrep.json`, `tests/diff/unix-tools.json`, `tests/unix/acceptance.json`).

---

## 1. Methodology & Profiler Infrastructure

- **Hardware model:** MAME 0.285 `apple2ee` (65C02 @ 1.023 MHz, 8 MiB RAMWorks III bank switching via `$C073`, Slot 7 SmartPort block device, Mockingboard 6522 VIA 60 Hz timer IRQ).
- **Trace window:** Entry-triggered (`entry:0800:<first 16 bytes>`) when the profiled maux process begins executing at `$0800` in its assigned auxiliary RAMWorks bank (`aux.bNN`), continuing through a fixed post-frame window (`A2_POST_FRAMES`).
- **Harness fix enabled in this branch:** Fixed a MAME debugger expression bug in [emulator/mame/harness.lua](file://~/wozix/emulator/mame/harness.lua) (`b@%x == %s` -> `b@%x == 0x%s`) where entry byte `0B` was previously misparsed by MAME as binary prefix `0b`, preventing entry-triggered profiling of several LLVM-MOS binaries (`maux-rgrep-llvm`).
- **Four new Unix profiling targets** added to [cmd/a2test/profile.go](file://~/wozix/cmd/a2test/profile.go):
  - `maux-rgrep-llvm` — LLVM-MOS `rgrep -E '^[a-f].*e$'` scanning `/tmp/w2` (`words1k.txt`, 30,596 B / 1,200 lines)
  - `maux-rgrep-cc65` — cc65 `rgrep -E '^[a-f].*e$'` scanning the identical `/tmp/w2` fixture
  - `maux-awk` — LLVM-MOS `seq 1 60 | awk '{s+=$1; c[$1%7]++} END{print s, c[0]}'` (bytecode VM + associative array + pipe)
  - `maux-pipe-msh` — LLVM-MOS `msh -c "seq 1 80 | tac | rev | wc -l"` (4-stage concurrent pipeline)
- **Active vs idle accounting:** Workloads that complete within `A2_POST_FRAMES` (`maux-awk`, `maux-pipe-msh`, `maux-sha256sum`) spend the remainder of the capture window in the maux idle process (`aux.b02:$9F00` or idle shell wait `aux.b02:$9500`). Below we report both total window cycles and **active (non-idle) cycles** (`cycles - aux.b02_idle`), where 1,023,000 cycles = 1.000 s on real Apple IIe hardware.

### Reproducing Profiles

```bash
# Build profiler tools & disk images
make tools maux-unix maux-bsort maux-ports

# Capture profiles (writes build/prof/<target>/{summary.json,profile.pb.gz,annotated.txt})
./build/tools/a2test profile maux-rgrep-llvm
./build/tools/a2test profile maux-rgrep-cc65
./build/tools/a2test profile maux-awk
./build/tools/a2test profile maux-pipe-msh
./build/tools/a2test profile maux-sha256sum

# Inspect with Go pprof or diff two summaries
go tool pprof -top build/prof/maux-rgrep-llvm/profile.pb.gz
./build/tools/a2prof diff build/prof-before/maux-awk.json build/prof-after/maux-awk.json
```

---

## 2. Workload Summary (After Optimizations)

| Workload | Toolchain | Binary Size | Active Cycles | Active Time (@1.023 MHz) | Total Insns | CPI | Max HW Stack | Bank Switches | Kernel + I/O Share | User-Space Share |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `maux-rgrep-llvm` (ERE, 17.7s window) | LLVM-MOS | 30,753 B | 18,129,482 | 17.722 s (~960 lines) | 5,904,399 | 3.07 | 44 B | 765 | 13.9% | 86.1% |
| `maux-rgrep-cc65` (ERE, 17.5s window) | cc65 | 36,126 B | 17,895,391 | 17.493 s (440 lines) | 5,235,790 | 3.42 | 44 B | 643 | 8.6% | 91.4% |
| `maux-awk` (`seq 1 60 \| awk ...`) | LLVM-MOS + LC | 44,688 B | 3,619,930 | 3.539 s (complete) | 4,034,694* | 3.07 | 152 B | 781 | 19.2% | 80.8% |
| `maux-pipe-msh` (`seq \| tac \| rev \| wc`) | LLVM-MOS + LC | 46,448 B (`msh`) | 10,244,128 | 10.014 s (complete) | 5,003,125* | 3.22 | 60 B | 4,127 | 68.9% | 31.1% |
| `maux-sha256sum` (`sha256sum /tmp/rand4k`) | LLVM-MOS (sbase) | 32,640 B | 10,244,562 | 10.014 s (complete) | 6,575,536* | 3.13 | 52 B | 696 | 9.3% | 90.7% |

*\*Total instructions include post-completion idle wait frames in `aux.b02`; active cycles and kernel/user percentages exclude `aux.b02` idle.*

### Key Architectural Observations

1. **4-Stage Concurrent Pipeline (`maux-pipe-msh`):**
   Executing `msh -c "seq 1 80 | tac | rev | wc -l"` spans 5 concurrent RAMWorks banks (`aux.b04`..`aux.b08`) and triggers **4,127 bank switches** across **10,244,128 active cycles (10.014 s)**:
   - **maux Kernel (`main`):** `3,431,839` cycles (**33.5%** of active time) — syscall dispatch, pipe ring transfers, context switches, process spawn/wait.
   - **SmartPort Block Driver (`c8.slot7` + `slot7`):** `1,923,180` cycles (**18.8%**) — cold loading 4 executables (`seq` 16.7 KiB + `tac` 16.8 KiB + `rev` 18.8 KiB + `wc` ~6 KiB ≈ 58 KiB).
   - **ProDOS MLI (`lc.main` + `lc.b1.main`):** `1,700,725` cycles (**16.6%**) — path lookup and block read orchestration.
   - **User-Space (`aux.b04`..`aux.b08` + LC overlays):** `3,188,384` cycles (**31.1%**).
   - **Takeaway:** Cold executable loading (SmartPort + ProDOS MLI = **35.4%**, ~0.88 s per binary) dominates short pipelines. Keeping shell primitives (`test`/`[`, `printf`, `echo`, `read`, `cd`, `pwd`, `export`, `unset`, `shift`, `eval`, `exec`, `jobs`, `wait`) as `msh` built-ins and relying on maux's lazy-free bank cache for hot binaries avoids this cost completely.

2. **Cryptographic Hashing (`maux-sha256sum`):**
   Hashing 4,096 B (`65` SHA-256 64-byte compression blocks including padding) takes **10,244,562 active cycles (10.014 s)** — **409 B/s**, with `processblock` accounting for `8,918,566` cumulative cycles (**87.1%** of active time, **137,209 cycles/block**), while ProDOS + SmartPort I/O is under 2%.

3. **Out-of-Core Sorting (`maux-bsort`, previously profiled in [docs/research/bsort-pool.md](file://~/wozix/docs/research/bsort-pool.md)):**
   External merge sort over the `SYS_POOL` data pool (31 KiB / 1,200 lines) reduced its merge phase from **1,525 ticks -> 827 ticks (-46%)** via `memcpy`-batched record extraction (-28%) and 255-byte chunked 8-bit indexing in the LLVM-MOS SDK `write()` path (-24%), which accelerated stdout across every LLVM-MOS utility.

4. **Language Card Overlay Cost (`maux-awk`):**
   `awk.bin` (44,688 B) places its compiler pass in aux Language Card (`$D000–$FFFF`, `MAUX_LC=1`). In `maux-awk`, `lc.aux.b05` + `lc.b1.aux.b05` consumed only `62,821` cycles (**1.7%** of active time) during program compilation, while the hot bytecode execution loop (`aux.b05:run`, `1,516,170` cum cycles) ran entirely in flat aux RAM with zero trampoline overhead.

---

## 3. Before-and-After Optimization Results

### Optimization A: POSIX Regex Engine (`sdk/maux/common/regex.c`)

**Bottleneck identified by BEFORE profile (`maux-rgrep-llvm`):**
Running `rgrep -E '^[a-f].*e$' /tmp/w2` on `words1k.txt` (avg 25.5 B/line) spent **94.1%** of cycles inside `scan()` and only processed **140 lines** (`14 × 256 B` reads) in the 17.6 s capture window (**7.9 lines/s**, **~128,800 cycles/line**):
- `addthread`: `11,195,134` cum cycles (**62.1%**) — unconditionally copying full `regmatch_t` capture-slot arrays (`NSUB` × 16-bit offsets) on every NFA step even when `REG_NOSUB` / `nmatch == 0` was passed by `rgrep`.
- `memmove` + `memcpy`: `2,261,052 + 2,200,672 = 4,461,724` cum cycles (**24.7%**) across 15,241 calls copying capture arrays.
- `malloc` + `free` + `calloc`: `547,587 + 658,020 + 367,508 = 1,573,115` cum cycles (**8.7%**) across 1,260 calls — allocating and freeing 4 VM state buffers on **every single line**.
- `__mulhi3` (software 16×16 multiply): `801,121` cum cycles (**4.4%**) across 7,105 calls indexing `Thread` stride.

**Targeted fixes implemented in [sdk/maux/common/regex.c](file://~/wozix/sdk/maux/common/regex.c):**
1. **Lazy 1-time reusable VM scratch:** Allocate `vm_pcs0`, `vm_pcs1`, and 8-bit `vm_stamp` (`3 × MAXPROG = 765 B`) once on the first `regexec()` call (after `regcomp()` frees compiler scratch, keeping peak heap unchanged on cc65) and reuse them across all lines until `regfree()`.
2. **8-bit generation stamps (`unsigned char`):** Replaced 16-bit `unsigned` thread deduplication stamps with 8-bit `unsigned char` (with wrap-around clear every 255 steps), cutting 6502 load/compare/store cost in half.
3. **Dedicated zero-capture `REG_NOSUB` fast path (`addthread_nosub`):** When `nmatch == 0` or `REG_NOSUB`, track only 8-bit PC indices (`unsigned char`) instead of `Thread` structs, eliminating `memcpy`, `memmove`, and 16-bit stride multiplies entirely and returning `0` immediately upon reaching `I_MATCH`.
4. **Anchored `^` early exit (`is_bol_anchored`):** When a compiled pattern starts with `^`, terminate scanning the rest of the line as soon as the active thread list becomes empty.

#### Measured Impact — `maux-rgrep-llvm` (LLVM-MOS, 900-frame fixed window ≈ 17.7 s)

| Metric | BEFORE | AFTER | Delta |
|---|---:|---:|---:|
| `read()` calls (256 B each) | 14 (3,584 B) | **96** (24,576 B) | **+585.7% (6.86× throughput)** |
| Lines processed in window | ~140 lines | **~960 lines** | **~6.86× faster** |
| Estimated cycles / line | ~128,800 cyc/line | **~18,900 cyc/line** | **-85.3%** |
| Matched output `write()` calls | 4 | **16** | **4.0×** |
| `malloc` calls (cum cycles) | 562 (547,587) | **3** (3,248) | **-99.5% calls (-99.4% cyc)** |
| `free` calls (cum cycles) | 557 (658,020) | **1** (793) | **-99.8% calls (-99.9% cyc)** |
| `calloc` calls (cum cycles) | 141 (367,508) | **1** (57,968) | **-99.3% calls (-84.2% cyc)** |
| `memcpy` + `memmove` calls (cyc) | 15,241 (4,461,724) | **0** (0) | **-100.0%** |
| `__mulhi3` calls (cum cycles) | 7,105 (801,121) | **1** (433) | **-99.99%** |
| ProDOS MLI reads (`lc.main:$F000`) | 32 calls (91,189) | **208** calls (611,969) | **6.5× more file I/O fed** |
| SmartPort reads (`c8.slot7:$CA00`) | 59 calls (89,420) | **264** calls (422,299) | **4.5× more disk blocks fed** |

#### Measured Impact — `maux-rgrep-cc65` (cc65, 900-frame fixed window ≈ 17.5 s)

| Metric | BEFORE | AFTER | Delta |
|---|---:|---:|---:|
| `_line_matches` exact calls (lines) | 94 lines | **440 lines** | **+368.1% (4.68× throughput)** |
| Cycles per line (total / lines) | 191,752 cyc/line | **40,671 cyc/line** | **-78.8%** |
| Lines / second (@ 1.023 MHz) | 5.3 lines/s | **25.2 lines/s** | **4.75×** |
| `_malloc` calls (cum cycles) | 378 (33,114) | **3** (258) | **-99.2% calls** |
| `_free` calls (cum cycles) | 373 (43,971) | **1** (120) | **-99.7% calls** |
| `_calloc` calls (cum cycles) | 95 (45,145) | **1** (545) | **-98.9% calls** |
| `mul8x8` cycles | 857,660 | **0** | **-100.0%** |

**Regression verification:** `tests/diff/rgrep.json` **36/36 PASS** (both cc65 and LLVM-MOS binaries, covering BRE, ERE, capture back-end, `-i`, `-v`, `-c`, `-n`, `-o`, `-F`, `-e`, `-f`, `-l`, `-h`, `-H`).

---

### Optimization B: `awk` Value-Free Fast Path (`apps/maux/awk.c`)

**Bottleneck identified by BEFORE profile (`maux-awk`):**
In `seq 1 60 | awk '{s+=$1; c[$1%7]++} END{print s, c[0]}'`, `awk` completed in `3,652,260` active cycles (`3.570 s`), with `vfree()` (`249,316` cum cycles across 848 calls) calling `free(NULL)` on every numeric-only stack/register value (`1,031` total `free()` calls for only `152` `malloc()` calls!).

**Fix in [apps/maux/awk.c](file://~/wozix/apps/maux/awk.c):**
Guarded `free(v->s)` inside `vfree()` with `if (v->s)` so numeric-only `Val` temporaries never enter the heap allocator.

#### Measured Impact — `maux-awk` (Complete Run, `a2prof diff` verified)

| Metric | BEFORE | AFTER | Delta |
|---|---:|---:|---:|
| Active (non-idle) cycles | 3,652,260 (3.570 s) | **3,619,930** (3.539 s) | **-32,330 cyc (-0.89%)** |
| `awk:main` cum cycles | 1,833,635 | **1,802,596** | **-31,039 cyc (-1.69%)** |
| `awk:process` cum cycles | 1,650,744 | **1,620,574** | **-30,170 cyc (-1.83%)** |
| `awk:vfree` cum cycles | 249,316 | **213,971** | **-35,345 cyc (-14.18%)** |
| `awk:free` calls (cum cycles) | 1,031 (139,033) | **121** (123,578) | **-88.3% calls (-11.12% cyc)** |
| `awk:setnum` cum cycles | 86,790 | **67,245** | **-22.52%** |

**Regression verification:** `tests/diff/unix-tools.json` **39/39 PASS** (all 14 AWK tests byte-identical to GNU/mawk).

---

## 4. Toolchain Comparison: cc65 vs LLVM-MOS vs Hand-Written ca65

### A. Real Unix Application (`apps/maux/rgrep.c` + `sdk/maux/common/regex.c`)

Compiled from identical C source against the same `sdk/maux/` headers and profiled on the exact same `/tmp/w2` fixture:

| Metric | cc65 (`rgrep.bin`) | LLVM-MOS (`rgrep.bin`) | LLVM-MOS Advantage |
|---|---:|---:|---:|
| Binary size | 36,126 B | **30,753 B** | **-14.9% smaller** (-5,373 B) |
| Throughput (BEFORE regex opt) | 94 lines / 17.6 s | ~140 lines / 17.6 s | **1.49× faster** |
| Throughput (AFTER regex opt) | 440 lines / 17.5 s | **~960 lines / 17.7 s** | **2.18× faster** |
| Cycles per line (AFTER) | 40,671 cyc/line | **~18,900 cyc/line** | **-53.5% cycles** |
| Mean CPI | 3.42 | **3.07** | **-10.2%** |
| Max HW stack depth | 44 B | 44 B | Parity |

**Why LLVM-MOS widens its lead after optimization:** Before optimization, both builds were dragged down by `memcpy`/`malloc` calls. Once those were eliminated, execution moved into the tight NFA inner loop where cc65 spends **24.0% of total cycles** in software-stack helper trampolines (`addeqysp` 7.0%, `pushax` 6.5%, `tosicmp` 3.4%, `pushwysp` 3.4%, `pusha` 2.5%, `addysp` 2.3%, `staxysp` 2.2%), whereas LLVM-MOS keeps loop induction variables and pointers in zero-page imaginary registers (`__rc2..__rc31`) with static stack frames.

### B. Micro-Kernel Benchmarks (`make benchmark`, `benchmarks/baseline.json`)

Cross-referencing the repository's deterministic `apps/bench` suite (MAME 0.285 `totalcycles`, net of `null` overhead):

| Kernel | cc65 C (net cycles) | LLVM-MOS C (net cycles) | Hand-Written ca65 ASM (net cycles) | LLVM vs cc65 | ASM vs LLVM |
|---|---:|---:|---:|---:|---:|
| `arith` | 150,046 (135 B) | 113,768 (131 B) | **72,067** (148 B) | 1.32× faster | 1.58× faster |
| `copy` | 508,969 (98 B) | 168,896 (164 B) | **75,764** (115 B) | 3.01× faster | 2.23× faster |
| `sieve` | 164,438 (265 B) | 99,182 (225 B) | **34,497** (160 B) | 1.66× faster | 2.88× faster |
| `str` | 29,225 (326 B) | 19,419 (213 B) | **3,967** (123 B) | 1.50× faster | 4.89× faster |

### C. Binary Size Footprint Across Native Utilities (`build/bin/`)

| Category | Representative Binaries (LLVM-MOS) | Size Range | Notes |
|---|---|---:|---|
| Small native tools (`MAUX_NOSTDIO=1` or minimal stdio) | `chello` (13.1 KiB), `netstat` (14.4 KiB), `stat` (15.8 KiB), `uptime` (15.9 KiB), `free` (16.5 KiB), `seq` (16.7 KiB), `tac` (16.8 KiB), `ups` (17.2 KiB), `iostat` (18.1 KiB), `vmstat` (18.3 KiB), `base64` (18.5 KiB), `hexdump` (20.7 KiB) | 13–21 KiB | Fits comfortably in flat `$0800–$BE00` (46.5 KiB) with 25–33 KiB free heap |
| Upstream `sbase` ports | `yes` (11.5 KiB), `unlink` (14.4 KiB), `printenv` (15.3 KiB), `sponge` (17.2 KiB), `which` (17.7 KiB), `rev` (18.8 KiB), `mktemp` (19.0 KiB), `test` (22.0 KiB), `cols` (24.0 KiB), `md5sum` (29.1 KiB), `sha1sum` (30.1 KiB), `sha512sum` (30.5 KiB), `sha256sum` (32.6 KiB) | 11.5–32.6 KiB | Unmodified upstream `sbase` `3de61ef` + minimal compatibility patches |
| Complex native tools | `top` (25.6 KiB), `bsort` (25.7 KiB), `tar` (29.0 KiB), `rgrep` (30.8 KiB), `less` (34.3 KiB) | 25–34 KiB | `rgrep` dropped ~14 KiB by removing stdio (`MAUX_NOSTDIO=1`) |
| Language Card overlay tools (`MAUX_LC=1`) | `awk` (44.7 KiB), `msh` (46.4 KiB) | 44–46.4 KiB | Cold code relocated to aux LC `$D000–$FFFF`; leaves 7–15 KiB flat heap below `$BE00` |

**Toolchain guidance for future maux ports:**
1. Default to **LLVM-MOS** for new C utilities and upstream POSIX ports (`sbase`): ~15% smaller binaries and 1.5×–3× faster code than cc65.
2. Never pass `-Wl,-mllvm,--zp-avail=159` on maux (kernel `RAMRDAUX` only addresses `$0200–$BFFF`).
3. Use `MAUX_NOSTDIO=1` for filter/line-oriented utilities (`rgrep`, `awk`, `msh`) to reclaim ~14 KiB of flat heap.
4. Reserve hand-written 65C02 assembly (`ca65`) for kernel hot paths (bank copies, IRQ handler, pipe rings) and inner crypto/string primitives where a 2×–5× speedup justifies maintenance cost.

---

## 5. Scaling & Remaining Bottlenecks

| Bottleneck | Observed Cost | Scaling Behavior | Future Mitigation |
|---|---:|---|---|
| SmartPort + ProDOS cold `exec()` | ~0.88 s / binary (18.8% + 16.6% in 4-stage pipeline) | `O(N_stages × bin_size)` | Expand `msh` builtins; maux lazy-free bank cache already avoids reload on repeated calls |
| Banked memory copy (`RAMCPY` / kernel syscall) | ~39 cycles/byte (cross-bank + ProDOS bounce) | `O(bytes_transferred)` | Batch `read()`/`write()` in 256–512 B chunks (avoid byte-at-a-time syscalls) |
| Pike-VM NFA matching (`regex.c` `addthread_nosub`) | ~18.9K cycles/line (~54 lines/s on LLVM-MOS) | `O(line_len × NFA_states)` | Literal prefix pre-scan (`memchr`/`strstr`) before invoking NFA VM for patterns with fixed prefixes |
| SHA-256 32-bit bitwise ops (`sbase/sha256.c`) | 137.2K cycles / 64 B block (~409 B/s) | `O(file_bytes)` | Hand-written 65C02 `processblock` (estimated 3×–4× speedup based on `apps/bench` ASM ratios) |
| `bsort` linear min-scan in merge | `O(lines × k_runs)` | Up to 28 runs (~360 KiB) | Replace linear scan with binary min-heap for `k > 8` runs |
