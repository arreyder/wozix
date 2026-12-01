# Language Card Overlays (`msh` & `awk`): Runtime Memory & Bank-Switching Specification

This document specifies the exact runtime memory layout, cold/warm loading mechanics, and Apple IIe / `maux` bank-switching implications of the Language Card (LC) overlays used by `msh` (`apps/maux/msh.c`) and `awk` (`apps/maux/awk.c`) via `MAUX_LC=1` ([sdk/maux/llvm-mos/crt0-lc.S](file://~/wozix/sdk/maux/llvm-mos/crt0-lc.S), [sdk/maux/llvm-mos/link-lc.ld](file://~/wozix/sdk/maux/llvm-mos/link-lc.ld)).

---

## 1. Per-Process 64 KiB RAMWorks Bank Memory Map

Under `maux` 1.0, each user process owns one private 64 KiB RAMWorks auxiliary bank (`aux.bNN`, selected via `$C073` + `ALTZPAUX` + `RAMRDAUX` + `RAMWRTAUX`):

| Address Range | Size | Owner / Contents | Notes |
|---|---:|---|---|
| `$0000–$00FF` | 256 B | Zero page (`ALTZPAUX`) | `$00–$1F`: LLVM-MOS `__rc0..__rc31`; `$60–$FE`: SDK/app ZP; kernel `K_LCBANK` per-process LC selector |
| `$0100–$01FF` | 256 B | 65C02 hardware stack (`ALTZPAUX`) | Preserved per bank across context switches |
| `$0200–$07FF` | 1,536 B | `maux` argv/env staging block | Copied on `fork()` (`procfork.s`) |
| `$0800–$BDFF` | 46,592 B | Flat ProDOS `BIN` load region (`ram`) | Contains `.maux_entry`, `.text`, `.rodata`, `.data`, plus cold-load `.lc` tail; runtime `.bss`, `.maux_datasave`, `.noinit`, heap, and 2 KiB soft stack (`$B700–$BEFF`) |
| `$BE00–$BEFF` | 256 B | `maux` `BC_ZPAGE` spawn-zero page | Linker `ASSERT(__maux_file_end <= 0xbe00)` guarantees cold BIN never spills into `$BE00` |
| `$C000–$CFFF` | 4,096 B | Apple IIe I/O softswitches & slot ROMs | Shared hardware window |
| `$D000–$FEFF` | 12,032 B | **Process LC RAM (Bank 2, `$C08B`)** | **Overlay destination (`.lc` section: `VMA = $D000`, `LENGTH = $2F00`)** — read-only code & constants only |
| `$FF00–$FFFF` | 256 B | `maux` kernel `$FFxx` trampoline page (`ffpage.s`) | `$FF00` syscall entry, `$FF14` IRQ/BRK entry, `$FF22` `EXIT_TAIL`, `$FF2E` bank ID, `$FFFA–$FFFF` vectors — **never touched by user code** |

Note: Each bank's alternate 4 KiB LC Bank 1 (`$D000–$DFFF` via `$C083`) is **not used** by `msh` or `awk`.

---

## 2. Measured Runtime Memory Budgets (`llvm-readelf -S`)

On cold load from ProDOS, the flat `BIN` file packs `.lc` at the tail (`__maux_lc_lma = ADDR(.data) + SIZEOF(.data)`). Before `.bss` zeroing or `main()` runs, `crt0-lc.S` (`.init.020`) copies `.lc` up to `$D000+` in the process bank's LC Bank 2. Runtime `.bss`, `.maux_datasave`, `.noinit`, and the heap then **reuse** the low RAM starting at `__maux_lc_lma`, reclaiming up to 12 KiB of flat RAM below `$BE00`:

| Metric | `msh.bin` (`apps/maux/msh.c`) | `awk.bin` (`apps/maux/awk.c`) |
|---|---:|---:|
| Flat `BIN` file size on disk | `46,448 B` (`$0800..$BD70`, `656 B` below `$BE00`) | `44,688 B` (`$0800..$B690`, `2,416 B` below `$BE00`) |
| Flat resident `.maux_entry` + `.text` + `.rodata` + `.data` | `34,725 B` (`$0800..$8FA5`) | `33,851 B` (`$0800..$8C3B`) |
| `.lc` overlay (`$D000+`, `12,032 B` max) | `11,723 B` (`$D000..$FDCB`, **97.4%** full, `309 B` free) | `10,837 B` (`$D000..$FA55`, **90.1%** full, `1,195 B` free) |
| `.bss` + `.maux_datasave` + `.noinit` (overlaid at `__maux_lc_lma`) | `2,020 B` (`$8FA5..$9789`) | `5,490 B` (`$8C3B..$A1AD`) |
| LLVM-MOS soft stack (`$B700..$BEFF`) | `2,048 B` (`__stack = $BF00`, `2 KiB` reserve) | `2,048 B` (`__stack = $BF00`, `2 KiB` reserve) |
| **Runtime free heap (`__heap_start .. $B700`)** | **`8,055 B` (~7.9 KiB)** | **`5,459 B` (~5.3 KiB)** |
| Peak hardware stack observed (MAME 0.285 profile) | `60 B` (`maux-pipe-msh`) | `152 B` (`maux-awk`) |
| Cold LC copy cost in `crt0-lc.S` | ~200K cycles (~0.20 s) once per cold bank | ~185K cycles (~0.18 s) once per cold bank |
| Warm respawn LC copy cost (`lazyfree.s` hit) | **0 cycles** (`__maux_lc_done == $5A` skips copy) | **0 cycles** (`__maux_lc_done == $5A` skips copy) |

### What Lives in `.lc` vs Low RAM

- **`msh` (`LC_CODE`):** Cold/bounded helpers — arithmetic evaluator (`$((...))`), globbing, heredoc parsing, interactive VT100 line editor/history, `test`/`[` evaluator, and compound-statement parsers. Hot dispatch, `msh_fork()`, `maux_lc_reload()`, and `maux_spawn()` live in low RAM (`$0800..$8FA5`).
- **`awk` (`LC_FN`):** Compiler front-end (lexer, recursive-descent parser, bytecode emitter, `slurp()`) plus string built-ins (`builtin_run()`, `subst()`). The hot bytecode VM loop (`run()`), field splitting, and associative array engine live in low RAM (`$0800..$8C3B`) — profiled at only `1.7%` of active cycles spent in LC (`lc.aux.b05`) during `maux-awk`.

---

## 3. Bank-Switching, Syscall, IRQ, `fork()`, and `lazyfree` Implications

### A. Alignment with `maux`'s Single-Latch LC Contract (`docs/LANGUAGE-CARD.md`, `check-lc`)

`maux` enforces a machine-wide Language Card invariant ("one latch, one steady state", verified by `make check-lc`):
- Because the Apple IIe MMU write-enable flip-flop is **global across all banks and cannot be read back via `$C011–$C018`**, `maux` bans all write-protecting and read-ROM softswitch spellings (`$C080`, `$C081`, `$C082`, `$C084–$C08A`, `$C08C–$C08F`) tree-wide.
- Only `$C08B` (`LCBANK2_RAM`: read RAM + write-enable, Bank 2) and `$C083` (`LCBANK1_RAM`: read RAM + write-enable, Bank 1) are permitted. ProDOS MLI likewise uses `$C08B` exclusively.
- **Compliance:** Both `crt0-lc.S` and `msh.c` (`maux_lc_reload()`) touch **only `$C08B`** (double-read to latch write-enable) and never touch Bank 1 (`$C083`) or any write-protecting switch.

### B. Syscalls and Preemptive Timer IRQs While Executing Inside `$D000–$FEFF`

- **Syscall entry (`ffpage.s`, `entry.s:139`):** Calling `jsr $FF00` from `.lc` (or calling any libc/SDK wrapper from `.lc`) pushes the `$D000–$FEFF` return address onto the process's aux stack, switches `RAMRD/RAMWRT/ALTZP` to main, and stores `stz K_LCBANK` (`0` = Bank 2) in the caller's zero page.
- **Preemptive IRQ entry (`ffpage.s`, `entry2.s:36–40, 68–72`):** When a 60 Hz timer IRQ interrupts code executing in `$D000–$FEFF`, the 65C02 vectors through the bank's `$FFFE` stub, captures `K_LCBANK` (which is `0` = Bank 2), runs the scheduler in main RAM, and on return (whether same process or after switching `$C073` to another bank and back) restores `ALTZPAUX` + `BANKSEL` + `lda LCBANK2_RAM` (`$C08B`) before `RTI` back into `$D000–$FEFF`.
- **Constraint 1 — Read-only `.lc` invariant:** Although `maux` keeps global write-enable latched, `.lc` sections MUST contain **code and read-only data only** (no mutable globals or self-modifying code) so a warm respawn (`lazyfree.s`) starts from clean code without re-copying `.lc`.
- **Constraint 2 — Never switch to LC Bank 1 (`$C083`) across syscalls:** `entry.s:139` unconditionally resets `K_LCBANK = 0` on syscall entry; `msh` and `awk` never use Bank 1.
- **Constraint 3 — No `proshim` interaction:** A ProDOS tenant (`proshim`) runs in its own bank with interrupts masked during its read-ROM window; it cannot observe or corrupt another bank's LC RAM.

### C. `fork()` Does NOT Copy Aux LC RAM (`procfork.s:57–62`)

By settled `maux` kernel ABI (`src/kernel/procfork.s`), `fork()` copies `$0000–$BEFF` and stamps a fresh `$FF00–$FFFF` trampoline page in the child's aux bank, leaving `$D000–$FEFF` **undefined** (copying 16 KiB of LC RAM would more than double `fork()` cost for normal processes).

- **`awk`:** Never calls `fork()` on `maux`; `system()` and piped `print | "cmd"` use direct `maux_spawn("/bin/msh", ...)` (falling back to `/bin/sh`). Zero `fork()` LC hazard.
- **`msh`:** Every external command and external pipeline uses direct `maux_spawn()` (zero `fork()`). For shell subshells `( ... )`, compound pipelines (`cmd | while read ...`), command substitutions `$(...)`, and background shell lists, `msh` calls `msh_fork()` (`apps/maux/msh.c:349`, located in **low RAM**):
  1. Immediately after `fork() == 0`, before calling any `LC_CODE` function, the child runs `maux_lc_reload()` (also in low RAM).
  2. `maux_lc_reload()` opens `self_path` (`/bin/msh`), seeks to `__maux_lc_lma - 0x0800`, and reads the `11,723 B` `.lc` slice in 128-byte chunks into `$D000..$FDCB`, re-latching `(void)*lc; (void)*lc;` (`$C08B`) before each `memcpy()` so even if ProDOS MLI or a future driver touched LC switches during `read()`, writes always land.
  3. **Operational constraints for integrators:**
     - `/bin/msh` must remain readable at `self_path` while forked `msh` subshells run (if `msh` is renamed or unlinked while running, `msh_fork()` exits `126`).
     - Each forked `msh` subshell incurs ~92 `read(128)` calls (~11.7 KiB ProDOS/SmartPort read) to populate its private LC bank — keep subshell forks out of tight loops where external `maux_spawn` or in-process builtins suffice.
     - `msh_fork()` and `maux_lc_reload()` MUST remain in flat low RAM (never annotated `LC_CODE`).

### D. `lazyfree.s` Warm Bank Reuse (`__maux_lc_done`)

- `maux`'s lazy-free cache (`src/kernel/lazyfree.s`) retains recently exited banks tagged with their executable path and skips ProDOS cold-reload when the same binary is spawned again.
- `crt0-lc.S` places `__maux_lc_done` (initial value `0`) in `.rodata` (not `.data` or `.bss`), and stamps it `$5A` after copying `.lc` to `$D000+`:
  - **Cold spawn:** ProDOS loads the flat BIN from disk -> `__maux_lc_done == 0` -> `.init.020` copies `.lc` to `$D000+` -> sets `__maux_lc_done = $5A` -> `.init.050` snapshots `.data` -> `.init.200` zeroes `.bss` (reclaiming the low `.lc` copy).
  - **Warm respawn:** `lazyfree.s` reuses the bank without disk reload -> `__maux_lc_done == $5A` -> `.init.020` skips the LC copy (avoiding overwriting `$D000+` with stale `.bss`/heap bytes that now sit at `__maux_lc_lma`!) -> `.init.050` restores `.data` from `.maux_datasave` -> `.init.200` zeroes `.bss` -> `$D000+` remains intact and ready!
- **Critical invariant:** Because `.bss` and heap overwrite `__maux_lc_lma` during execution, `__maux_lc_done` MUST never be cleared on warm respawn, and `link-lc.ld`'s assertion guarantees `.maux_datasave` never overlaps the 256-byte `BC_ZPAGE` at `__maux_file_end`.

### E. Impact on Multi-Process Concurrency & Bank Count

- Each running `msh` or `awk` process consumes **exactly 1 RAMWorks aux bank** (64 KiB, including its own 16 KiB LC RAM) — identical to any flat `maux` binary; LC overlays consume **zero** extra process banks and **zero** `SYS_POOL` data-pool banks.
- Hardware requirement is unchanged: `maux` requires RAMWorks (`$C073`) with per-bank aux LC RAM (standard on RAMWorks III / RAMWorks IIII and MAME `rw3`).
