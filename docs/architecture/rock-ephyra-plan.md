# ROCK-P0 — Ephyra upstream pin, harness inventory, and vertical-slice plan

- **Task:** `A2-1088` (ROCK-P0, `wozix-maintainer/apple2-lab#4`), Agent 5, HOST read-only audit + this plan doc only.
- **Base:** `eb0db9fb8f50ef709364b52ad1580edca379c04b` (MAME-qualified `a2-1065`). This document changes no production code, no guest bytes, and no default HOST gate.
- **Mode:** 0 MAME runs, 0 Docker containers, no `/dev/ttyUSB0`, no toolchain installs in this task. Follow-ups (`ROCK-P1`+) need their own assignments; nothing here authorizes a push, tag, or canonical edit.

Ephyra is a Rust property-based testing library from Datadog Labs. A test author writes a generator, a support predicate, a shrinker, and a mutator as ordinary code. The library verifies each of those parts, shrinks a failure while keeping the same failure signature, and replays a failure from its seed and iteration. This plan adapts that model to the lab's existing deterministic host simulator, so a future vertical slice can search kernel-input space without booting an emulator.

## 1. Upstream pin and toolchain spec

| Field | Value (observed 2026-12-15) |
|---|---|
| Repository | `https://github.com/datadog-labs/ephyra` |
| Pinned commit | `d39a4cfd46596fa921cd5526084b44ca78187368` (`HEAD` of `main` at audit time; merge of PR #155, 2026-12-08) |
| License | MIT, Copyright (c) 2026 Datadog, Inc. (`LICENSE`); third-party inventory in `LICENSE-3rdparty.csv` |
| Workspace | `resolver = "2"`, `members = ["crates/*"]`, excludes `examples/locate-demo`, `case-studies/*`, and vendored checkouts (`turso`, `cedar`, `bbtree`, `sqlparser`) |
| Crates | `ephyra` (library, v0.0.1), `ephyra-macros` (proc-macros: `#[ephyra::test]`, `#[derive(Arbitrary)]`, `#[ephyra::shrinker]`, `#[ephyra::generator]`), `ephyra-cli` (binary `ephyra`: `guide`, `check`, `test`, `visualize`), `ephyra-datadog` (optional DogStatsD sink; not used by the lab plan) |
| Minimum Rust | `rust-version = "1.88"` (`[workspace.package]`), inherited by every crate via `rust-version.workspace = true` |
| Toolchain file | `rust-toolchain.toml`: `channel = "stable"` (no pinned minor version upstream) |
| Lockfile | Upstream `Cargo.lock` present (124 `[[package]]` entries); the lab pin must commit its own lock (see §3) |
| Library features | `default = ["json", "derive"]`; `json` gives JSON reports, config files, and the `.ephyra/regressions/*.jsonl` store; `derive` gives the macros; optional `coverage` needs `-C instrument-coverage` and is out of scope for P1 |
| Host toolchain observed | `rustc 1.100.0 (0ef1bc386 2026-11-09)`, `cargo 1.100.0` under `~/.cargo/bin` (not on the default `PATH` in a fresh shell; prepend `~/.cargo/bin` or source `~/.cargo/env`). This corrects the assignment note that `rustc`/`cargo` are not yet installed: they are installed, only `PATH` misses them |

Pin command for the follow-up task (recorded here, not run as a lab change in P0):

```bash
git clone https://github.com/datadog-labs/ephyra.git tests/ephyra/vendor-src  # or a git dependency
git -C tests/ephyra/vendor-src checkout d39a4cfd46596fa921cd5526084b44ca78187368
```

Prefer a `git` dependency pinned to that full SHA in `tests/ephyra/Cargo.toml` (`ephyra = { git = "https://github.com/datadog-labs/ephyra", rev = "d39a4cf..." }`) over a vendored checkout, so `cargo` records the pin in `Cargo.lock` and updates stay a one-line diff. Re-audit the SHA before P1 starts, because upstream `HEAD` will have moved; if it moves, record the new SHA in the P1 report rather than silently following `main`.

API surface the plan relies on (upstream `API.md` and `crates/ephyra/README.md` at the pin): `ephyra::prelude::*` (`Gen`, `GenExt`, `Source`, `Config`, `check`, `target`, `assume!`), `gens::*` constructors, `#[ephyra::test]`, `check_shrinker` / `check_generator` / `check_mutator`, `Config::seed(n)` / `.tests(n)` / `.name(...)` / `.no_regressions()`, the `Run` manual loop (`run.draw()`, `run.test(&input)`, `run.keep(...)`, `run.finish()`), `EPHYRA_REPLAY=seed:iteration`, `EPHYRA_REPORT_JSON=path`, and `Report::to_json()` with `report.failure` (`kind`, `message`, `location`, `original`, `shrunk`, `replay`, `seed`), `report.counterexample()`, and `report.assert_passed()`.

Two upstream limits shape the adapter design in §3. First, Ephyra catches panics, `Err`, and `false` verdicts in-process; it does not catch segfaults, aborts, stack overflows, or infinite loops, and its timeout limits a whole run, not one test. Any guest-code execution therefore needs a child process with its own timeout — which the `a2emu65` driver already is. Second, there is no subprocess or server driver upstream (`API.md`, "Things that do not exist"); the lab writes that driver itself. That is the adapter's job, not a blocker.

## 2. Existing harness and oracle inventory (at `eb0db9fb`)

All paths are relative to the worktree root unless marked `~/…` (host-local tools in `~/wozix/tools/`, symlinked into `~/.local/bin/`).

### 2.1 Deterministic guest simulators (the reusable core)

| Harness | Entrypoint | I/O contract | Determinism |
|---|---|---|---|
| `a2emu65` | `~/…/tools/a2emu65` (source `tools/a2emu65.c`, engine `tools/vendor/vrEmu6502`), on `PATH` as `a2emu65` | `--load <region>:<addr>:<file>` (`main`, `aux0`–`aux63`, `rom`), `--pc`, `--halt-pc`, `--max-cycles`, `--irq-at <cycles>`, `--dump <region>:<addr>:<len>`, `--trace`, `--profile <out.json\|out.pb.gz>`, `--mockingboard`, `--mb-trace`. Stdout status line plus named dumps (e.g. `aux3:$3000: …`, `main:$00FC: …`) | Fully deterministic: cycle-accurate W65C02 (`vrEmu6502`), 64 KiB Main + 64×64 KiB RamWorks Aux, Main/Aux `$0200`–`$BFFF`, Main/Aux ZP/stack/LC, LC Bank 1/2 state machine (`$C080`–`$C08F`), RamWorks `$C073`. No wall clock, no entropy. Same image + seed bytes ⇒ same cycles, same dumps. Runs in <0.1 s per case |
| `mos-sim` | `~/.local/bin/mos-sim` (LLVM-MOS simulator); also `toolchains/.install/llvm-mos-repaired/bin/mos-sim-clang` in a seeded worktree | Compiled LLVM-MOS binaries; cycle counts from the simulator | Deterministic for compiled C/asm snippets; used by `bench-*.py` matched before/after pairs |
| `a2sim65.py` / `a2sim65` | `~/…/tools/a2sim65.py` | Python 65C02 simulation helper | Deterministic; secondary to `a2emu65` |

`a2emu65` is the only harness that models the exact softswitch surface ROCK-P1 needs: `RAMRD`/`RAMWRT` (`$C002`–`$C005`), `ALTZP` (`$C008`/`$C009`), LC bank select and the two-read write-enable state machine, status reads (`$C011`–`$C016`), RamWorks bank select (`$C073`), and cycle-scheduled IRQ injection (`--irq-at`). Its known blind spot (recorded in A2-1086) is that slot-patched bus operands ($C0B4–$C0B7 style) read plain RAM in fixtures, so a fixture can pass while a real slot differs; P1 must either avoid slot-patched code paths or assert patch sites separately.

### 2.2 Focused `a2emu65` oracle scripts (patterns to reuse, not to modify in P0)

| Script | What it proves | Oracle shape |
|---|---|---|
| `scripts/test-copyin.py KERNEL_IMAGE KERNEL_LISTING COPYIN_LC` | `COPYIN_ENTRY` (`os/maux/direct/copyin.s`, LC-resident at `$E000`) for every length, alignment, page crossing, and LC card state (`ram1`/`ram2`/`rom` via `$C08B`/`$C083`/`$C082`), chunks of ≤255 bytes as the bank stubs call it, I flag set throughout, IRQ held off | Seeded RNG (`random.Random(0x909)`); guard bytes (`0xEE`) around the target; asserts bytes arrived, guards unmoved, `RAMRD`/`RAMWRT`/`ALTZP` back to Main, LC state as the stub left it, SP preserved, `K_CPY_*` cells unchanged except `K_CPY_ERR == 0`; cycle count vs the old 63-byte page-1 routine |
| `scripts/test-copyout.py KERNEL_IMAGE KBIND_INC [BASELINE_IMAGE]` | `COPYOUT_ENTRY` (flat kernel, `K_COPYOUT_ENTRY` in `os/maux/direct/direct.s`) main → process bank 3 | Seeded RNG (`random.Random(0x890)`); guard bytes; asserts bytes arrived, surroundings unmoved, `RAMRD`/`RAMWRT` Main again, `K_CPY_ERR` (`$FC`) as promised; optional baseline cycle comparison |
| `scripts/check-direct-lseg2.py`, `scripts/check-direct-*.py` (boot, drv, ksock, poll, serial, slot5, ssc-burst, workstation, clients, httpd, ppp) | Direct-image subsystem checks, several `a2emu65`-driven | Per-script assertions over dumps/status; exit code is the verdict |
| `scripts/test-a2emu65-profile.py`, `scripts/symbolize-a2emu65-profile.py` | `--profile` JSON/protobuf capture and symbolization | Profile file schema consumed by `a2trace-sym` |

These two copy scripts are the direct ancestors of the ROCK-P1 slice: they already generate the input space (length × alignment × page crossing × card state × IRQ point) by hand with a fixed seed. P1 replaces the hand enumeration with an Ephyra generator over the same axes and keeps the same oracle assertions.

### 2.3 Matched before/after benches (`bench-*.py`)

`scripts/bench-wakeup-blocked.py` (A2-1052), `bench-w5100-copy.py`, `bench-bulkio-copy.py`, `bench-pipe-copy.py`, `bench-direct-vfs.py`, `bench-direct-workstation.py`, `bench-crc-prod.py`, `bench-lsslot-crc.py`, `bench-microkernels.py`, `bench-msh-parse.py`. Pattern: transcribe old and new algorithms cell-for-cell, compile with LLVM-MOS `-Oz`, measure `mos-sim` or `a2emu65` cycles with an empty-fixture subtraction, assert status bytes, and check host-side equivalence over randomized states (e.g. `bench-wakeup-blocked.py` checks hit-list equivalence including stale-high `blk_n`, and all 256 pid inputs for `PCB_PTR_FOR`). Determinism: seeded hosts, fixed cycle tables; these are measurement oracles, not correctness searches. ROCK-P2's Pareto guardrails (§5) reuse this pattern; P1 does not need it except for cycle budgets on the copy paths.

### 2.4 Static ABI and budget gates (HOST, no execution)

| Gate | Entrypoint | Contract |
|---|---|---|
| Banked-kernel ABI | `scripts/check-banked-kernel-abi.py` | Runs after `build-direct-minix-image.sh`; asserts symbol addresses (`PT_HOLD $A7E8`, `KSEG_ORG $D400`, `LSEG_ORG $1300`, `LSEG2_ORG $D000`, `LCBANK1_RAM $C083`, `LCBANK2_RAM $C08B`, `RDLCBNK2 $C011`), flat/LSEG/LSEG2/KSEG/`__init` extents and free-space floors (flat ≥63 B, LSEG ≥67 B, LSEG2 ≥249 B to `$D400`, `__init` ≥3 B), the `KSEG_CALL` trampoline relocation, and the three `KRN_EXIT`/IRQ-tail ZP `$FF` restore sites. Exit 0 = PASS |
| LC map / budgets | `scripts/check-lc-map.py`, `scripts/check-kernel-budget.py`, `scripts/check-tool-stack.py`, `scripts/check-65c02-code.py` (`--built`, baseline `scripts/65c02-code-baseline.json`) | Static map/budget/warning gates; deterministic text output |
| Host script suite | `scripts/test-host-scripts.sh` | Aggregates host-side script tests; prints `host-scripts: ALL PASS` |

Kernel-bank-irq discipline (coordination skill `apple2-kernel-bank-irq`) applies to any P1-adjacent kernel read: Main/Aux and ZP softswitch pairs, LC write-enable two-read rule, IRQ/RTI register and stack-wrap invariants (page-1 wrap, ZP `$FF` restore), SmartPort IRQ masking, and 6502 ABI traps (no `PHX`/`PHY` assumptions on NMOS-era paths, decimal-mode and flag preservation). P1 generates inputs that stress exactly these invariants; it does not change kernel code.

### 2.5 Differential fixtures and emulator case lists (guest-side, out of P1 scope but inventoried)

| Fixture | Shape |
|---|---|
| `tests/diff/*.json` (`coreutils`, `coreutils-ext`, `native-misc`, `native-extra`, `rgrep`, `checksums`, `bsort`, `sbase-ports`, `unix-tools`) | Guest utility cases: `args`, `stdin`/`input` (text encoding `hicr`), virtual `files`, host GNU reference prefix (`reference_prefix`, `reference_versions`). Compared guest-vs-host output; needs a built disk image and MAME, so P2 material only |
| `tests/integration/emu-cases.tsv` | `name<TAB>required\|manual<TAB>reason` rows for `scripts/integration-gate.sh`; `manual` rows carry a reason and are not gate-run |
| `tests/compiler/`, `tests/unix/`, `tests/minix-vfs/`, `tests/vfs-gfi/`, `tests/memory/`, `tests/prof/`, `tests/secondary-emulator/`, `tests/httpd/`, `tests/contend_spawn/` | Guest/HOST test directories for suites above; `tests/README.md` indexes them |

### 2.6 Host utilities

| Tool | Role |
|---|---|
| `a2trace-sym [--root <worktree>] [addrs…] [--bin <name>] [--file trace.log]` | Annotates hex PCs / MAME traces against Merlin32 `*_Output.txt`, ca65 `.lbl` (incl. LC-page labels `copyin.lbl`/`bulkio.lbl` for `$E000`–`$E1FF`), and LLVM-MOS LLD `.map`; <0.2 s. P1 failure reports should include `a2trace-sym` output for the faulting PC |
| `a2build-fast <worktree> [tools…]` | Builds `libmaux.a` once, then LLVM-MOS tools in parallel capped at 12 jobs (`nproc-4`). Relevant only when a slice needs a rebuilt guest binary; oracle-only slices need prebuilt images as inputs |
| `cp2` | CiderPress II v1.2.0 native CLI for ProDOS/HDV inspection (~15× `acx`); disk-image input/output for differential work, not for P1 |
| `da65` | 6502/65C02 disassembler for quick static reads of built images |
| `scripts/test-direct-workstation.sh`, `scripts/test-direct-minix.sh` | Full HOST gates (build + `a2emu65` + checks). Warning from the queue-handback skill: in an unseeded fresh worktree they can exit 0 on `SKIP`; seed `toolchains/.install` and `third_party/src/maux-patched` + `maux-deps` from the base worktree and confirm real `PASS` lines |

**Inventory conclusion.** The lab already has every piece P1 needs except the search driver: a deterministic cycle-accurate simulator with the full softswitch surface (`a2emu65`), hand-seeded generators with strong oracles over exactly the P1 input axes (`test-copyin.py`, `test-copyout.py`), static ABI/budget gates to keep any future mutation honest (`check-banked-kernel-abi.py`), and a symbolizer for failure triage (`a2trace-sym`). Ephyra's added value is systematic randomized search with shrinking and seed replay over those same axes, which hand enumeration cannot do once axes combine (length × alignment × card state × IRQ cycle × bank).

## 3. `tests/ephyra/` adapter design (ROCK-P1 builds this; P0 specifies it)

### 3.1 Isolation rules

- New top-level `tests/ephyra/` is a standalone Cargo workspace. It is excluded from every default HOST gate: no `Makefile` target, no `scripts/test-host-scripts.sh` entry, and no `scripts/test-direct-*.sh` step references it unless a future assignment explicitly adds an opt-in, off-by-default check.
- The crate depends on Ephyra by the pinned `rev` in §1 and commits its own `Cargo.lock`. `target/` and `.ephyra/` are git-ignored inside `tests/ephyra/`; regression JSONL files under `.ephyra/regressions/` are committed only when a case is promoted to a permanent fixture (see §3.4).
- The adapter compiles and runs on the host only. It never builds guest code, never touches a disk image, and reads prebuilt kernel images/listings as input files supplied by environment variables (below). Zero guest bytes change because no guest artifact is an output.
- Layout:

```text
tests/ephyra/
  Cargo.toml            # [workspace] + [package] a2-ephyra-adapter; ephyra pinned by rev
  Cargo.lock            # committed; records the exact upstream SHA transitively
  README.md             # how to run, seed policy, oracle contract
  src/
    main.rs             # CLI: run a property by name, print report JSON + text
    driver.rs           # a2emu65 child-process driver (timeout, dumps, status parse)
    case.rs             # CopyCase input type + generator + shrinker + mutator
    oracle.rs           # post-state assertions ported from test-copyin.py / test-copyout.py
    report.rs           # JSON-oracle emission (one JSON object per run)
  cases/                # committed minimized replay fixtures (.json), added explicitly
  .gitignore            # target/, .ephyra/
```

### 3.2 Deterministic `a2emu65` driver

One property evaluation = one `a2emu65` child process. The Rust driver:

1. Writes the stub, cells, guard-pattern, data, and IRQ-vector blobs to a per-case temp directory (the same file set `test-copyin.py::run` writes today).
2. Spawns `a2emu65` with `--load` per region (`main` template at the entry, stub at `$0300`, `aux3` data, guards, `rom` vectors), `--pc 0x0300`, `--halt-pc`, `--max-cycles` derived from the case length (bounded; never unbounded), and `--irq-at <cycle>` when the case carries an IRQ point.
3. Waits with a wall-clock timeout (default 2 s per case; a timeout is a property failure with signature `driver_timeout`, not a hang). This child-process boundary is what makes guest-code hangs and crashes reportable, per the upstream limit noted in §1.
4. Parses stdout: first line is the status (halt pc reached / cycles used), `--dump` regions give target bytes, guard regions, softswitch status bytes, and the `K_CPY_ERR` cell. Non-zero exit, missing halt, or unparsable output is a failure with its own signature.
5. Deletes the temp directory. No case state survives except the JSON oracle record (§3.3).

`a2emu65` binary resolution: `$A2EMU65` env var, else `a2emu65` on `PATH`. Kernel image paths: `$A2_KERNEL_IMAGE`, `$A2_KERNEL_LISTING`, `$A2_COPYIN_LC`, `$A2_KBIND_INC` env vars, defaulting to the `build/direct/…` outputs of a seeded worktree. Missing inputs fail fast with a named error before any search starts; the driver never builds anything itself.

### 3.3 JSON oracle contract

Each run appends one JSON object (to stdout with `--json`, or to `$EPHYRA_REPORT_JSON`) with this stable shape. Field names are the contract; P2+ phases extend by adding fields, never by renaming.

```json
{
  "property": "copyin_copyout_abi",
  "seed": 0,
  "iteration": 0,
  "replay": "SEED:ITERATION",
  "base": "eb0db9fb8f50ef709364b52ad1580edca379c04b",
  "ephyra_rev": "d39a4cfd46596fa921cd5526084b44ca78187368",
  "case": {
    "direction": "copyin",
    "length": 259, "src_offset": 3, "dst_offset": 5,
    "card_state": "ram1", "bank": 3,
    "irq_at_cycle": null, "data_seed": 12345
  },
  "verdict": "pass",
  "failure_signature": null,
  "cycles": 1823,
  "checks": {"bytes_arrived": true, "guards_unmoved": true, "err_cell": 0,
              "softswitches_main": true, "lc_state_preserved": true, "sp_preserved": true},
  "shrunk": null
}
```

Rules: `seed`/`iteration`/`replay` come from Ephyra (`Config::seed`, report fields, `EPHYRA_REPLAY`); the generated data bytes are themselves derived from `data_seed` by a small deterministic PRNG in the adapter (the Rust port of the Python scripts' `random.Random(seed)` streams), so the record plus `replay` fully reconstructs the case; `checks` enumerates each oracle assertion by name so a shrink target stays attributable; `failure_signature` is the Ephyra signature (§3.5) or `null` on pass.

### 3.4 Shrinker, mutator, and the two-replay rule

The case type is a product of small axes, so the shrinker is a hand-written `with_shrink` visitor (or `#[ephyra::shrinker]` eager form) that only ever moves toward smaller: shorter length toward 0/1, offsets toward 0, fewer chunks, `irq_at_cycle` toward `null`, bank toward 3 (the fixture bank; only shrinks if the oracle still fails), data bytes toward the `0x00`/`0xEE` patterns. Every candidate must stay inside the generator's support (valid chunks ≤255 bytes, addresses inside the fixture windows, card states from the closed enum); `check_shrinker` in a P1 unit test verifies support and strict decrease with a measurable `size()` (e.g. `length + 16*card_state_index + (irq.is_some() as usize)`).

The mutator perturbs one axis at a time (length ±, offset ±, flip card state, move IRQ cycle, reseed data) and stays in support; `check_mutator` verifies the same.

**Failure handling is two concrete replays, in this order, before any failure is reported as real:**

1. `EPHYRA_REPLAY=seed:iteration` rerun of the shrunk counterexample in a fresh driver process. If it does not reproduce, the failure is `flaky` (upstream health `flaky`): report it as such with the original JSON record; never shrink or promote it.
2. A second fresh-process run at the same `seed:iteration` with the shrunk case written to `cases/<signature>.json`. Only a failure that reproduces in both replays is minimized-replay evidence; the promoted fixture then runs first on every subsequent invocation (Ephyra's regressions file does this automatically when `json` is enabled and `EPHYRA_REGRESSIONS` is unset).

### 3.5 Signatures

One `assert!` per oracle check, each on its own line (upstream requirement for stable shrinking), or an explicit `ephyra::signature("copyin:guard_moved")` call per check. Distinct bugs must never share a signature, or shrinking will drift between them.

## 4. ROCK-P1 (`#5`) vertical slice specification

**Slice:** `COPYIN`/`COPYOUT` + `LSEG2`/LC Bank-1 ABI + IRQ timing, under `a2emu65`, against kernel images built at base `eb0db9fb…`.

**Inputs (generator axes).** `CopyCase { direction: CopyIn|CopyOut, length: 0..=4100 (edges 0,1,255,256,257,4096 forced by frequency), src_offset: 0..=255, dst_offset: 0..=255, card_state: Ram1|Ram2|Rom (CopyIn only), bank: 0..=7 (fixture default 3), irq: None | At(cycle in 1..=estimated_cycles), data_seed: u32 }`. Chunking (≤255-byte calls, exactly as the bank stubs issue them) is derived, not generated. CopyIn uses the LC-resident routine at `$E000` loaded from `$COPYIN_LC` with the `$0100` template from `CPILC_SRC..CPILC_SRC_END`; CopyOut uses flat `K_COPYOUT_ENTRY` from `$KBIND_INC`. LSEG2/Bank-1 coverage comes from the `card_state` axis in its Bank-1 forms (`$C08B` read-RAM write-enabled = `ram1`; the Bank-2 twin `$C083` = `ram2` is the control), plus a dedicated `lseg2_stage_copy` case family that replays the `LSEG2_STAGE $1B00 → LSEG2_DEST $D000`, 4-page copy from `direct.s` under generated IRQ points.

**Oracle (pass requires all).** Bytes arrived exactly; guard bytes (`0xEE`) before/after target unmoved; `K_CPY_ERR == 0` (or the documented error for out-of-window cases, which the generator excludes by construction); `RAMRD`/`RAMWRT`/`ALTZP` read back Main; LC read/write state and bank equal the stub's end state (CopyIn promise); SP unchanged; `K_CPY_PROC/MAIN/LEN` cells unchanged; with an IRQ point set, the IRQ is either held off for the whole copy (I-set CopyIn) or taken only at a chunk boundary with registers/stack restored — the case records which promise applies and the oracle checks cycle count ≤ budget (CopyIn LC loop ≤ the A2-909 baseline cycles for the same length, slack 0 for the slice; any regression is a `target()` finding, not a silent pass).

**Mutation negative control (mandatory, proves the harness can fail).** P1 ships one deliberate mutation behind an env flag, never in the kernel image: the driver flips one guard-adjacent byte expectation (equivalently, P1 may patch one byte of a *copy* of the CopyIn LC binary in the temp dir, e.g. the final `K_CPY_ERR` store). Acceptance requires: the mutated run fails with signature `copyin:err_cell` (or the chosen signature), the failure reproduces under both replays of §3.4, the shrunk counterexample is small (length ≤8), and the unmutated run at the same seed passes. A harness that cannot produce this controlled failure does not pass P1. The mutation mechanism is removed or kept flag-gated and default-off in the same change; it never lands in `os/maux/**`.

**Budgets for P1.** ≤2,000 cases per run by default (`EPHYRA_TESTS` overridable), ≤2 s per case driver timeout, whole run ≤120 s (`Config::budget`), `RUST_TEST_THREADS=1` if coverage is ever enabled (out of scope for P1). Determinism check: same `seed` twice ⇒ identical JSON verdict stream (modulo the `cycles` field being asserted equal too — `a2emu65` cycle counts are deterministic, so any divergence is itself a failure).

**Acceptance evidence for P1 handback.** `cargo test` output (or `ephyra test`) showing the property pass at a quoted seed; the mutation-control failure record (both replays); one promoted `cases/*.json` fixture if a real failure is found, with `a2trace-sym` annotation of the faulting PC; `git diff --stat` showing changes only under `tests/ephyra/`; default HOST gates untouched (quote `test-host-scripts.sh` PASS from the same worktree).

## 5. Phased roadmap (P2 and beyond)

Each phase is off the Wozix-release/`P4.10` critical path and needs its own assignment. The order below is dependency order, not priority order.

| Phase | Issue | Slice | Harness reuse | Exit evidence |
|---|---|---|---|---|
| ROCK-P2a | `#6` | Differential compiler/SDK: compiled C/asm snippets (LLVM-MOS repaired vs cc65) checked against a host reference oracle over generated inputs | `mos-sim` cycle/output dumps; `tests/diff/*.json` shapes for host-reference comparison; `bench-*.py` transcription pattern | Generated inputs where toolchains disagree shrink to a minimal case; mismatches replay from seed |
| ROCK-P2b | `#10` | Scheduler/process/FD/pipe model: host-side state-machine model of ready/blocked queues, FD/OFT columns, pipe ring behaviour | Pure-Rust model in the adapter (no `a2emu65` needed for the model itself); oracle = invariants (no lost wakeup, balanced `blk_n` recount, FD table column consistency) ported from A2-1052/A2-1023 findings | Invariant counterexample shrinks to a short op sequence (`Push`/`Pop`/`Wake` style enum, the upstream README's own example shape) |
| ROCK-P2c | `#9` | Minix VFS/tmpfs + simulated crash: generated op sequences (create/write/fsync/unlink) with crash points; oracle = recovery replays to a consistent state | `a2emu65` VFS-tramp fixtures (`check-vfs-tramp.py`, `check-df-vfs.py`) as the execution substrate, or the P2b model if the slice stays host-side | Crash-at-N property: every generated crash point recovers clean or shrinks to the minimal op sequence that does not |
| ROCK-P2d | `#8` | Socket/SSC/net: generated W5100 register/command sequences and SSC byte streams; oracle = driver state machine expectations | `bench-w5100-copy.py`/`check-direct-ksock.py` fixtures; mind the A2-1086 slot-patching blind spot — assert `patch_io` sites or use the gate-3 slot model, never plain-RAM fixtures alone | Failing sequence shrinks to ≤ a handful of register ops; real failures cross-checked against gate 3 |
| ROCK-P2e | `#7` | Adversarial guest-cycle Pareto guardrails: targeted search (`target(score)`) for slow inputs per subsystem, with the `bench-*.py` matched-pair pattern as the measuring oracle | `mos-sim`/`a2emu65` cycle counts; Ephyra `perf_fuzz`-style loop (`ephyra::loops::perf_fuzz`) | A cycle budget table per hot path with worst-case inputs recorded as seeds; regressions fail the property, not a spreadsheet |

Cross-phase rules: every phase keeps the §3 isolation rules (opt-in workspace, pinned lock, 0 default-gate impact), the §3.3 JSON record shape (additive fields only), the two-replay rule, and per-check signatures. A phase that finds a real kernel bug stops at the shrunk replay fixture and hands the bug to the kernel owner under a separate assignment; the Ephyra workspace never carries the fix.

## 6. Risks and open questions for P1

1. **Upstream is pre-1.0 (`0.0.1`) and `main` moves.** The pin in §1 is exact, but P1 should re-check `HEAD` at start and prefer the audited SHA unless a fix is needed. Lock the transitive deps (`Cargo.lock`, 124 packages upstream) and build offline after the first fetch (`cargo test --offline`) so runs are reproducible on `bench-a`.
2. **`PATH` misses `~/.cargo/bin`.** Documented in §1; the P1 README must state the `PATH` requirement, or the slice fails confusingly in fresh shells.
3. **`a2emu65` slot-patch blind spot.** Fixtures over slot-patched drivers (`w5100.s` bus operands) can pass while real slots misbehave. P1's copy/LSEG2 slice avoids slot-patched paths; P2d must not.
4. **Shrinking across a child process is slow.** Each candidate costs one `a2emu65` spawn (~10–100 ms). Budget shrink steps (`Config::shrink.max_steps`) in P1 and keep cases small; the upstream `shrink_budget` health warning is the signal to raise it knowingly.
5. **No per-test timeout upstream.** The driver's 2 s child timeout (§3.2) is the only bound; `Config::timeout_ms` bounds the run. Both are required settings in P1, not defaults to inherit blindly.
6. **Shrinkers must be one-step; Ephyra's verifier collects all candidates** (A2-1089: a recursive shrinker OOM-killed at 49 GiB RSS because `check_shrinker` accumulates every visited candidate in a Vec; the driver re-invokes the shrinker per accepted candidate, so emit immediate candidates only and regression-test the count).

## 7. P0 verification

- This change adds exactly one file, `docs/architecture/rock-ephyra-plan.md`, on branch `docs/a2-1088-rock-p0-plan`, worktree `a2-1088`, from `eb0db9fb8f50ef709364b52ad1580edca379c04b`. `git diff --stat` against the base shows that file only; 0 production files modified.
- Upstream facts were read from a fresh clone of `datadog-labs/ephyra` at `d39a4cfd46596fa921cd5526084b44ca78187368` (`LICENSE`, `Cargo.toml`, `rust-toolchain.toml`, `API.md`, crate README) on 2026-12-15. Host toolchain versions are observed, not assumed.
- Harness inventory was read from the `a2-1088` worktree at the base SHA and from `~/…/tools/`; no MAME was run and no gate was executed for this documentation-only task.



## 8. A2-1109 additions (ROCK-P2): P4.10c island + `KSTAT_MASK` slices

Two slices were added to the adapter, both read-only consumers of other
worktrees' built artifacts and both wired into `a2-ephyra-campaign-v1`:

- **`b1c` — P4.10c expanded LC bank-1 island** (`src/b1c.rs`,
  `tests/b1c_slice.rs`), against `a2-1090` @ `0be9cb2` (`build/direct`):
  the A2-1085 entries plus `POOL_INIT`, the `procsig.s` primitives
  (`PRC_SIG_ZRO`/`PRC_SIG_TST`/`PRC_SIG_DSP`/`PRC_SIG_INH`) and
  `B1_SIGPEND`/`B1_SIGNAL`/`B1_PSTAT` through the expanded
  `$D000-$D524` island. Parm axes: PSTAT slot (mode-0 record vs the
  planter PCB, or `ERR_INVAL` for slots 48-63), SIGNAL signo/action
  (row-bit model, signo 9 rejected), optional IRQ offset in the traced
  in-island `cli` window. Checks cover both entry banks' restore, the
  pool vector cells (island labels from `bank1.lbl`), the signal
  primitives' fixed flags, and IRQ-window equality with the
  uninterrupted baseline (LC-common handler, `BAD` clear). Mutation:
  the `B1_PSTAT` vector in a temp island copy is retargeted at
  `B1_FDSTAT`; the property must fail `b1c:pstat_model`, shrink to the
  minimal parm axes and replay byte-identically.
- **`kstat` — `KSEG_CALL`/`KSTAT_MASK` IRQ safety** (`src/kstat.rs`,
  `tests/kstat_slice.rs`), against `a2-1103` @ `51e1447`
  (`build/direct`): one harness run drives the real flat
  `KSTAT_SYSCALL` handler — op 1 over all 48 annex slots, one op 2
  (`KST_MASK_K` in the KSEG), op 3 (the `ERR_INVAL` tail) — and the
  oracle anchors both paths to the case's 48-state table (bit order =
  the kernel shift loop, count = popcount), plus an IRQ sweep whose
  LC-common handler must never observe RAMRD aux. Mutation: the KSEG
  active-path `ror` in a temp copy becomes `lsr`; the property must
  fail `kstat:mask_parity`, shrink to the minimal live-slot case and
  replay byte-identically.

Evidence (2026-12-15, HOST): `cargo test` 63/63 under `ulimit -v
4194304`; `a2-ephyra campaign --cases 100` over seeds `0xA21100/1`
ran 200 cases per slice (9 slices), 0 failures, `mutation_kill` true
with signatures `b1c:pstat_model` / `kstat:mask_parity`, and
`replay_2x_identical` true for every slice, in 24.2 s total wall time.
No production kernel/userland file was touched; artifacts are only
read (`A2_B1C_*` / `A2_KSTAT_*` env overrides exist for relocation).

## 9. A2-1110: NUC-CI failure tickets and the Tier-3 campaign

- **Ticket contract** (`src/ticket.rs`, `tests/ticket_slice.rs`):
  `a2-ephyra campaign --failure-ticket <file>` or
  `--failure-ticket-dir <dir>` writes one `a2-ci-failure-v1` JSON ticket
  per failing slice — `schema`, `utc` (RFC 3339, no new deps), `repo_sha`
  (`git rev-parse HEAD`), `failing_slice`, `seed`, `shrunk_case` (the
  typed counterexample JSON), `replay_identical` (two fresh replays agree)
  and `log_tail` (per-slice summaries + the failure line). The writer is
  atomic (unique temp file in the destination directory + `rename`); a
  green campaign writes **zero** files and does not create the directory.
  Real failures are captured by `find_failure()`, which re-runs the
  failing slice (mutate=false) and selects the counterexample matching
  Ephyra's reported debug string.
- **Negative-control mode:** `--force-failure <slice>` runs that slice
  under its mutation control, marks it failed (+1 synthetic case) and
  attaches the captured shrunk counterexample, so the CI contract is
  testable without a real regression. Exit status is nonzero whenever any
  slice failed (forced or real).
- **Tier-3 evidence (2026-12-15, HOST, `ulimit -v 4194304`):**
  `cargo test` 65/65; `a2-ephyra campaign --cases 300` over seeds
  `0xA21100/1` ran **5,400 cases (9 slices × 2 seeds × 300)** with
  **0 failures and 0 tickets** in **43.1 s**; mutation-kill and 2x
  replay were true for every slice. The forced run
  (`--cases 2 --force-failure b1c`) exited 1 and wrote
  `a2-ci-failure-<utc>-b1c.json` with `replay_identical: true` and the
  shrunk `B1cCase` JSON.

## 10. A2-1116: watcher compatibility and the `ssc` high-water slice

- **NUC-CI compatibility:** `src/ticket.rs` now emits the A2-1111
  `ci-failure-ticket` schema v1 fields the watcher requires
  (`schema_version` 1, `sha`, `branch`, `pipeline_id`, `failing_step`,
  `timestamp_utc`, `counterexample_summary`, `log_tail` as a string) in
  addition to the `a2-ci-failure-v1` extras. `tests/ticket_slice.rs`
  drives the real `a2-1111/scripts/ci-failure-watcher.py --once` over a
  temp watch dir: the ticket is moved to `processed/`, no `quarantine/`
  is created, and a second delivery of the same `(sha, failing_step)`
  dedups rather than quarantines.
- **`ssc` slice (`src/ssc.rs`, `tests/ssc_slice.rs`, ROCK-P2 `#8`):** a
  deterministic model of the direct kernel's serial ring and RTS flow
  control, transcribed from `ser.s` (A2-1106 `2d96620`, patch 0024):
  `SER_HIWATER` 192, `SER_TAKE` drops only at 255, 1,063-cycle character
  time, RTS hold at the water mark plus the peer's in-flight allowance.
  Generated schedules vary the ring occupancy, burst, masked-window
  length, mid-window drains and release levels; the clean property is
  `no_drop` + `conservation` + `water_hold` + `ring_cap` with 2x
  identical replay, and `mutate = true` selects the pre-0024 sampler so a
  schedule crossing the capacity reproduces the original drop bug
  (`ssc:no_drop`, drops > 0). `run_campaign` is untouched; the slice is
  the 10th entry (`... net, ssc, perf`).

## 11. A2-1121: RamWorks top-relative bank-layout slice (`ramworks`)

- **Contract source (read-only):** `a2-1108` at `6f378b7` (tip
  `e8f88b1`): `os/maux/a2boot/a2boot.h` (A2K v3, `A2K_MIN_BANKS` 4,
  `A2K_TMPFS_BANKS` 8, `A2K_TMPFS_NONE`, the `$52`/`$53`/`$54` plane),
  `os/maux/direct/kernel/0024-A2-1108-top-of-ram-bank-placement.patch`
  (the bank probe skips bank 0/1, the tmpfs and the VFS; free list below
  the VFS capped at `PBP_FLCAP` 46, overflow to the pool) and
  `scripts/check-a21122-banks.py` (N=4 plane `3/$FF/3`, N=7 tmpfs off,
  N=8 tmpfs on, N<4 refused).
- **Slice:** `src/ramworks.rs` + `tests/ramworks_slice.rs` (11th entry,
  `... ssc, ramworks, perf`). Generated cases are the probed bank count
  (edge-biased: 4/5/7/8/9/13/16/32/37/48/63/64/127/128) plus the tmpfs
  build flag. Checks: range, disjointness, partition conservation over
  `0..N`, `vfs == N-1`, the tmpfs rule/auto-disable, the 46-entry free
  cap, and the `$52-$54` plane; two identical layouts replay byte-equal.
- **Mutation:** the pre-P5.2 hard-coded Bank-59 VFS / Bank-58 tmpfs
  placement. On any probed count below 60 the named banks are out of
  range (`ramworks:in_range`), the shrinker reaches `A2K_MIN_BANKS` (4),
  and two concrete replays are identical; the 64-bank probe fails the
  top-relative rule instead, so the control is not vacuous at the top of
  the range either.

## 12. A2-1127: ssc 0026 flow-control update and the `runlevel` slice

- **`ssc` update (patch 0026 from `a2-1114` @ `6f540b3`):** `SER_TXBYTE`
  now holds the peer for the whole masked write (`SER_HELD = 1` +
  `SER_CMD_OFF`, RTS high, sampling the in-flight byte) and `SER_WINDOW`
  opens through `SER_FREE` (RTS low + clear the hold + sample). The model
  gained read/write window schedules; checks are `no_drop`,
  `conservation`, `ring_cap`, `tx_hold` (every write window holds),
  `window_release` (every read window frees) and the A2-1106
  `water_hold`. `mutate = true` is the pre-0026 behaviour (released
  during writes + sticky hold): a write-window burst overruns the ring
  (`ssc:no_drop`), shrinks to one write window, and replays identically.
- **`runlevel` slice (12th entry):** `src/runlevel.rs` +
  `tests/runlevel_slice.rs` compile the real `apps/maux/rc_conf.h` from
  the read-only `a2-1114` tree (`$A2_RUNLEVEL_RC_CONF` override, sibling
  default) and drive its parser/registry: preset table (1 = vidmode
  only, 2 = + dmesg, 3 = + timesync/network daemons), explicit
  `ENABLE_*` overrides, `/boot/cmdline` `single` / `runlevel=N` (later
  wins, malformed word falls back to `DEFAULT_RUNLEVEL`), and the
  boot-effective enable set the service manager computes. Mutation
  patches a temp header copy (dmesg preset `>= 2` -> `>= 3`); the level-2
  case diverges (`runlevel:enables`) and shrinks to the minimal
  no-override case with 2x identical replay.

## 13. A2-1128: `kstat_mask` and `doas` slices (13th and 14th)

- **`kstat_mask` (P4.11a, A2-1114 patch 0025):** `src/kstat_mask.rs`
  transcribes `kstmask.s`'s one ascending pass over the 48 annex PCB
  state bytes plus the op-1 reference scan. Checks: byte-for-byte
  `equivalent`, `slot0` (slot 0 is bit 0), `top_byte` (slot 47 is bit 7
  of byte 5), `count` (popcount == live slots), replay. The schedule
  model (`PcbOp::Spawn/SpawnNext/Zombie/Reap`) exercises slot reuse and
  zombie/stopped liveness. Mutations: `Shift` (reversed per-group bit
  order -> `kstat_mask:equivalent`) and `TopByte` (mask[5] dropped;
  kills only when slots 40-47 are live). Campaign kill is `Shift` on a
  pinned slot-0 + slot-47 case; the search shrinks to a single minimal
  spawn.
- **`doas` (P4.6):** `src/doas.rs` compiles the real `doas_core.h` and
  parses each rendered conf line, then compares per-line rc and fields,
  the first-match index, the resulting action/nopass, the total match
  count and two identical replays against the Rust transcription. The
  shipping contract is FIRST match wins (doas_core.h, `doas.c`,
  `doas_host_test.c`); the A2-1128 dispatch wording "last-match-wins" is
  exercised as the mutation (reverse `doas_first` loop in a temp header),
  which kills on any two matching rules (`doas:first_match`) and shrinks
  to exactly those two rules.

## 14. A2-1130: `zx02` and `pkg` slices (15th and 16th)

- **`zx02` (P3.3/P4.6):** `src/zx02.rs` compiles the real
  `unzx02_core.h` and drives `uz_decode`; cases are token plans
  (`Lit`/`Rep`/`New` + `Eos`/`Truncate`/`Flip`) emitted by a port of the
  lab encoder (`internal/zx02`) with the interlaced Elias-gamma encoding
  and the lit/rep/new state transitions. Checks: `roundtrip` (clean EOS
  plans reproduce the intended payload), `model` (driver == exact
  transcription on every stream, including truncated/corrupt ones), and
  2x replay. Named mutations: `Offset` (`+ 1` -> `+ 0` back-reference)
  and `DropLastLiteral` (`while (cnt--)` -> `while (--cnt)`).
- **`pkg` (P4.7):** `src/pkg.rs` compiles the real `pkg.c` (host path,
  `main` renamed) and drives `read_index_path` per cache file,
  `load_cached_all` for the merge, then `cmd_upgrade` with temp
  origins/db/bindir. Checks: `parse` (per line, exact error messages),
  `merge` (files + order + origins), `rc`, `db` (tracking upserts),
  `bin` (fail-closed leaves the prior binary; successes land lowercase
  with no `pkg.tmp`), and 2x replay. Named mutations: `NoVerify`
  (`strcmp(hex, e->sha)` branch disabled) and `NoTrack`
  (`track_upsert` skipped).

## 15. A2-1135: DUT pin + non-vacuous guest-PC coverage (peer-review #4)

- **Exact DUT pin.** The `copy`/`bank1`/`b1c`/`kstat` artifact resolvers now
  prefer the MAME-qualified unified tree `a2-1114` @ `6f540b342bae`
  (A2-1125) after the per-file env overrides (`$A2_DUT_BUILD_DIR`
  relocates it), before the historical `a2-1065`/`a2-1085`/`a2-1090`/
  `a2-1103` fallbacks. The campaign manifest carries `dut_sha` (read-only
  `git rev-parse`), `dut_pin`, the artifact SHA-256 map, simulator and cc65
  pins, and explicit `replay_commands`.
- **Guest-PC capture.** `src/guest.rs` hooks `driver::run_child` so every
  guest child run under a capture gets `a2emu65 --profile`; the union of
  executed bank-qualified PCs and `<region>:<$page>` × IRQ-delivery classes
  is reported as `guest_pcs_distinct` / `guest_classes_distinct` (plus
  `guest_runs`, `guest_irq_runs`, per-slice rows). The campaign runs the
  pass over `copy`/`bank1`/`b1c`/`kstat` at `min(--cases, 24)` per slice.
- **Equal-budget generator comparison.** `guestcov --slice bank1` compares
  the uniform generator against `b1_edge_gen`, which targets the fixture's
  protected island-call window (dense lattice over the last 900 cycles)
  instead of a uniform `0..880` sweep. At 24 cases each the edge generator
  delivered 19 IRQs / 13 IRQ-window classes vs 6 / 5, 36 vs 28 semantic
  classes, and 336 vs 334 distinct bank-qualified guest PCs; `copy`
  (uniform 1..4000 vs length-scaled windows) shows 166 vs 148 PCs at 12
  cases (its IRQ axis is a masked negative test, so no IRQ class moves). The campaign
  manifest embeds the `bank1` comparison and `tests/guestcov_slice.rs`
  asserts the strict IRQ-window gain.
- **ci v3 template (superseded by §17).** The A2-1135 template
  (`tests/ephyra/ci-v3.yml` + `.ci.yml` symlink) used
  `apple2-lab:dev` and passed `--manifest-path tests/ephyra/Cargo.toml`
  explicitly; A2-1140 reconciled it into the repo-root `.ci.yml`
  and removed the now-duplicated template.

## 16. A2-1137: gate-4 deepening (#6 comp, #10 sched, #9 vfs, #7 perf)

- **#6 `comp`**: typed-C AST generator (signed/unsigned 8/16-bit
  variables, branches, bounded loops, array, struct, pointer) with a
  Rust interpreter, host gcc and LLVM-MOS (`mos-sim`) as three oracles;
  the `-DA2COMP_MUTATE` build truncates 16-bit adds through `uint8_t`
  (ABI leak) and must diverge and shrink. Each case is a real compile,
  so the campaign budget is capped at 4 cases/seed.
- **#10 `sched`**: pure-Rust spawn/wait/pipe state machine with an
  independent oracle for exit codes, pipe FIFO/capacity, EAGAIN on
  full/empty non-blocking ends, EOF after the last writer closes, and
  EBADF/ECHILD/EMFILE; three model bugs form the mutation control.
- **#9 `vfs`**: buffered-dirty-block crash mode (`sync: buffered` +
  `barrier`; only the barrier prefix survives an abrupt exit) and
  Bank-58 `/tmp`+`/var/run` tmpfs isolation (0 image writes, volatile
  reboot, unchanged root-cache generation), each with a mutation.
- **#7 `perf`**: the negative control is a real guest slowdown (96
  delay-loop iterations per chunk, guardrail unchanged), and
  `search_comparison` shows a cycle-feedback hill climb finding a
  strictly higher-cycle worst case than uniform sampling at an equal
  evaluation budget.

