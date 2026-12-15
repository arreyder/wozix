# tests/ephyra — ROCK-P1a adapter (opt-in, HOST-only)

Isolated Ephyra workspace driving the deterministic `a2emu65` simulator over
COPYIN/COPYOUT + LSEG2/LC-bank cases. This directory is **not** referenced by
any default HOST gate, produces 0 guest bytes, and may be deleted without
affecting the lab. Design: `docs/architecture/rock-ephyra-plan.md` §3–§4
(A2-1088, base `eb0db9fb8f50ef709364b52ad1580edca379c04b`).

## Requirements

- Rust ≥ 1.88 (`rust-version` in `Cargo.toml`). On this host:
  `export PATH="$HOME/.cargo/bin:$PATH"` gives rustc/cargo 1.100.0.
- Ephyra pinned by `rev` to `d39a4cfd46596fa921cd5526084b44ca78187368`
  (`datadog-labs/ephyra`, MIT). `Cargo.lock` is committed.
- `a2emu65` on `PATH` (or `$A2EMU65`).
- Prebuilt direct-image artifacts, resolved in order: `$A2_KERNEL_IMAGE` /
  `$A2_KERNEL_LISTING` / `$A2_COPYIN_LC` / `$A2_KBIND_INC` / `$A2_LSEG2_IMAGE`
  env vars, then `<worktree>/build/direct/…`, then the sibling
  `a2-1065/build/direct/…` tree. The driver never builds anything itself.

## Run

```bash
export PATH="$HOME/.cargo/bin:$PATH"
CARGO_BUILD_JOBS=6 cargo test            # properties + mutation control + LSEG2 windows
CARGO_BUILD_JOBS=6 cargo run -- run --seed 0xA21088 --tests 60 --direction copyin
CARGO_BUILD_JOBS=6 cargo run -- run --seed 1 --tests 40 --direction copyin --mutate   # negative control search
CARGO_BUILD_JOBS=6 cargo run -- case <case.json> [--mutate]   # one concrete case as JSON
CARGO_BUILD_JOBS=6 cargo run -- replay <record.json>         # two-replay rule, exits nonzero on divergence
```

Knobs: `A2E_TIMEOUT_MS` (per-case driver timeout, default 2000), `A2_ROOT`
(worktree root override). Search knobs are Ephyra's (`EPHYRA_TESTS`,
`EPHYRA_SEED`, `EPHYRA_REPLAY=seed:iteration`, `EPHYRA_REPORT_JSON=path`).

## Contract

- One property evaluation = one `a2emu65` child process. Oracles (guard
  bytes, bytes arrived, `K_CPY_ERR`, softswitches back to Main, LC state,
  cells, IRQ marker) are ports of `scripts/test-copyin.py` /
  `scripts/test-copyout.py`. SP is captured in the JSON record but not
  gated: the Python oracles assert no SP equality and `a2emu65` changes
  SP across even a balanced JSR/RTS probe (see `driver.rs` note).
  Child stdout/stderr retention is capped at 1 MiB per pipe.
- Every check has its own `ephyra::signature` (`copyin:err_cell`, …) so
  shrinking stays within one failure kind.
- Failures must reproduce on two fresh-process concrete replays (identical
  verdict, signature, and cycle count) before they count as evidence.
- The mutation control (`--mutate`, `mutation_negative_control` test)
  patches one byte of a temp-dir copy of `copyin.lc`
  (`stz $FC` → `stz $FB`) so the preset `$AA` error cell survives; it must
  fail `copyin:err_cell`, shrink to ≤8 bytes, and pass unmutated at the
  same case. It never modifies the built artifact.