## 17. A2-1140: ci v3 wiring and the closed-loop ticket proof

- **Pipeline.** The repo-root `.ci.yml` (ci v3.21 on
  `ci.invalid`) reconciles the A2-1135 template: Tier 1 on push/PR (direct
  build, `check-banked-kernel-abi.py` / `check-lc-map.py` /
  `check-tool-stack.py`, `check-ci-pipeline.py`, `cargo test --offline`
  with `CARGO_HOME` as the Cargo cache, and the explicit
  `tests/ephyra/campaign-manifest.json` smoke with
  `check-campaign-manifest.py`); Tier 3 on the nightly cron
  (`campaign --cases 300 --failure-ticket-dir /tmp/wozix-ci-failures`); and a
  `when: status: [failure]` step that promotes the rich campaign tickets
  or synthesizes an A2-1111-schema v1 ticket atomically into
  `coordination/ci-failures/`. `clone.disable: true` keeps the agent on
  the host checkout; every step runs in `apple2-lab:dev`.
- **Closed loop.** `tests/ephyra/scripts/verify-ci-ticket-loop.py` (HOST,
  0 Docker) runs a green campaign (0 tickets), a `--force-failure b1c`
  negative control that shrinks a counterexample and renames a valid
  ticket into a temp watch dir, and the bounded
  `ci-failure-watcher.py` (the A2-1111 watcher core plus `--exit-after`)
  live on that dir: it detects the `IN_MOVED_TO`, validates the schema v1
  fields (SHA == HEAD, failing step, shrunk case, log tail), logs the
  dry-run wake, archives under `processed/` and exits 0 with no polling
  fallback, no quarantine and no temp residue. The real
  `coordination/ci-failures/` stays untouched. The emitter itself is
  exercised for both the synthetic and the promote paths.

## 18. A2-1143: gate-4a deepening (#6 comp, #10 sched)

- **#6 `comp`**: the typed-C AST grew mul/and/or/xor, left and
  logical-right shifts, negate, unsigned compare, variable array
  indexing (read and store) and nested if/loop bodies. All clean macros
  cast operands through `uint16_t` (32-bit for `A2SHL`) before the result
  cast, so the previously UB-risky signed 16-bit adds/subtracts and
  over-wide shifts are defined on both host gcc and LLVM-MOS; the Rust
  interpreter mirrors the macros node for node. The generator forces one
  16-bit variable so the wide site is always present, the shrinker
  rewrites expressions and branch/loop bodies, and the
  `-DA2COMP_MUTATE` build truncates every wide op through `uint8_t`
  (`comp:abi_mutation`, still killed on the first stored case). New
  pinned tests cover the promotion/bitwise/index case and a wide
  mul/shift mutation, both with 2x replay.
- **#10 `sched`**: the model gained `wait_any` (reaps the lowest unwaited
  slot, exact exit codes), `dup` (lowest free fd, shared pipe end),
  per-pipe read/write reference counts, `EPIPE` after the last reader
  closes, and a `truncate`-style check that wait values are part of the
  contract. Six model bugs form the mutation control and each names a
  signature: full-pipe overwrite (`sched:eagain`), EOF as EAGAIN
  (`sched:eof`), `wait` code+1 (`sched:exit_code`), buffered write with
  no readers (`sched:epipe`), blocking empty non-blocking read
  (`sched:eagain`), and a `dup` that forgets its refcount. The campaign
  kill probe pins a case with spawn/wait/wait-any/dup/refcount/EPIPE ops
  (killed on attempt 1).
- **Latent zx02 fix (found by this task's regression)**: at seeds
  `0xA21110/0xA21111` the zx02 generator could draw `Truncate(k)` with
  `k == stream_len`, which `apply_end` rejects (`truncate beyond
  stream`), and `in_support` did not bound the corrupt ends. The
  generator now draws `1..=stream_len-1` only when the stream has at
  least two bytes, and `in_support` accepts `Truncate`/`Flip` only inside
  the encoded stream. 6 `zx02_slice` tests pass and the 100-case campaign
  is all-green at those seeds.

## 19. A2-1145: gate-4b deepening (#9 vfs, #7 perf)

- **#9 `vfs`**: `VfsCase` gained `mixed: true` — Minix `/` and Bank-58
  `/tmp`+`/var/run` ops in one generated sequence, routed by path prefix.
  The mixed runner sends only the Minix ops to the real image harness
  (crash cut + buffered barrier durability as before) and applies the
  tmpfs ops to a volatile Rust namespace; a crash persists exactly the
  durable Minix prefix and reboots the tmpfs namespace empty, with exact
  per-op return values across both namespaces. `/tmp` and `/var/run` are
  modelled as pre-existing mount points (previously every tmpfs create
  failed ENOENT, which made the leak mutation vacuous). The tmpfs model
  now honours an explicit crash `cut`, and the mutation leaks the
  pre-crash nodes past the reboot and counts them as image writes
  (`vfs:tmpfs_isolation`). `in_support` requires both namespaces for
  mixed cases, keeps rename targets in their source namespace, and makes
  `tmpfs`/`mixed` exclusive. New pinned tests: mixed crash+reboot with
  exact op rcs, pure-tmpfs crash reset, unsynced rename/unlink/truncate
  around a barrier, and the mixed support audit.
- **#7 `perf`**: the slowdown control is now a realistic 65C02 copy loop
  (`lda $0600,x`/`sta $0700,x`/`inx`/`cpx`/`bne`, `PERF_SLOW_COPY`
  bytes per 255-byte chunk) injected through the same `$0500` call site;
  the A2-1137 delay loop stays available as a second control. Both raise
  real guest cycles, stay deterministic and keep the copy oracle green.
  `search_comparison` now also reports the (cycles, length) Pareto
  frontier each search discovers; the equal-budget guided climb must
  dominate every uniform frontier point and reach ROM/600. A new test
  pins the `PerfCase::in_support` preconditions (COPYIN only, no IRQ,
  length <= 600, bank <= 7).
- **Verified**: `cargo test` 132/132 (24 suites); 2x campaign
  `--cases 100` at seeds `0xA21110/0xA21111` identical (3,408 cases, 0
  failures, 0 tickets; vfs kill `vfs:zmap_inconsistent`, perf kill
  `perf:cycle_bound`); `check-campaign-manifest.py` PASS.

## Issue #4 Closeout Evidence Manifest

Final closeout evidence for the four `OWNER.md` Issue `#4` gates on
`feat/a2-1088-rock-ephyra`. All numbers are HOST-only (0 MAME, 0 Docker,
0 production guest/ASM/build bytes) and reproducible from the listed
commands.

| Gate | Status | Evidence | Commits |
|---|---|---|---|
| 1 — immutable DUT pin | **PASS** | `b1c`/`kstat` resolve to the MAME-qualified `a2-1114` DUT `6f540b342bae`; every manifest carries `dut_pin`/`dut_sha` + 46 artifact SHA-256s and the `a2emu65` `da755252…` / `ca65 cd5e2412…` tool pins. `campaign` reports `dut_sha == dut_pin == 6f540b342bae…`. | `dbe5d60` (A2-1135) |
| 2 — bank-qualified PC/edge coverage + equal-budget generator proof | **PASS** | `src/guest.rs` captures real `a2emu65 --profile` PCs at the `driver::run_child` choke point: **147 runs / 1,437 distinct bank-qualified PCs / 89 classes / 22 IRQ deliveries** (identical at `--cases 100` and `--cases 300`). Equal-budget comparison: `bank1` uniform 334→336 PCs and 6→19 IRQs (edge generator), `copy` 148→166 PCs; `guestcov --slice bank1 --cases 24` reproduces standalone. | `dbe5d60` (A2-1135) |
| 3 — ci v3 CI + closed loop | **PASS** | Repo-root `.ci.yml` (v3.21 on `ci.invalid`, `apple2-lab:dev`): Tier 1 push/PR (build + ABI/flat-reserve/stack gates + `check-ci-pipeline.py` + `cargo test` with `CARGO_HOME` cache + explicit `tests/ephyra/campaign-manifest.json` smoke), Tier 3 cron `campaign --cases 300`, and a `when: status: [failure]` step emitting the A2-1111-schema ticket atomically. `tests/ephyra/scripts/verify-ci-ticket-loop.py`: green 0 tickets, `--force-failure b1c` shrunk ticket, live inotify `IN_MOVED_TO` in dry-run mode, clean exit, `coordination/ci-failures/` untouched. | `8175ab2` (A2-1140) |
| 4 — deepened `#6`/`#7`/`#9`/`#10` + Tier-3 soak | **PASS** | `#6` typed-C AST (mul/bitwise/shifts/compare/index, nested control flow, UB-free unsigned-intermediate macros, `comp:abi_mutation`); `#10` spawn/wait/wait-any/pipe/dup refcounts + `EAGAIN`/EOF/`EPIPE` (`sched:exit_code/eof/epipe`); `#9` mixed Minix + Bank-58 `/tmp`/`/var/run` crash/recovery with exact op rcs and a `tmpfs_isolation` leak mutation; `#7` real per-chunk 65C02 copy-loop slowdown (clean 8303 vs mutated 10646 cycles, bound 8984) + (cycles, length) Pareto search (guided 11391 > uniform 10760, frontier dominance). Tier-3 soak below. | `cfcf8d2` (A2-1137), `fb0f376` (A2-1143), `37346e6` (A2-1145) |

**Tier-3 soak (A2-1149, HEAD `37346e6`)** — `a2-ephyra campaign --cases 300
--seeds 0xA21110,0xA21111` under `ulimit -v 4194304`, temp
`--failure-ticket-dir`:

- **10,208 cases / 0 failures / 134 discarded / 0 tickets in 102.45 s**
  (18 slices; `comp` capped at 8 compile-heavy cases; per-slice counts
  600, `ssc` 39 discarded, `zx02` 60, `doas` 26, `vfs` 9).
- Guest coverage: **147 runs / 1,437 distinct PCs / 89 classes / 22 IRQ
deliveries**; `bank1` equal-budget comparison still 336 vs 334 PCs and
  19 vs 6 IRQs.
- Mutation kills: **18/18 slices killed on attempt 1** (e.g.
  `copyin:err_cell`, `b1:bank2_restore`, `b1c:pstat_model`,
  `kstat:mask_parity`, `vfs:zmap_inconsistent`, `perf:cycle_bound`,
  `sched:exit_code`, `comp:abi_mutation`, `zx02:roundtrip`).
- `check-campaign-manifest.py` **PASS** (18 slices, 10,208 cases, 0
  failures, 147 guest runs, `dut_pin 6f540b342bae`).
- `cargo test --offline -- --test-threads=2`: **24 suites / 132 passed /
  0 failed** (4m22s); `verify-ci-ticket-loop.py`: **PASS** (0 leftover
  files).

Commands: `cargo test --offline -- --test-threads=2`;
`./tests/ephyra/target/debug/a2-ephyra campaign --cases 300 --seeds 0xA21110,0xA21111`;
`python3 -I -B tests/ephyra/scripts/check-campaign-manifest.py <manifest>`;
`python3 -I -B tests/ephyra/scripts/verify-ci-ticket-loop.py`.
