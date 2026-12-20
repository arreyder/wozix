# tests/ephyra — ROCK adapter (opt-in, HOST-only; complete P1+P2)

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
  The `b1c`/`kstat` slices additionally prefer the MAME-qualified DUT
  `a2-1114/build/direct/…` (`6f540b342bae`, A2-1125).
- Bank-1 slice (A2-1092): `$A2_BANK1_KERNEL` / `$A2_BANK1_LISTING` /
  `$A2_BANK1_LSEG` / `$A2_BANK1_LSEG2` / `$A2_BANK1_KSEG` / `$A2_BANK1_BIN` /
  `$A2_BANK1_COPYIN_PAGE`, or `$A2_BANK1_BUILD_DIR` pointing at a
  `build/direct` tree; fallback is this worktree, then sibling
  `a2-1085/build/direct` (read-only), then `a2-1065`. The harness fixture
  is assembled with cc65 from `$A2_CC65_BIN` or a sibling
  `toolchains/.install/cc65/bin` (same as `check-direct-bank1.py`).

## Run

```bash
export PATH="$HOME/.cargo/bin:$PATH"
CARGO_BUILD_JOBS=6 cargo test            # properties + mutation control + LSEG2 windows
CARGO_BUILD_JOBS=6 cargo run -- run --seed 0xA21088 --tests 60 --direction copyin
CARGO_BUILD_JOBS=6 cargo run -- run --seed 1 --tests 40 --direction copyin --mutate   # negative control search
CARGO_BUILD_JOBS=6 cargo run -- case <case.json> [--mutate]   # one concrete case as JSON
CARGO_BUILD_JOBS=6 cargo run -- replay <record.json>         # two-replay rule, exits nonzero on divergence
CARGO_BUILD_JOBS=6 cargo run -- b1case <b1case.json> [--mutate]  # Bank-1 B1_CALL case (A2-1092)
CARGO_BUILD_JOBS=6 cargo run -- b1replay <b1case.json> [--mutate] # two identical Bank-1 runs or exit 1
CARGO_BUILD_JOBS=6 cargo run -- diffcase <diffcase.json> [--mutate]  # {"data":[...]} differential CRC case (A2-1093)
CARGO_BUILD_JOBS=6 cargo run -- diffreplay <diffcase.json> [--mutate] # two identical differential runs or exit 1
CARGO_BUILD_JOBS=6 cargo run -- proccase <proccase.json> [--mutate]  # #10 FD sequence case (A2-1094)
CARGO_BUILD_JOBS=6 cargo run -- propreplay <proccase.json> [--mutate] # two identical FD sequence runs or exit 1
CARGO_BUILD_JOBS=6 cargo run -- vfscase <vfscase.json> [--mutate]  # #9 Minix VFS case (A2-1095)
CARGO_BUILD_JOBS=6 cargo run -- vfsreplay <vfscase.json> [--mutate] # two identical VFS runs or exit 1
CARGO_BUILD_JOBS=6 cargo run -- netcase <netcase.json> [--mutate]  # #8 SLIP case (A2-1096)
CARGO_BUILD_JOBS=6 cargo run -- netreplay <netcase.json> [--mutate] # two identical SLIP runs or exit 1
CARGO_BUILD_JOBS=6 cargo run -- percase <perfcase.json> [--mutate]  # #7 cycle guardrail case (A2-1098)
CARGO_BUILD_JOBS=6 cargo run -- perfreplay <perfcase.json> [--mutate] # two identical cycle runs or exit 1
CARGO_BUILD_JOBS=6 cargo run -- tinycase <tinycase.json> [--mutate]  # #6 tinyfmt {"v":i32,"h":u16} (A2-1100)
CARGO_BUILD_JOBS=6 cargo run -- tinyreplay <tinycase.json> [--mutate] # two identical tinyfmt runs or exit 1
CARGO_BUILD_JOBS=6 cargo run -- campaign [--cases 150] [--smoke] [--seeds 0xA21100,0xA21101] [--out PATH]
    [--failure-ticket PATH | --failure-ticket-dir DIR] [--force-failure SLICE]  # 196 slices; nfscp_xdr|msh_redir (A2-1163), prodoscp_fatcp (A2-1169), nfscp (A2-1178), chime_ay (A2-1183), a2minix_populate (A2-1202), bc_zpage (A2-1208), a2minix_diff (A2-1212), waitcore_childcount (A2-1216), httpd_guestbook (A2-1220), dirty_mount_fsck (A2-1226), fd_bitmap (A2-1232), dirty_cycle (A2-1236), a2boot_select (A2-1241), svc_inetd_auto (A2-1259), getty_service_irq (A2-1261), cb_pool_geom (A2-1265), a2xterm_cr_font (A2-1267), lsslot_via_probe (A2-1268), ping_telnet_guard (A2-1269), ed_dirty_write (A2-1270), getty_ssc_irq (A2-1271), tmpfs_dispatch_ops (A2-1273), telnet_iac_codec (A2-1275), inetd_conf_parse (A2-1276), rc_conf_parse (A2-1278), httpd_core_parse (A2-1280), telnet_iac_proto (A2-1283), pwdb_pwhash (A2-1285), spflash_core (A2-1300), inetd_telnet_text (A2-1302), bye_unit_handoff (A2-1306), idle_t1_rearm (A2-1309), a2bench_boot (A2-1305), bye_root_handoff (A2-1313), ssc_hold_tx_dirty (A2-1316), a2benchctl_wire (A2-1310), a2boot_auto_select (A2-1325), ksock_udp_reply (A2-1323), ksock_udp_mailbox (A2-1327), a2boot_c010_uname (A2-1331), msh_line_edit (A2-1332), userdb_core (A2-1339), spflash_direct_root (A2-1344), a2bench_by_handoff (A2-1345), a2boot_c010_release (A2-1347), bye_unit_chainboot (A2-1352), spflash_kernel_root (A2-1359), cogsbench_math_framing (A2-1364), cogsctl_framing (A2-1363), cogs_timesync_rtc (A2-1367), a2hud_progress (A2-1369), cogs_drv_fifo (A2-1371), lsslot_hw_ids (A2-1375), maux_resolve_route (A2-1380), cogs_async_fetch (A2-1394), cogs_offload_callers (A2-1401), pty_a2xterm_poll (A2-1405), cogs_hash_pkg_manifest (A2-1408), ls_shellsort_readdir (A2-1420), cogs_resolve_fallthrough (A2-1430), cogs_phasec_stepb_contract (A2-1439), bench_cmd_audit_contract (A2-1445), vfs_mount_fallback (A2-1459), verbose_boot_rc_conf (A2-1462), a2xterm_mock_x11_spans (A2-1464), ansi_color_remote (A2-1472), top_coproc_panel (A2-1475), wozix_ssh_bridge (A2-1476), crtblank_screensaver (A2-1479), lsslot_cleanroom_sigs (A2-1483), crtblank_color_gate (A2-1487), a2xterm_sgr_lc_overlay (A2-1491), dead_code_trampolines (A2-1493), rc3_p0_fixes (A2-1496), crt_auto_blank_contract (A2-1500), cogs_xport_lifetime_contract (A2-1504), oft_tag_ksock_pty_contract (A2-1511), cogs_xport_lifetime_harness_contract (A2-1517), crt_auto_blank_wake_contract (A2-1520), pty_sync_ptmp_contract (A2-1525), ptmp_clobber_guard_contract (A2-1527), oft_tags_and_poll_gate_contract (A2-1532), inetd_disconnect_relisten_contract (A2-1535), a2prof_folded_and_buildvcs_contract (A2-1536), pty_open_exclusivity_contract (A2-1538), inetd_multisession_and_pty_audit_contract (A2-1540), bulkio_page_bound_and_bench_contract (A2-1542), msh_fork_lc_reload_and_stage_runner_contract (A2-1545), pty_open_exclusivity_and_inetd_reaccept_contract (A2-1548), dirty_mem_process_contract (A2-2202)
CARGO_BUILD_JOBS=6 cargo run -- guestcov [--slice copy|bank1] [--cases 24] [--out PATH]  # A2-1135 generator comparison
tests/ephyra/scripts/run-campaign.sh [--cases 150] [--out PATH]  # same, under the 4 GiB cap
```

Fast preflight (A2-1436 / HF-05 + CB-03): host tools, `A2_*_TREE`
overrides, sibling/probe-path reachability, DUT build dir, ccache
writability and the `/tmp` lifecycle in under a second, before any
cargo target:

```bash
tests/ephyra/scripts/rock-doctor.py                 # exit 1 on any FAIL
tests/ephyra/scripts/rock-doctor.py --prune-tmp --dry-run
tests/ephyra/scripts/rock-doctor.py --prune-tmp --max-age-min 20
tests/ephyra/scripts/rock-doctor.py --self-test     # isolated temp dirs only
```

`run-campaign.sh` exports `CARGO_HOME=/tmp/wozix-cargo-home` when that
directory exists; a pre-build done under a different `CARGO_HOME` is
invalidated and `cargo run` then re-links under the 4 GiB cap, where
`rustc-LLVM` dies with `out of memory`. Build once with the same
`CARGO_HOME` first: `CARGO_HOME=/tmp/wozix-cargo-home cargo build --offline
--bin a2-ephyra` (uncapped), then run the wrapper.

Run `cargo test` under a hard memory cap, e.g. `ulimit -v 4194304`
(4 GiB), so any runaway allocation aborts in-process.

Build/run and mutation conventions from the A2-1323 slice (55+ slices):
build the test binary once **uncapped** (`cargo test --offline --no-run`);
`rustc`-LLVM can OOM linking the 55+ slice library under the 4 GiB cap, while
the run phase is fine. Then run capped (`ulimit -v 4194304 && cargo test
--offline -- --test-threads=2`). Mutation signatures use a per-input prefix
convention (`sht:*` for `ssc_hold_tx_dirty`, `tio:*` for
`inetd_telnet_text`, `kur:*` for `ksock_udp_reply`, …) so each slice reports
its own distinct kill signatures. For host-C slices, stitch mutants into a
temp copy of `harness.c`; every mutant must stay `-Werror`-clean (`(void)`
casts in mutant text only, never in the production copy).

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
- P4.10c island slice (`tests/b1c_slice.rs`, A2-1109, port of the A2-1090
  `check-direct-bank1.py` fixture against the read-only sibling `a2-1090`
  build): the A2-1085 entries plus `POOL_INIT`, the `procsig.s` primitives
  and `SIGPEND`/`SIGNAL`/`PSTAT` through the expanded `$D000-$D524` island;
  parm axes `pstat_slot`/`signo`/`action`; in-island IRQ sweep; mutation
  control retargets the `B1_PSTAT` vector at `B1_FDSTAT` in a temp island
  copy and must fail `b1c:pstat_model` (shrink + 2x replay).
- `KSEG_CALL`/`KSTAT_MASK` slice (`tests/kstat_slice.rs`, A2-1109, port of
  the A2-1103 `check-direct-kstat-mask.py` fixture against the read-only
  sibling `a2-1103` build): op-1 records vs the case table, op-2 mask
  parity/popcount in the kernel shift order, the op-3 `ERR_INVAL` tail,
  and an IRQ sweep whose LC-common handler must never observe RAMRD aux;
  mutation control flips the KSEG active-path `ror` to `lsr` in a temp
  KSEG copy and must fail `kstat:mask_parity` (shrink + 2x replay).
- Bank-1 slice (`tests/bank1_slice.rs`, port of `check-direct-bank1.py`):
  `b1_fdstat`/`b1_dup2`/`b1_dup2_set` through `B1_CALL` from both entry
  banks (result, err, bank restore), plus an IRQ-window call whose
  in-island interrupt must end exactly as the uninterrupted baseline.
  Its mutation control patches `lda $C083` → `lda $C08B` at
  `B1_CALL+$36` in a temp kernel copy; it must fail `b1:bank2_restore`,
  reproduce twice byte-identically (verdict/signature/cycles/RES),
  shrink to oft_type 3 / newfd 8, and pass unmutated at the same case.
- Differential CRC slice (`tests/diff_slice.rs`, ROCK-P2a `#6`): Rust host
  references (CCITT-FALSE bitwise, reflected FCS) vs production
  `slip_crc16`/`ppp_fcs16` built three ways from the repo's real sources
  (LLVM-MOS C fold and `checksum65.s` asm under mos-sim; cc65 C form
  under sim65, `-Cl` for its local limit). Cases arrive on guest stdin
  via `getchar()` (mos-sim `fread` fills the buffer — do not use it).
  Mutation control flips the fold shift (`<< 5` → `<< 4`) in a temp copy
  of `slip_crc.c`; it must fail `diff:slip_crc16_llvm_c` only, shrink to
  ≤2 bytes, replay byte-identically (all CRCs), and pass unmutated.
- FD/proc slice (`tests/proc_slice.rs`, ROCK-P2b `#10`): generated
  `PRC_FDSTAT`/`PRC_DUP2` op sequences (either B1_CALL entry bank)
  against the Bank-1 island in the built a2-1085 kernel, checked
  against a Rust model of the interleaved Aux-Bank-0 FD columns
  (`$B400 + (fd>=4)*$100 + (fd&3)*$40`, pid 0) and per-op
  RESULT/ERR/bank-restore captures. Parm stores go through page-1
  RAMWRT helpers (stores are RAMWRT-governed, reads RAMRD). `PRC_DUP2_SET`
  is not generated: its column placement goes through $D7-sign page
  selection that does not match a clean model (probed); the fd0
  device-byte case stays covered by the bank1 fixture. Mutation
  control clobbers `B1_CALL`'s bank-2 restore in a temp kernel copy;
  it must fail `proc:bank_restore` only, shrink to one bank2 op,
  replay byte-identically, and pass unmutated.
- VFS slice (`tests/vfs_slice.rs`, ROCK-P2c `#9`): generated
  create/mkdir/write/truncate/unlink/rmdir/rename sequences against
  the production `minix_rw` core (host-gcc build) over a temp
  `mkfs.minix -2` image, with a sync-per-op crash cut (abrupt exit,
  prefix-state check, fresh-mount continue). Invariants come from an
  independent Rust image parser (imap/zmap vs reachable set, double
  zones, nlinks, exact tree/contents) plus `fsck.minix -f`.
  Mutation control flips one zmap bit in the temp final image; it
  must fail `vfs:zmap_inconsistent` only, shrink to <=1 op, replay
  byte-identically, and pass unmutated. `A2E_DEBUG=1` dumps checker
  walk state.
- Net slice (`tests/net_slice.rs`, ROCK-P2d `#8`): generated SLIP wire
  segments (good/corrupt/truncated/raw/oversize frames) against
  production `slip_crc.c` (host-gcc build), checked against a Rust
  port of the encoder and the `slip_rx_byte` receiver (exact event
  stream + frames/crc_errors/oversize/resyncs counters). Mutation
  control stops escaping the $16 credit byte in a temp copy; it must
  fail `net:encode_mismatch` only (rx uses the clean build), shrink
  to one $16-bearing frame, replay byte-identically, and pass
  unmutated.
- CI failure tickets (`src/ticket.rs`, `tests/ticket_slice.rs`, A2-1110):
  `--failure-ticket PATH` / `--failure-ticket-dir DIR` atomically writes
  one `a2-ci-failure-v1` JSON ticket per failing slice (`utc`, `repo_sha`,
  `failing_slice`, `seed`, `shrunk_case`, `replay_identical`, `log_tail`)
  via temp-file + rename, and **0 files** on a green campaign.
  `--force-failure SLICE` is the deliberate negative-control mode: the
  slice is re-run under its mutation control, marked failed and given the
  captured shrunk counterexample, so `coordination/ci-failures/` `inotify`
  consumers can be exercised on demand (0 extra runs on green). Tickets
  also carry the A2-1111 watcher-required fields (`schema_version` 1,
  `sha`, `branch`, `pipeline_id`, `failing_step`, `timestamp_utc`,
  `counterexample_summary`, `log_tail`) and are validated end-to-end by
  `tests/ticket_slice.rs` through the real
  `a2-1111/scripts/ci-failure-watcher.py --once` (processed, never
  quarantined).
- SSC flow-control slice (`src/ssc.rs`, `tests/ssc_slice.rs`, A2-1116;
  updated for A2-1127 / patch 0026, `#8`): a deterministic model of
  `ser.s`'s ring + RTS gating (`SER_HIWATER` 192, drop at 255, character
  time 1063 cycles, in-flight allowance) over generated read/write window
  schedules. 0026 holds the peer for the whole masked write
  (`SER_CMD_OFF` + `SER_HELD`) and opens read windows through `SER_FREE`;
  the pre-0026 behaviour (released during writes + sticky hold) is the
  mutation control (`ssc:no_drop`, shrink to one write window, 2x
  identical replay).
- RamWorks layout slice (`src/ramworks.rs`, `tests/ramworks_slice.rs`,
  A2-1121, P5.2): models the A2K v3 top-relative placement from the
  A2-1108 tree (`A2K_VFS_BANK = N-1`, `A2K_TMPFS_BANK = N-3` iff
  `N >= 8`, `A2K_PARK_BANK = N-2`, `A2K_MIN_BANKS = 4`, the `$52-$54`
  plane, patch 0024's free-list that skips 0/1/tmpfs/VFS and caps at
  `PBP_FLCAP` 46) over probed bank counts (4/7/8/16/64 and
  non-power-of-two). The pre-P5.2 hard-coded Bank-59/Bank-58 placement
  is the mutation control (`ramworks:in_range`, shrink to N=4, 2x
  identical replay).
- Runlevel slice (`src/runlevel.rs`, `tests/runlevel_slice.rs`,
  A2-1127, P5.1): compiles the **real** a2-1114 `apps/maux/rc_conf.h`
  with the host gcc and drives `rc_conf_parse` / `rc_parse_boot_runlevel`
  / `rc_enabled_at` over generated `DEFAULT_RUNLEVEL` (1/2/3),
  `ENABLE_<SVC>` override and `/boot/cmdline` (`single`, `runlevel=N`,
  malformed, later-wins) cases, checked against a Rust transcription of
  the service-manager rules. Mutation patches a temp `rc_conf.h`
  (`return level >= 2` -> `>= 3`, the dmesg preset) so level 2 diverges
  (`runlevel:enables`, shrink to the minimal case, 2x identical replay).
- kstat_mask slice (`src/kstat_mask.rs`, `tests/kstat_mask_slice.rs`,
  A2-1128, P4.11a): transcribes the `kstmask.s` op-2 pass (A2-1114 patch
  0025) and checks the 6-byte 48-bit active-PID mask against a full
  48-slot scan over generated spawn/zombie/reap/reuse schedules, with
  slot 0/47 and every byte boundary pinned. Mutations: an off-by-one
  rotation (`kstat_mask:equivalent`) and a dropped top byte (`TopByte`,
  slots 40-47); both kill, shrink to the minimal spawn, and replay 2x.
- doas slice (`src/doas.rs`, `tests/doas_slice.rs`, A2-1128, P4.6):
  compiles the real a2-1114 `apps/maux/doas_core.h` with the host gcc
  (`$A2_DOAS_CORE` override, sibling default) and drives `doas_parse` /
  `doas_match` / `doas_first` over generated `/etc/doas.conf` cases:
  per-line parse (comments/blanks skipped, malformed rejected), subject
  (user/group), target and cmd (full path or base name) matching,
  first-match precedence (the shipping contract), nmatch and a 2x
  identical replay. Mutation flips `doas_first` to last-match in a temp
  header (`doas:first_match`, shrinks to the two matching rules).
- zx02 slice (`src/zx02.rs`, `tests/zx02_slice.rs`, A2-1130,
  P3.3/P4.6): compiles the real a2-1114 `apps/maux/unzx02_core.h` with
  the host gcc and drives `uz_decode` over emitted token plans (1-byte
  payloads, 256-byte literal runs, same-offset repeats, >=256-byte
  matches, window-edge offsets, truncated and bit-flipped streams),
  against an exact decoder transcription. Mutations: off-by-one
  back-reference offset (`zx02:roundtrip`/`zx02:model`) and a dropped
  literal byte (`while (--cnt)`), shrinker + 2x replay.
- pkg slice (`src/pkg.rs`, `tests/pkg_slice.rs`, A2-1130, P4.7): compiles
  the real a2-1114 `apps/maux/pkg.c` with the host gcc (`#define main
  pkg_main`) and drives `read_index_path` / `load_cached_all` /
  `cmd_upgrade`: per-line index parsing with whole-file fail-closed,
  multi-repo `repoN.txt` merge order + origin sidecars, `installed.txt`
  current/upgrade selection, the size + SHA-256 fail-closed verify with
  atomic rename, lowercase targets and the tracking upsert. Mutations:
  `NoVerify` (checksum branch disabled -> corrupt payloads install,
  `pkg:rc`) and `NoTrack` (database update skipped, `pkg:db`); shrinker
  + 2x replay. A tiny SHA-256 helper (`src/sha256.rs`) predicts digests.
- Campaign runner (`src/campaign.rs`, `tests/campaign_slice.rs`,
  ROCK-P2f `#4`, A2-1100): `campaign` runs all 16 slices with bounded
  per-seed budgets (`--cases`, default 150 discovery tier; `--smoke`
  = 10/seed) over >=2 fixed seeds and writes one machine-readable
  `campaign-manifest.json` (default temp dir, never a tracked repo
  file) with baseline/ephyra pins, rustc version, artifact SHA-256s,
  per-slice run/pass/fail/discard counts, wall time, throughput,
  guest-cycle stats where applicable, coverage classes hit,
  mutation-kill probes, 2x replay status, and an explicit
  `HOST/model` evidence-tier label. Exit code is nonzero iff any
  slice recorded a failure.
- tinyfmt differential (`tests/diff_slice.rs`, `#6` expansion,
  A2-1100): Rust host reference vs production
  `sdk/maux/include/tinyfmt.h` (`tf_i32`/`tf_hex16`/`tf_hex8u`)
  built LLVM-MOS (mos-sim, `putchar`-backed `write` shim) and cc65
  (sim65). Mutation control changes `% 10UL` to `% 9UL` in a temp
  header copy; it must fail `tiny:tinyfmt_llvm_c` only, shrink to
  |v| <= 10, replay byte-identically, and pass unmutated.
- Perf slice (`tests/perf_slice.rs`, ROCK-P2e `#7`, completes ROCK-P2):
  adversarial COPYIN lengths/offsets/cards profiled for exact a2emu65
  cycles against a card-regime guardrail bound (RAM: 200 + 14/byte +
  128/chunk; ROM template loop: 200 + 20/byte), with a Pareto sweep
  (monotone in len >= 32, asymptotic ratio band). Mutation control
  tightens the per-byte budget by 8 in the fixture only; it must fail
  `perf:cycle_bound` only (guest cycles unchanged), shrink to
  len <= 64, replay byte-identically, and pass unmutated. A2-2179: the
  RAM/600 and ROM/600 anchors are tracked in `scripts/perf-contracts.json`
  with three distinct values (aspirational objective, qualified baseline,
  enforced ceiling from a bounded tolerance); `src/perf.rs` includes the
  shared JSON, caps the fitted guardrail with the anchor contract ceiling
  (which may never loosen it), and exposes a downward-only
  `ratchet_perf_contract` helper requiring an explicit qualified
  improvement. `scripts/os-dogfood-score.py` uses the
  same contract file for Pillar 4, bounds XFAIL to the qualified baseline,
  and treats SKIP on required checks as FAIL.

## Guest-PC coverage and the DUT pin (A2-1135)

ROCK peer-review `#4` gate 2: the campaign no longer reports only Rust host
coverage and pass counts. `src/guest.rs` captures **real bank-qualified 65C02
guest PCs** from the simulator: while a capture is active, every `a2emu65`
child gets `--profile <json>` and the executed-PC samples
(`main:$0300`, `lcb1:$D012`, `lchi:$E100`, `aux3:$5000`, …) are unioned.
Semantic classes are `<region>:<$page>` × IRQ-delivery state, plus delivered
IRQ-window classes for slices that actually deliver interrupts.

`campaign` now:

- resolves the `b1c`/`kstat` fixtures from the MAME-qualified `a2-1114`
  DUT (`6f540b342bae`, A2-1125) after the per-file env overrides
  (`$A2_DUT_BUILD_DIR` relocates it); `copy`/`bank1` keep their
  historical `a2-1065`/`a2-1090` blobs;
- runs a bounded guest pass (`min(cases_per_seed, 24)` cases per slice)
  and records `guest_pcs_distinct`, `guest_classes_distinct`,
  `guest_runs`, `guest_irq_runs` and per-slice rows in the manifest;
- records `dut_sha` (read-only `git rev-parse` of the DUT worktree),
  `dut_pin`, `pins` (a2emu65 + ca65 path/SHA-256/version) and
  `replay_commands`;
- records one equal-budget `guest_comparison`: `bank1` uniform `0..880`
  IRQ sweep vs the targeted lattice (`b1_edge_gen`) — the edge generator
  delivers strictly more IRQs and IRQ-window classes at the same case
  budget (24 cases: 19 deliveries / 13 window classes vs 6 / 5; classes
  36 vs 28; 336 vs 334 distinct PCs — `guestcov --slice bank1 --cases 24`
  reproduces it standalone). `copy` compares 12-case layouts: 166 vs 148
  distinct PCs (its IRQ axis is a masked negative test by design, so no
  IRQ class moves there).

`ssc` is a pure model transcribed from the same A2-1114 tree, so it has no
blob to pin; its A2-1127 0026 contract is already the qualified one.

### A2-1143 regression note (zx02)

The A2-1143 `campaign --cases 100` runs at seeds `0xA21110/0xA21111`
exposed a latent zx02 generator bug: `Truncate(k)` could be drawn as
`k == stream_len`, which `apply_end` rejects (`truncate beyond stream`),
and `in_support` did not bound the corrupt ends. The generator now draws
`1..=stream_len-1` (only when the stream has >= 2 bytes) and
`in_support` accepts `Truncate`/`Flip` only inside the encoded stream
(6 `zx02_slice` tests still pass; the slice went 176 passed / 0 failed at
those seeds).

## CI (ci v3, A2-1140)

The repo-root `.ci.yml` is the pipeline (ci v3 on
`ci.invalid`, `apple2-lab:dev`; `tests/ephyra` is a standalone workspace, so
every cargo invocation passes `--manifest-path tests/ephyra/Cargo.toml`):

- **Tier 1 (push/PR)**: direct-image build, ABI / `>=512 B` flat-reserve /
  tool-stack gates, `check-ci-pipeline.py`, the `cargo test --offline`
  ROCK smoke with the persistent `CARGO_HOME` as cache, and the explicit
  manifest smoke: `campaign --cases 2 --out
  tests/ephyra/campaign-manifest.json` checked by
  `scripts/check-campaign-manifest.py` (the file is gitignored — the
  campaign never writes a tracked file).
- **Tier 3 (cron)**: `a2-ephyra campaign --cases 300
  --failure-ticket-dir /tmp/wozix-ci-failures`; a failing slice leaves the
  rich `a2-ci-failure-v1` tickets there.
- **Failure step** (`when: status: [failure]`):
  `scripts/ci-failure-ticket.py` promotes those campaign tickets (shrunk
  counterexample included) or synthesizes a compact A2-1111-schema v1
  ticket, atomically, into `coordination/ci-failures/` for the zero-poll
  inotify watcher.

`scripts/verify-ci-ticket-loop.py` proves the HOST loop without the live
CI: a green campaign writes 0 tickets, `--force-failure b1c` shrinks a
counterexample and renames a ticket into a temp watch dir, the bounded
`scripts/ci-failure-watcher.py` (the A2-1111 core plus `--exit-after`)
detects the `IN_MOVED_TO` with 0% polling in dry-run mode, validates the
schema v1 fields and exits cleanly, and `coordination/ci-failures/` stays
untouched. Run it under `ulimit -v 4194304`.

## A2-1137 deepening (peer-review #4 gate 4)

- **`comp` (#6)**: typed-C AST slice (`src/comp.rs`, `compcase`/
  `compreplay`), deepened by A2-1143: generated i8/u8/i16/u16 statements
  with branches, nested bounded loops, a `u8 a[4]` array, a struct and a
  pointer; expressions cover add/sub/mul, bitwise and/or/xor, left and
  logical-right shifts, negate, unsigned compare and constant/variable
  indexing. Every op casts through `uint16_t` (32-bit for the left
  shift) before the result cast, so the clean macros are UB-free on both
  host gcc `-O1` and LLVM-MOS `mos-sim-clang -Os` under `mos-sim`, and
  the Rust interpreter mirrors them node for node. `-DA2COMP_MUTATE`
  truncates every wide op through `uint8_t` (`comp:abi_mutation`); the
  generator guarantees a 16-bit `v2` wide site, the shrinker now
  rewrites expressions and branch/loop bodies, and the slice caps its
  campaign budget at 4 cases/seed because each case is a real
  compile+run.
- **`sched` (#10)**: pure-Rust spawn/wait/wait-any/pipe/dup state machine
  (`src/sched.rs`, `schedcase`/`schedreplay`), deepened by A2-1143,
  checked by an independent oracle: exit codes (including wait-any
  reaping in slot order and exact wait values), pipe FIFO/capacity,
  `EAGAIN` on full/empty `O_NONBLOCK` ends, EOF after the last write
  reference closes, `EPIPE` after the last read reference closes, `dup`
  refcounts, and EBADF/ECHILD/EMFILE. Six deliberate model bugs are the
  mutation control: full-pipe overwrite (`sched:eagain`), EOF as EAGAIN
  (`sched:eof`), `wait` code+1 (`sched:exit_code`, only observable now
  that wait values are part of the contract), a buffered write with no
  readers (`sched:epipe`), a blocking empty non-blocking read
  (`sched:eagain`) and a `dup` that forgets its refcount.
- **`vfs` (#9)**: `VfsCase` gains `sync: per_op|buffered` + `barrier` +
  `tmpfs`, deepened by A2-1145 with `mixed: true` (Minix `/` and Bank-58
  `/tmp`+`/var/run` ops in one sequence, routed by path prefix). Buffered
  dirty blocks are flushed only at the barrier, so an abrupt crash keeps
  exactly the barrier prefix (the mutation drops the barrier and fails
  the crash-state check); the mixed runner persists only the durable
  Minix prefix and reboots the tmpfs namespace empty. `/tmp` and
  `/var/run` are modelled as pre-existing mount points, so tmpfs creates
  really build a tree. `tmpfs: true` cases model Bank-58 isolation: zero
  image writes, volatile across an explicit crash cut too, root-cache
  generation untouched (`vfs:tmpfs_isolation` when the mutation keeps
  the pre-crash nodes past the reboot or counts image writes). New pinned
  tests: mixed crash+reboot (exact op rcs), tmpfs crash reset, unsynced
  rename/unlink/truncate around a barrier, and the mixed `in_support`
  audit.
- **`perf` (#7)**: the mutation is a realistic guest slowdown — the stub
  calls a 65C02 copy loop (`lda/sta/inx/cpx/bne` per byte,
  `PERF_SLOW_COPY` bytes per 255-byte chunk, bound unchanged), with the
  A2-1137 delay loop kept as a second control; `search_comparison` runs a
  uniform sample against a cycle-feedback hill climb at the same
  evaluation budget, must reach a strictly higher-cycle case (ROM/600),
  and the A2-1145 (cycles, length) Pareto frontier must dominate the
  uniform frontier. `in_support` rejects COPYOUT/IRQ/length > 600/bank 8.

## A2-1163 slices (`nfscp_xdr`, `msh_redir`)

- **`nfscp_xdr` (`src/nfscp_xdr.rs`, ROCK-P2)**: RFC 1057 SunRPC v2 /
  RFC 1094 NFSv2 framing and reply oracle against the **real**
  `apps/maux/nfscp.c` host build (read-only A2-1156 source via
  `$A2_NFSCP_C`, sibling `a2-1156/apps/maux/nfscp.c` default, merged
  in-repo `apps/maux/nfscp.c` fallback). The harness interposes the POSIX
  UDP transport (`send`/`recv`/`poll`/`socket`/`connect`/`close`) so a
  scripted datagram sequence drives the real `rpc_begin`/`rpc_check`/
  `rpc_finish` and every op decoder without a socket; a Rust
  transcription materializes the same packets and predicts the exact
  request bytes (AUTH_NULL/AUTH_UNIX), xid matching (stale replies
  skipped and retransmitted), malformed/truncated/garbage/denied
  rejection, the 512 B request/datagram bound (E2BIG before send, replies
  read truncated), op results and the `NFSCP_RETRY` timeout path.
  Mutations: `Xid` drops the `if (v != xid)` check (`nfscp_xdr:verdict`)
  and `Trunc` clamps a short READ instead of failing `short read data`;
  both shrink to minimal counterexamples.
- **`msh_redir` (`src/msh_redir.rs`, ROCK-P2)**: arbitrary `<`, `>`,
  `>>`, `N>`, `N>&M`, `N<&M`, `N>&-` sequences and the pipeline
  `out_fd` against the **real** `apps/maux/msh.c` host build
  (`$A2_MSH_C`, sibling `a2-1160/apps/maux/msh.c` default) calling its
  `msh_test_fdacts()` hook (`parse_scmd` + `build_fdacts`,
  `-DMSH_HOST -DMSH_TEST_MAIN`). The ordered POSIX model resolves every
  `N>&M` through the parent fd map (`fd_cmap[8]`) as of that point and
  checks the emitted DUP/CLOSE records act-for-act plus the host
  `open()` flags through the file sizes (`>` truncates, `>>` keeps).
  Mutation `NoCmap` drops the `fd_cmap` lookup — the A2-1158/A2-1160
  `CMD >> FILE 2>&1` bug — and shrinks to the minimal dup shape.
  The slice stays inside msh's supported `MAX_REDIR` (4) arity; the
  observed `>4` redirection policy (slot 3 overwritten by the last
  redirection, so intermediate ones are silently dropped) is pinned by
  `msh_redir_gt4_policy_pin` and flagged as a latent lossy-input issue
  in the A2-1163 report.

## A2-1169 slice (`prodoscp_fatcp`)

- **`prodoscp_fatcp` (`src/prodoscp_fatcp.rs`, ROCK-P2)**: read-only
  ProDOS 8 and FAT16/FAT32 image parsing against the **real**
  `apps/maux/prodoscp.c` and `apps/maux/fatcp.c` (read-only A2-1153
  source via `$A2_PRODOSCP_C`/`$A2_FATCP_C`, sibling `a2-1153/apps/maux`
  default, merged in-repo fallback). Each case builds a deterministic
  image in Rust (valid volume plus an optional targeted corruption),
  runs the tool under a hard timeout on the generated file, and compares
  exit code and full stdout against a Rust oracle that mirrors the
  tools: ProDOS volume/directory header checks, seedling/sapling/tree
  chains (sparse zero pointers), FAT16/FAT32 BPB mount math, FAT chain
  walking with cycle/bad/OOB rejection, 8.3 entries, and partial output
  before failure. Malformed, truncated, cyclic-chain and out-of-bounds
  images must fail closed under UBSan with no hang. Mutations
  `ProdosNoSteps` (directory-walk step guard removed: a cyclic directory
  hangs) and `FatNoBounds` (cluster bounds removed: an out-of-range
  chain entry is followed and emits extra data) both shrink to minimal
  witnesses.
- **vfs template determinism (A2-1169)**: `mkfs.minix` stamps the root
  inode with `time(NULL)` (util-linux ignores `SOURCE_DATE_EPOCH` here),
  which made `artifact_sha256["vfs:vfs_template"]` vary between campaign
  runs. The vfs build now zeroes every inode timestamp, so two
  consecutive campaigns produce identical behavioral **and** artifact
  hash manifests.

## A2-1178 slice (`nfscp`)

- **`nfscp` (`src/nfscp.rs`, ROCK-P2)**: end-to-end RFC 1094 NFSv2 / XDR
  command flows against a deterministic in-process Rust UDP mock server
  (loopback ephemeral ports for portmapper, MOUNT v1 and NFSv2) and a
  flow oracle, differential against the real MAME-qualified
  `apps/maux/nfscp.c` (read-only A2-1156 source via `$A2_NFSCP_C`).
  Covers `ls` (READDIR), `cat`/`get` (LOOKUP/GETATTR/READ) and `put`
  (CREATE/WRITE with the EEXIST fallback), including the portmapper
  flow; valid inputs must be rc=0 with exact stdout and side effects
  (local file for `get`, reconstructed remote file for `put`), so the
  differential cannot pass vacuously. The server perturbs one reply per
  case: truncation, stale xid, NFS/accept status errors, MSG_DENIED,
  header-only packets, oversized/short READ counts (XDR padding
  modelled), malformed/cyclic READDIR lists and dropped replies - all
  must fail (or degrade) exactly as the oracle predicts, with no hang
  and no UBSan report. Mutations `Xid` (reply-xid check removed, a stale
  READ is accepted: `nfscp:stdout`) and `Bounds` (READ length check
  removed, a short count is clamped: `nfscp:rc`) both shrink to minimal
  witnesses.

## A2-1259 slice (`svc_inetd_auto`)

- **`svc_inetd_auto` (`src/svc_inetd_auto.rs`, ROCK-33)**: the A2-1246
  `ENABLE_INETD=AUTO` boot predicate, the `inetd_conf.h` high-bit/CR
  parser, the `service inetd` argv contract and the W5100
  `ksock_listen(0) == EINVAL` guard, against the real guest-branch code.
  The harness host-compiles the pinned read-only A2-1246
  `apps/maux/service.c` + `rc_conf.h` + `inetd_conf.h` (via
  `$A2_SIA_TREE`, the sibling `a2-1246` default) with only `<maux.h>` /
  `<kstat.h>` shimmed and the launch primitives recorded, so `cmd_boot`,
  `svc_boot_chip()` and `build_argv` run exactly as on the 6502; the
  W5100 driver's `ls_listen` port guard is transcribed from
  `os/maux/direct/drv/w5100.s` and the real file is pinned, so the
  transcription cannot drift. Inputs are pools (`rc.conf` 12, cmdline
  10, `inetd.conf` 18 -- LF/CR/CRLF, high-bit files, every reject path)
  drawn by index; checks are `conf`/`probe`/`argv`/`boot`/`driver`/
  `replay`. Ten mutations kill: `AutoBankFloor`, `AutoOptOut`,
  `AutoExplicitNo`, `ArgvNameMarker` (the A2-1246 bug), `ProbeZero`,
  `CrNotLine`, `HighBitMask`, `StoreUnmasked`, `GuardDropped` and
  `ChipAlways`, shrinking to minimal witnesses.


## A2-1265 slice (`cb_pool_geom`)

- **`cb_pool_geom` (`src/cb_pool_geom.rs`, ROCK-35)**: the A2-1254
  (`9e7f1c0`) RamWorks data-pool geometry `pool(b) = max(0, b - 48)`
  (0 at or below 48 probed banks, 14 banks/665 KiB on the 62-bank
  direct live model, 16/760 on a 64-bank 4 MiB card, 80 on 128 banks;
  190 pages/bank, `pool * 48640 / 1024` KiB floored) and the `cbank`
  contract: bare invocation adapts to the live pool, explicit `N`
  requires exactly `N` (with the `(unsigned char)atoi` modulo-256
  wrap), a zero pool takes the graceful `ENOMEM` branch, and `child`
  exits 0 still holding its banks. The transcription is pinned to
  the real `cbank.c`/`bankmem.h` markers (`$A2_CB_TREE`, sibling
  `a2-1263`), so it cannot drift. Eight mutations kill:
  `Reserve47`, `Reserve50`, `BareAssumesZero` (the pre-A2-1254 bug),
  `Pages189`, `BankBytes64K`, `NoU8Trunc`,
  `ExplicitZeroSkipsStat` and `ChildNeedsPool`, shrinking to
  minimal witnesses.
## A2-1261 slice (`getty_service_irq`)

- **`getty_service_irq` (`src/getty_service_irq.rs`, ROCK-34)**: the
  A2-1247/A2-1252 P6.17 contracts -- `rc_getty_should_boot()` (tri-state
  `ENABLE_GETTY`, `AUTO` needs `RC_GETTY_MIN_BANKS` 8 banks plus a slot-2

## A2-1267 slice (`a2xterm_cr_font`)

- **`a2xterm_cr_font` (`src/a2xterm_cr_font.rs`, ROCK-36)**: the
  A2-1256 CR/LF/CRLF semantics and `-f <font>` geometry invariants of
  the pinned `a2xterm` guest. `xt_feed()`'s newline model -- bare CR is
  a newline (column reset plus row advance, sets `cr`), the LF of a
  CRLF pair is consumed (one newline, not two), a bare LF is a newline
  (pipedshell must not stair-step), and any other byte including ESC
  ends the pair (`CR X LF` is two newlines) -- is transcribed as a
  `Grid` DUT and cross-checked against an independent line-oriented
  `RefScreen`/`RefTok` model plus a byte-level closed form (escape-free,
  non-wrapping streams only: the column-80 auto-wrap is a newline the
  closed form does not count). `xt_newline()` clamps at `XT_ROWS-1` and
  scrolls once per newline; backspace at column 0 stays put. The font
  path (`x11_fixed_font`, `x11_client.c`) requires a non-empty name of
  at most `X11_FONT_NAME_MAX` (64), an `OpenFont` length of
  `12+((namelen+3)&~3)`, a `q[0]==1` reply with `7<=words<=8000`,
  `max_bounds` width equal to `min_bounds` (fixed pitch), width 1..=32
  and height 1..=64. The window is `80*cell_w` x `24*cell_h`: the
  zero-query default is 640x312 and the `a2xterm-mock-x11.py` reply is
  720x408. The guest's 16-bit `unsigned` height sum is modelled
  (`ascent+descent` wraps to 54464 for the 60000/60000 reply, so
  `ascent > height` is what rejects it -- a check unreachable from a
  32-bit host, where the range check fires instead), pinned as the
  computed *value* rather than the verdict. The harness source-pins the
  fixed tree (`$A2_XT_TREE`, sibling `a2-1263` default) and fails
  closed if the A2-1256 markers are absent, because this repo's base
  still carries the pre-fix `a2xterm`. Checks are `crlf`/`cursor`/
  `scroll`/`chunk`/`font_name`/`font_geometry`/`font_fixed`/`window`/
  `fallback`/`pin`/`replay`; sixteen mutations kill
  (`CrNoRowAdvance`, `LfNoColReset`, `CrlfDoubleNewline`,
  `PairNotBroken`, `NoCrFlag`, `ScrollTwice`, `BackspaceUnderflow`,
  `FixedFontNotChecked`, `WidthRange`, `HeightNoWrap`, `NameLenOff`,
  `NameEmptyOk`, `NameTooLongOk`, `WordsRange`, `ReplyCodeIgnored`,
  `AscentCheckDropped`).

## A2-1268 slice (`lsslot_via_probe`)

- **`lsslot_via_probe` (`src/lsslot_via_probe.rs`, ROCK-37)**: the
  A2-1250 lsslot 6522 VIA safe-probing contract. `lss_via()` uses the
  kernel's own `TIMER_PRB_MB` method -- T1L-L ($06) is a latch that echoes
  what is written, an empty slot cannot echo two distinct values in a row,
  and a 6522's IER ($0E) reads its enables with bit 7 set -- and the
  safety rule is what it must NOT touch: reads $06/$0E only, writes $06
  only and ends by writing the captured latch back, never a T1C-L ($04)
  read (that is `TIMER_ISR_MB`'s 60 Hz IRQ ack, a stolen tick) and never a
  T1C-H ($05) write (which transfers the latches into the counter and
  restarts T1 in free-run mode). `lss_wants_via()` gates the probe to
  `LSS_NONE` slots only -- no matched ROM, no W5100-claimed slot, and never
  slot 3 with the //e's internal 80-column ROM mapped. The harness
  host-compiles the pinned `lsslot_core.h` verbatim (only the
  `LSS_IO_RD`/`LSS_IO_WR` hooks are overridden; `$A2_LVP_TREE`, sibling
  `a2-1263` default; header sha256 `35e91c5e...` pinned) against four bus
  models -- a full 6522, an echo without IER bit 7, a bus stuck at $A5,
  floating zeros -- and logs every access, so the rule is read from the
  bus, not from the probe's own return value. Checks are `access`/
  `restore`/`echo`/`gate`/`pin`/`replay`; ten mutations kill
  (`ViaReadsT1C`, `ViaWritesT1CH`, `ViaNoRestore`, `ViaRestoresEcho1`,
  `ViaSkipsIer`, `ViaOneEcho`, `ViaEcho2IsEcho1`, `GateIgnoresW5100`,
  `GateIgnoresInternal`, `GateAnySlot`).

## A2-1269 slice (`ping_telnet_guard`)

- **`ping_telnet_guard` (`src/ping_telnet_guard.rs`, ROCK-38)**: the
  A2-1249/A2-1253 W5100 chip-first / SSC-guard contracts --
  `ping_pick_mode()` + `ping_serial_block()` (bare IPv4 + chip + no netd
  refuses with `ERR_CHIP_ICMP`, exit 2, never a silent serial demotion;
  the gateway blocks on a present chip or a held getty line unless `-S`
  or `MAUX_NET_BACKEND=netd` asked for it), the transcribed `ping.c`
  argv scan (`-h`/`--help` are unknown options there: usage, exit 2),
  `tel_args_parse()` + `tel_transport_pick()` +
  `tel_env_forces_gateway()` (`-h`/`--help` stops the scan and exits 0
  opening nothing, the chip is always preferred, the serial gateway is
  opt-in via `-s`/`--serial`, `MAUX_NET_BACKEND=netd` without it exits
  3 -- the A2-1253 bench bug), and `ping_build_target()` /
  `ping_parse_chip_target()` (explicit ports only, `-T` alone appends
  `:80`, ports 1..=65535). The harness host-compiles the pinned pure
  headers unchanged (`$A2_PTG_TREE`, sibling `a2-1263` default, repo
  fallback once merged). Checks are `ping_pick`/`ping_serial`/
  `tel_parse`/`tel_guard`/`tel_env`/`ping_target`/`ping_argv`/`pin`/
  `replay`; eight mutations kill (`SerialChipIgnored`,
  `PickChipIcmpGateway`, `SerialReqNotGateway`, `TelRefuseOff`,
  `TelEnvIgnored`, `TelHelpNoReturn`, `PingBuildNo80`, `PingIpv4Loose`).

## A2-1270 slice (`ed_dirty_write`)

- **`ed_dirty_write` (`src/ed_dirty_write.rs`, ROCK-39)**: the
  A2-1251 (`ec99992`) `/bin/ed` dirty-flag contracts, pinned by
  host-compiling the pinned `apps/maux/ed.c` with `-DED_HOST`
  (tree: `$A2_EDW_TREE`, sibling `a2-1263` default) and driving the
  real binary over scripted stdin in a temp dir -- no transcription
  of the decision logic. A Rust reference model simulates the exact
  command subset and predicts per scenario: exit code, stdout byte
  totals, `q`-warning / EOF-warning / cannot-create stderr counts,
  and written-file bytes. A successful whole-buffer `w` (default or
  `1,$`, to the current file, a new file, or an explicit other file)
  clears `dirty` so `q` quits clean; a partial-range `w`, a failed
  `w`, and a no-match substitute leave it; append/delete/substitute-
  hit set it (and reset `warned`); an empty buffer's full `w`
  counts as saved; `q` warns once then quits on the second `q`,
  `Q` quits at once, EOF dirty warns and exits 1. Fail-closed source
  pins hold the `a1 == 1 && a2 == nlines` clear, the `total >= 0`
  guard, both quit paths, and all three mutator `dirty = 1` sites.
  Checks are `full_clears`/`partial_keeps`/`mutate_sets`/
  `fail_keeps`/`empty_full`/`quit_variants`/`pin`/`replay`; nine
  mutations kill (`FullNotClear`, `PartialClears`, `FailClears`,
  `InsertNotDirty`, `DeleteNotDirty`, `SubNotDirty`,
  `EmptyFullNotClear`, `QFirstQuits`, `WarnedNotResetOnInsert`).

## A2-1271 slice (`getty_ssc_irq`)

- **`getty_ssc_irq` (`src/getty_ssc_irq.rs`, ROCK-40)**: the A2-1252 SSC
  ownership and 6551 interrupt-mode caller contracts. The real
  `ssc_slot.h` `ssc_net_holder()` is **extracted verbatim** at build time
  (brace-matched, anchored, sha256-guarded) and run over a scripted
  process table with the real `pg_name()`: a live netd/pppnetd owns the
  line, an UNUSED slot or an unreadable command never matches, and the
  scan skips its own pid. The `getty.c`/`stty.c` `main()` prefixes are
  transcribed (anchor-checked against the pinned sources): the `-F`
  gates (`!force && holder && holder != getpid` for getty, `!r.force &&
  ssc_net_holder()` for stty), the getty 7-data-bit floor and `-s` slot
  resolution, the stty read-modify-write of the 6551 command/control
  registers, and the report path that never touches the registers
  without a baud/framing request. Both program the line with
  `SSC_CMD_IRQ_ON` ($09) -- no programmed command register, on any path,
  ever has the receive-interrupt-disable bit ($02) set. The harness
  host-compiles the pinned `ssc_core.h`/`stty_core.h`/`pgrep_core.h`
  verbatim and mirrors the stty/getty argv pools (parity-checked);
  `$A2_GSI_TREE`, sibling `a2-1263` default. Checks are `parse`/`getty`/
  `stty`/`holder`/`irq`/`pin`/`replay`; twenty mutations kill
  (`IrqOnPolled`, `SttyKeepsIrd`, `SttyDefaultZero`, `ParseVerbRaw`,
  `ParseSerialRaw`, `ParseBaud110`, `ParseFrameCase`,
  `GettyGateNoForce`, `GettyGateIgnoreHolder`, `GettyGateNoSelf`,
  `GettyBitsGuard`, `GettyBaudDefault`, `GettySlotPresent`,
  `SttyGateNoForce`, `SttyGateIgnoreHolder`, `SttyWriteSwap`,
  `SttyConsoleAlways`, `HolderDropPpp`, `HolderSelf`, `HolderUnused`).


## A2-1273 slice (`tmpfs_dispatch_ops`)

- **`tmpfs_dispatch_ops` (`src/tmpfs_dispatch_ops.rs`, ROCK-41)**: the
  production Bank-58 flat tmpfs (`os/maux/direct/tmpfs/dispatch.c` +
  `pages.inc`, pinned read-only a2-1258/a2-1263) host-compiled
  unchanged and driven over a line op protocol (create/open/write/
  read/seek/truncate/unlink/rename/stat/close) against an independent
  Rust reference model of the 32-entry inode table, the 137-page
  pool/free-list accounting, and byte contents. Pins byte-exact
  page-crossing I/O, zero-filled sparse/truncate growth, no-leak page
  accounting on shrink/truncate/unlink/rename-replace, inode
  exhaustion (FULL) and page-pool exhaustion (FULL) without
  corruption, EOF clamping, the flat namespace (no mkdir/rmdir; only
  the synthetic `/tmp` and `/var/run` roots are directories), 8-handle
  ENFILE, and synthetic directory-block reads. Fail-closed source pin
  via `tdo_pins()` (`$A2_TMPFS_TREE`, sibling a2-1258/a2-1263).

## A2-1275 slice (`telnet_iac_codec`)

- **`telnet_iac_codec` (`src/telnet_iac_codec.rs`, ROCK-42)**: the
  production Telnet IAC engines (`apps/maux/telnet_iac.h` client +
  `apps/maux/telnetd_iac.h` server, read-only a2-1263 `7b7e9ff`,
  SHA-256-pinned) driven against independent Rust models over a hex
  op protocol. Pins IAC/IAC-literal, WILL/WONT/DO/DONT negotiation
  (client DO/DONT replies, server WILL-once loop guard, BRK/IP ->
  Ctrl-C), SB..IAC SE skipping with embedded IAC IAC, truncated SB,
  unbounded 400-byte SB payload, side-specific CR/NUL/LF handling,
  outbound escaping (client 0xFF only; server telnet CRLF+0xFF vs raw
  transparent) and `td_initial`. Every inbound stream runs at chunk
  sizes 0/1/2/3/7/9999 with byte-identical transcripts. Six mutations
  kill (`ClientWillRefuse`, `ClientWontAnswers`, `ServerDoRepeats`,
  `SbEndsEarly`, `ClientCrNulLf`, `ServerEscapeFF`).

## A2-1276 slice (`inetd_conf_parse`)

- **`inetd_conf_parse` (`src/inetd_conf_parse.rs`, ROCK-43)**: the
  A2-1246 revision of `apps/maux/inetd_conf.h`, the self-contained C99
  `/etc/inetd.conf` parser behind the unified card's default-on
  `ENABLE_INETD=AUTO` `inetd`/`telnetd:23` service. The header compiles
  **verbatim** on HOST from the sha256-pinned read-only A2-1263 bytes
  (`$A2_ICP_TREE`, sibling `a2-1263` default); the harness drives one
  hex-encoded config text per process and dumps the return value, the
  exact reason literal and the full service table. The slice pins the
  line scan (mask `0x7F`, CR / LF / CRLF each end one line, a `0x80`
  masks to an embedded NUL, 199 stored bytes max), comments and blanks,
  the 16-field tokenizer, the 4-service / 4-argument / 32-byte-arg /
  64-byte-program bounds, `tcp`-only case-insensitive proto, absolute
  paths, `strtol` port 1..65535 with duplicate detection, and
  `args[0] == prog`. Checks are `parse`/`err`/`svc`/`bounds`/`pin`/
  `replay`; seventeen mutations kill (`MaskDrop`, `CRNotTerm`,
  `LineCapTight`, `HashDollar`, `ProtoUpper`, `AbsLoose`, `PortZero`,
  `PortTop`, `DupMiss`, `SvcCapEarly`, `ArgCapEarly`, `ProgCapEarly`,
  `NargsOff`, `ArgvShift`, `ProtoStore`, `BlankReject`, `TokArray8`).
  SSC and refuses while netd is resolved on, `YES` drops only the bank
  condition) driven through `cmd_boot` (getty is machine-gated, not
  runlevel-gated); the `ssc_net_holder()` pgrep-style process scan whose
  name matching is the real `pgrep_core.h` `pg_name()` (a live
  netd/pppnetd owns the line, never the 6551 RX-IRQ bit); and
  `SSC_CMD_IRQ_ON` ($09), the kernel's interrupt-mode command getty and
  stty program, with `stty_registers()` always leaving the RX IRQ on and
  a never-programmed card at exactly $09. The harness host-compiles the
  pinned guest branch (`service.c` + `rc_conf.h`; `$A2_GIA_TREE`, sibling
  `a2-1247` default) with `<maux.h>`/`<kstat.h>`/`<ssc_slot.h>` shimmed
  (the real `ssc_write()` is 6502 asm), transcribes the holder loop over
  the real `pg_name()` and pins the real `ssc_slot.h`/`getty.c`/
  `ssc_core.h`/`stty_core.h` text. Checks are `argv`/`getty`/`holder`/
  `irq`/`pin`/`replay`; fourteen mutations kill (`GettyMinBanks`,
  `GettyIgnoreNetd`, `GettyAutoNoBanks`, `GettyNoSsc`, `GettyRunlevel`,
  `GettyArgsLump`, `PgTabStop`, `PgFirstSlash`, `HolderDropPpp`,
  `HolderUnused`, `HolderSubstring`, `IrqOnPolled`, `SttyKeepsIrd`,
  `SttyDefaultZero`).

## A2-1278 slice (`rc_conf_parse`)

- **`rc_conf_parse` (`src/rc_conf_parse.rs`, ROCK-44)**: the
  production boot config parser (`apps/maux/rc_conf.h`, read-only
  a2-1263 `7b7e9ff`, SHA-256-pinned) driven against independent
  Rust models over a hex op protocol. Pins defaults, `KEY=VAL`
  parsing (whitespace, `#` truncation, single/double quotes,
  CRLF, last-value-wins, unknown keys, >=160-byte line rejection),
  runlevel presets vs explicit `ENABLE_*` overrides, boolean
  vocabularies, `ENABLE_INETD=AUTO` override-clearing and the
  tri-state `ENABLE_GETTY=AUTO`, 63-byte host-string bounds,
  boot-cmdline `single`/`runlevel=` words, `rc_getty_should_boot`,
  the service registry/`rc_name_ok`, `rc_conf_set_enable` rewrites,
  and `rc_parse_pid` bounds. Eight mutations kill (`BoolYes`,
  `Preset3`, `InetdAuto`, `GettyAuto`, `QuoteStrip`,
  `SetEnableSwap`, `NameMax`, `BootLevel`).

## A2-1280 slice (`httpd_core_parse`)

- **`httpd_core_parse` (`src/httpd_core_parse.rs`, ROCK-45)**: the
  A2-1263 revision of `apps/maux/httpd_core.h`, the Wozix httpd request
  parser, router and response formatters. The header compiles
  **verbatim** on HOST from the sha256-pinned read-only A2-1263 bytes
  (`$A2_HCP_TREE`, sibling `a2-1263` default); the harness drives a
  short op script per process (`P` parse/route, `R` route, `C`
  `httpd_ci`, `H`/`E` head/error, `F` put/putu/putc, `M`/`I`
  metrics/index) and dumps every returned byte. It complements
  `httpd_guestbook`, which pins the A2-1234 revision of the same header
  through the full state machine: here the A2-1250 tmpfs `" B"` unit
  and the `(Wozix)` branding are pinned byte for byte. Checks are
  `parse`/`req`/`route`/`ci`/`frame`/`put`/`page`/`pin`/`replay`;
  twenty-five mutations kill (`MethodCap`, `PathCap`, `QueryKeep`,
  `VersionNoDot`, `VersionPrefix`, `MethodCase`, `CLBound`, `CLLen`,
  `FormEq`, `BodyOff`, `ReasonForbid`, `ReasonUnknown`, `HeadProto`,
  `TypeDefault`, `PutuTen`, `PutuPush`, `RouteDot`, `RouteRoot`,
  `IndexUnit`, `TmpfsUnit`, `WozixError`, `MetricsTick`, `CiBound`,
  `PathLead`, `HeaderPost`).

## A2-1283 slice (`telnet_iac_proto`)

- **`telnet_iac_proto` (`src/telnet_iac_proto.rs`, ROCK-46)**: the
  production Telnet IAC state machines (`apps/maux/telnetd_iac.h`
  server and `apps/maux/telnet_iac.h` client, read-only a2-1263
  `7b7e9ff`, both SHA-256-pinned) driven against independent Rust
  models over a hex op protocol. Pins `IAC IAC` escaping, 3-byte
  option negotiation (once-only server `WILL`, client `remote_echo`,
  silent `WONT`/`DONT`), subnegotiation skipping incl. escaped
  `IAC IAC` and unterminated streams, `CR NUL`/`CR LF`/bare-`CR`
  handling (differing per side), `BRK`/`IP` -> Ctrl-C, chunk-boundary
  invariance, outbound escaping, `td_initial`, escape keys, and
  `telnet_parse_target` bounds. Ten mutations kill (`SgaOnce`,
  `ServerWill`, `ClientWillDont`, `ClientEchoFlag`, `ServerCr`,
  `ClientCr`, `ServerSbSe`, `ClientEscapeFf`, `TdEscapeLf`,
  `TargetPort`).

## A2-1285 slice (`pwdb_pwhash`)

- **`pwdb_pwhash` (`src/pwdb_pwhash.rs`, ROCK-47)**: the A2-1263
  revision of `apps/maux/pwdb.h` and `apps/maux/pwhash.h`, the
  `/etc/passwd` record reader/finder/atomic updater and the XTEA
  password hash. Both headers compile **verbatim** on HOST from the
  sha256-pinned read-only A2-1263 bytes (`$A2_PWDB_TREE`, sibling
  `a2-1263` default) behind a four-line `<maux.h>` host shim; the
  harness drives a short op script per process (`L`/`Z` load,
  `K`/`N` lock and new-path gates, `E` `pwdb_line`, `F` `pwdb_find`,
  `H` `pw_hash`, `V` `pw_check`, `W` `pwdb_set_hash`) and prints the
  whole 2064-byte `pwdb_buf`, the file, the lock and the new path.
  Contract pins include the 6-colon floor, the field caps
  (name 23, hash 19, dir 47, shell 31), `pwdb_num`'s digit stop and
  unsigned wrap, the first-match rule, the 2000/2001-byte load bound,
  the 2032-byte edit bound, the `$`-salt-11 hash format and the
  empty/locked/damaged verification states; `pwp_known_vectors` holds
  `pw_hash` to `scripts/a2pw.py`'s values (apple/aP.1, root/rT.0, the
  24-character cap). Checks are
  `load`/`parse`/`find`/`hash`/`check`/`update`/`fs`/`pin`/`replay`;
  thirty-one mutations kill (`Fields8`, `Colon`, `Comment`, `NumAny`,
  `HashAt`, `HashLen`, `FirstMatch`, `LineEnd`, `LoadWant`,
  `LoadExtra`, `LoadNul`, `LoadErr`, `LockNoExcl`, `LockErr`,
  `UnlockNew`, `CommitDir`, `CommitRename`, `SetBound`, `SetMove`,
  `SetCopy`, `SetLen`, `Rounds15`, `AlphaNext`, `SaltMove`, `H0`,
  `Xtea31`, `Kr1`, `Kn2`, `CheckEmpty`, `CheckSixteen`, `CheckDiff`).

## A2-1300 slice (`spflash_core`)

- **`spflash_core` (`src/spflash_core.rs`, ROCK-51)**: the A2-1296/A2-1298/A2-1299
  `apps/maux/spflash_core.h` SmartPort flash protocol and fail-closed
  root-write guard, host-compiled verbatim from the sha256-pinned
  read-only A2-1296 bytes (`$A2_SPFLASH_TREE`, sibling `a2-1296` default).
  Independent Rust models pin CRC-16/CCITT-FALSE, wire framing
  (magic/version byte/length/CRC rejects), the `SP_GUARD_ROOT_UNKNOWN`
  fail-closed guard, case-insensitive exact `spflash_match_root_volume`,
  START bounds including the 16383-block chunk cap, full DATA sequencing,
  and 128-byte chunked reassembly (duplicate re-ACK, ahead `E_SEQ`,
  short-chunk reject, block-ready CRC). Checks are
  `crc`/`frame`/`guard`/`match`/`start`/`chunk`/`data`/`pin`/`replay`;
  twelve mutations kill (`CrcInit`, `CrcPoly`, `MagicParse`, `FrameLen`,
  `GuardUnknown`, `GuardRoot`, `UnitMax`, `ChunkSize`, `ChunkCap`,
  `MatchCase`, `MatchExact`, `SeqDup`).

## A2-1302 slice (`inetd_telnet_text`)

- **`inetd_telnet_text` (`src/inetd_telnet_text.rs`, ROCK-52)**: the
  A2-1293 `apps/maux/inetd.c` `untext()` maux-text folding (high-bit
  `& 0x7F`, CR/LF -> LF, split-CRLF swallow via `last_cr`, NUL drop,
  control passthrough), `is_telnet()` port-23/`telnetd` gating, the
  real `telnetd_iac.h` `td_escape()` NVT escaping (LF -> CRLF,
  IAC -> IAC IAC, raw passthrough), and the shipped
  `etc/inetd.conf` `23 tcp /bin/msh -i` contract, host-compiled
  verbatim from sha256-pinned read-only A2-1293 bytes
  (`$A2_INETD_TREE`, sibling `a2-1293` default; the two `static`
  functions are extracted brace-verbatim from `inetd.c`). Checks are
  `untext`/`escape`/`gate`/`conf`/`pin`/`replay`; ten mutations kill
  (`HighBit`, `CrFold`, `CrlfSwallow`, `NulKeep`, `EscapeLf`,
  `EscapeIac`, `EscapeRaw`, `GatePort`, `GateTelnetd`,
  `ConfDropArg`).

## A2-1306 slice (`bye_unit_handoff`)

- **`bye_unit_handoff` (`src/bye_unit_handoff.rs`, ROCK-54)**: the
  A2-1294 `bye -u <1..8>` chain-boot and `$03E0-$03E2` handoff
  contract, host-transcribed from sha256-pinned read-only A2-1294
  bytes (`$A2_BYE_UNIT_TREE`, sibling `a2-1294` default):
  `bye.s` CLI parsing (`PROCPARM+0` unit, bare/path forms write 0,
  all other spellings exit 2 with no `SYS_BYE`), `PRC_BYE_UNIT`
  range gate (0..8, `ERR_INVAL` above 8, `K_BYE_FINISH` default
  `K_COLD` vs `K_BYE_CHAIN`), and `stage1.S` consume-and-clear
  with unit-1 fallback plus no stale magic after a failed read.
  Checks are `buh:cli-*`/`buh:gate-*`/`buh:finish-default`/
  `buh:magic`/`buh:fallback`/`buh:handoff-clear`/`buh:stale`/
  `buh:pin`; eleven mutations kill (`CliBase`, `CliRange`,
  `CliSecond`, `CliPathArity`, `GateRange`, `GateFinishDefault`,
  `GateStore`, `MagicByte`, `FallbackUnit`, `HandoffClear`,
  `ChainStale`).

## A2-1309 slice (`idle_t1_rearm`)

- **`idle_t1_rearm` (`src/idle_t1_rearm.rs`, ROCK-55)**: the A2-1304
  (`0e42236d`) 6522 T1 IRQ-race and `IDLE_PROC` re-arm contract,
  host-transcribed from sha256-pinned read-only A2-1286 bytes
  (`$A2_IDLE_T1_TREE`, sibling `a2-1286` default):
  `os/maux/a2boot/test/sim.c` (`--irq-race` last-writer-wins bus vs
  correct OR, `--irq-trace`) and
  `os/maux/direct/kernel/0036-A2-1304-idle-t1-rearm.patch`
  (`TIMER_MODE_MB` gate, `IFR6` check at `$C40D`, T1 latch reload
  `$95/$42` clearing `IFR6`). Checks are `itr:race-drop`/
  `itr:last-writer`/`itr:correct-bus`/`itr:race-level`/
  `itr:idle-mode`/`itr:idle-bit`/`itr:idle-ier`/`itr:idle-preserve`/
  `itr:rearm-clear`/`itr:latch-bytes`/`itr:recover-tick`/
  `itr:dead-stays-dead`/`itr:pin`; eleven mutations kill (`RaceOr`,
  `OrderSwap`, `CorrectRace`, `IdleModeGate`, `IdleBit`,
  `IdleNoClear`, `LatchSwap`, `IdleAlwaysClear`, `IdleIerGate`,
  `RecoverStuckVia`, `RecoverDeadRevives`).

## A2-1305 slice (`a2bench_boot`)

- **`a2bench_boot` (`src/a2bench_boot.rs` + `src/a2bench_boot/harness.c`, ROCK-52)**:
  the A2-1301 @ 4b112232 `a2bench` remote-boot and SSC-console contracts
  (`$A2_BB_TREE`, sibling `a2-1301` default; `build/a2pxe/a2bench.res`).
  The `bench.c` cache prefix, `case BC_BOOT:` body, `sp_boot_unit`,
  `ssc_init`, `con_cmd`, `con_byte`, `con_exec`, `con_status`, `has_a2`
  and `err` are extracted verbatim into the host harness; the
  `bench_crt.S` `sp_call`/`go_boot` contracts run as the real pinned
  65C02 bytes ($81EC/81 B, $A4E4/38 B, $81D8/20 B) under `a2emu65`
  against a modeled SmartPort card at `$C500`. Checks are
  `boot`/`console`/`line`/`ssc`/`guest`/`pin`/`replay`; sixteen mutations
  kill (`UnitZero`, `UnitNine`, `NoSmartMap`, `CacheBypass`, `PostFirst`,
  `Cmd0B`, `Ctl1D`, `InjectBinary`, `A2AsConsole`, `TrailingADefer`,
  `SigFirst`, `SigSecond`, `SigSkip`, `ZpNoRestore`, `EntryDecoy`,
  `HandoffX60`).

## A2-1313 slice (`bye_root_handoff`)

- **`bye_root_handoff` (`src/bye_root_handoff.rs`, ROCK-57)**: the
  A2-1303 (`77282812`) revision of the A2-1294 `bye -u <unit>`
  contract and its non-unit-1 root propagation, host-transcribed
  from sha256-pinned read-only A2-1303 bytes (`$A2_BYE_ROOT_TREE`,
  sibling `a2-1303` default): `handoff.h` (`2849cbff…`, folded-tree
  revision referencing patch 0036), `stage1.S` (`1cc6bd11…`,
  identical to a2-1294), `a2boot.h` (`BI_UNIT=11`), `main.c`
  (`sp_unit = BI[BI_UNIT];`), and
  `0036-A2-1294-bye-unit-chainboot.patch` (`048d2c15…`, identical
  bytes to a2-1294's 0035). Slice 50 (`bye_unit_handoff`) already
  pins the CLI/gate/handoff against a2-1294; this slice pins the
  folded revision and the propagation it does not: stage1 selects
  the unit (fallback 1), stores it to `BI_UNIT`, clears the magic,
  and stage 2 reads its root from `BI[BI_UNIT]`. Checks are
  `buh:bi-store`/`buh:root-hardcode`/`buh:fallback-prop`/
  `buh:magic-prop`/`buh:range-prop`/`buh:prop-clear`/
  `buh:read-unit`/`buh:e2e-reject`/`buh:e2e-bare`/`buh:e2e-unit`/
  `buh:pin`; ten mutations kill (`BiStoreOne`, `SpHardcode1`,
  `NoFallbackZero`, `MagicM1Skip`, `RangeSkip`, `ClearSkip`,
  `ReadRotate`, `E2eRejectBoots`, `E2eBareUnit2`, `E2eDigitBase`).

## A2-1316 slice (`ssc_hold_tx_dirty`)

- **`ssc_hold_tx_dirty` (`src/ssc_hold_tx_dirty.rs`, ROCK-58)**:
  the A2-1303 `0037-A2-1303-ssc-hold-tx-dirty.patch` (`7a04c225…`)
  SER_TXDIRTY contract, host-transcribed from the sha-pinned patch
  and the applied `build/direct/maux/src/kernel/ser.s`
  (`96569cd2…`, `$A2_SSC_HOLD_TREE`, sibling `a2-1303` default):
  `SER_TXBYTE` sets `SER_TXDIRTY` after the DATA store,
  `SER_TXWAIT` clears it on TDRE, and `SER_HOLD` runs the A2-1290
  enable-$09/bounded-drain(64)/hold-$01 dance only while a byte is
  actually in flight -- a clean hold is a bare `$01` that leaves
  the idle-mode window (and its peer-dribble overruns) untouched,
  the `:clean` path clears the flag, and `SER_GATE` still only
  holds when the net is on. Checks are `sht:clean-open`/
  `sht:dirty-drain`/`sht:span-bound`/`sht:clean-clear`/
  `sht:held-set`/`sht:cmd-off`/`sht:txbyte-set`/`sht:txwait-clear`/
  `sht:txbyte-cmd`/`sht:gate-net`/`sht:pin`; ten mutations kill
  (`CleanOpensLine`, `DirtySkipsDrain`, `TxbyteNoSet`,
  `TxwaitNoClear`, `HoldNoCleanClear`, `SpanWrong`,
  `GateIgnoresNet`, `HeldNotSet`, `CmdOffWrong`,
  `TxbyteHeldNoCmd`).

## A2-1310 slice (`a2benchctl_wire`)

- **`a2benchctl_wire` (`src/a2benchctl_wire.rs` + `src/a2benchctl_wire/harness.py`, ROCK-56)**:
  the A2-1295 @ c931e89 `tools/a2benchctl.py` host-controller and
  serial-boot wire contracts (`$A2_ABW_TREE`, sibling `a2-1295`
  default). The real Python tool is loaded from a sha256-checked temp
  copy (one mutation per copy, never the tree) and driven by a scripted
  fake link: frame encoding (`"A2"`, little-endian seq/length,
  CRC-16/XMODEM), fail-closed `parse` errors (`short`/`magic`/`length`/
  `crc`), `SerialLink._take` stream resync (noise drop, truncated keep,
  oversized drop, corrupt-candidate recovery), `boot --unit` 1..8 with
  pre-wire refusal of `0`/`9..255`/negative/non-numeric and exact
  `BC_BOOT $30`/`BR_ACK $27`/`BE_RANGE`/`BE_NOSMART`/`BE_SPFAIL`
  handling, `sscmode console|binary` (`BC_SSCMODE $32`, `$01`/`$00`,
  invalid-mode refusal), and transport safety (8N1 raw `SerialLink` at
  9600/19200, unknown-baud refusal, `text_of` high-bit strip + CR->LF).
  Checks are `crc`/`build`/`parse`/`stream`/`boot`/`mode`/`serial`/
  `text`/`pin`/`replay`; twenty-four mutations kill (`CrcInit`,
  `BuildMagic`, `BuildLen`, `ParseShort`, `ParseMagic`, `ParseLength`,
  `ParseCrc`, `BootUnitZero`, `BootUnitNine`, `BootUnitSkip`,
  `BootAckSkip`, `ErrMisclass`, `SeqIgnore`, `RetryDrop`, `SscSwap`,
  `SscGuard`, `SscChoices`, `TakeTooBig`, `SerCflag7`, `SerParity`,
  `SerStop2`, `SerLflag`, `TextHighBit`, `TextCr`).

## A2-1325 slice (`a2boot_auto_select`)

- **`a2boot_auto_select` (`src/a2boot_auto_select.rs`, ROCK-60)**:
  the a2-1321 (`645ef55a`) a2boot unit auto-select and probe
  invariants, host-transcribed from sha256-pinned read-only bytes
  (`$A2_BOOT_AUTO_TREE`, sibling `a2-1321` default): `main.c`
  (`count_banks` 128-probe ceiling, `sp_unit = BI[BI_UNIT]`),
  `core.c` (`mx_mount` magic `$2468`/`$2478` at meta+16, zone
  word at meta+10), `core.h`, `handoff.h`, `stage1.S`
  (`params_unit` unit-1 default, `BI_UNIT` store), `a2boot.h`,
  and `host_test.c` (128-bank ceiling assertions). Slice 32
  (`a2boot_select`) pins the menu/wozix128 diversion; this slice
  pins the machinery under it: descending highest-first bank
  writes make the count monotonic and saturating at exactly 128
  under aliasing, mount validation accepts only the two magics
  with a zero zone word, and stage1 unit selection falls back
  to unit 1 on any invalid handoff. Checks are `bas:ceiling`/
  `bas:write-order`/`bas:alias-wrap`/`bas:magic-dirsize`/
  `bas:magic-accept`/`bas:zone-check`/`bas:read-fail`/
  `bas:unit-fallback`/`bas:unit-range`/`bas:unit-magic`/
  `bas:pin`; ten mutations kill (`Bound64`, `WriteValuePlusOne`,
  `AliasNoWrap`, `MagicSwap`, `MagicAcceptAny`, `ZoneSkip`,
  `ReadFailIgnore`, `UnitFallbackZero`, `UnitRangeSkip`,
  `UnitMagicSkip`).

## A2-1323 slice (`ksock_udp_reply`)

- **`ksock_udp_reply` (`src/ksock_udp_reply.rs`, ROCK-59)**: the
  a2-1321 (`645ef55a`, `$A2_KUR_TREE`, sibling `a2-1321` default)
  `sdk/maux/common/ksock.c` (`8a1c1a6b…`), `net_udp.c` (`8f4efd2b…`)
  and `net_reply_host_test.c` (`b2b5eb6b…`) contracts, with the
  A2-1296 `w5100.drv` UDP framing rules from the sha-pinned
  `os/maux/direct/drv/w5100.s` (`3f75353c…`) and the A2-1296-revised
  `ksock.h` (`5731c938…`) documentation: `ksock_open`/`ksock_listen`
  marshal the 8-byte block (local port hi/lo, peer IPv4, peer port
  hi/lo) through `SYS_NET` op 7/9 and a `0x100` status bit never
  becomes a descriptor; `ksock_status` is op 8; `ksock_accept`
  retries `EAGAIN` only while the descriptor is not `O_NONBLOCK`;
  `net_send_udp` frames one datagram up to `UDP_MAX_PAYLOAD` 192
  (`host:port\0payload`, empty/`>190`-byte hostport and payload
  overflow refused whole, only status 1 succeeds); the driver moves
  at most 512 TCP bytes per call and one whole UDP datagram up to
  2048, refuses a longer UDP write whole (`EINVAL`), waits `EAGAIN`
  when the ring cannot take it, truncates a short UDP read while
  dropping the rest, points the destination at the datagram sender
  so the reply answers the source port, and the pinned reply-offset
  oracle keeps `rtt = reply[0] | reply[1]<<8` with IPv4 at
  `reply[2..5]` (the pre-A2-678 off-by-one reads `reply[1]`).
  Checks are `kur:ksock_open`/`kur:ksock_err`/`kur:ksock_listen`/
  `kur:accept`/`kur:ksock_status`/`kur:udp_frame`/`kur:udp_bounds`/
  `kur:cap`/`kur:write`/`kur:read_udp`/`kur:read_tcp`/`kur:reply`/
  `kur:pin`/`kur:replay`;
  23 mutations kill (`UdpCap191`, `HostportGe`, `PayloadGe`,
  `StatusIgnored`, `WrongFrame`, `NoNul`, `EmptyHostOk`,
  `NullDataOk`, `PortSwap`, `OpOff`, `AcceptGate`,
  `SstatWrong`, `AddrMissing`, `UdpCap512`, `UdpWholeOff`,
  `NoPeerPut`, `TruncWant`, `TcpCap2048`, `ErrBit80`, `ReplyRttSwap`,
  `ReplyIpStart1`, `ReplyShortSets`, `ReplyStatusIgnored`).

## A2-1327 slice (`ksock_udp_mailbox`)

- **`ksock_udp_mailbox` (`src/ksock_udp_mailbox.rs`, ROCK-61)**:
  the a2-1321 (`645ef55a`) ksock/w5100 mailbox contract,
  host-transcribed from sha256-pinned read-only bytes
  (`$A2_KSOCK_TREE`, sibling `a2-1321` default): `ksock.h`
  (`5731c938…`), `w5100.s` (`3f75353c…`), `w5100-abi.md`
  (`52df11ce…`), `sock-abi.md` (`16bfbc0a…`), `sock.inc`
  (`bdb02176…`), `ksockt.c` (`05101d2e…`). The mailbox layer
  caps every transfer at 255 bytes: a receive takes a whole
  datagram only when it fits 255 and the caller's capacity,
  else reason 7 leaves it pending untouched; a send queues
  whole or not at all. Above it, the socket layer chunks
  larger UDP datagrams and answers would-wait, so `poll()`
  readiness (bound socket, queued data, peer-closed HUP) is
  the non-blocking contract. Checks are `kum:recv-ceiling`/
  `kum:recv-truncate`/`kum:refuse-pending`/`kum:zero-len`/
  `kum:send-ceiling`/`kum:send-refuse`/`kum:poll-empty`/
  `kum:unbound`/`kum:status-in`/`kum:hup`/`kum:pin`; ten
  mutations kill (`RecvAccept256`, `RecvTruncate`,
  `SendAcceptOver255`, `SendPartialOnRefuse`, `ZeroLenRefused`,
  `PollEmptyReady`, `UnboundAccepted`, `StatusInClear`,
  `HupDropped`, `RecvConsumesOnRefuse`).

## A2-1331 slice (`a2boot_c010_uname`)

- **`a2boot_c010_uname` (`src/a2boot_c010_uname.rs`, ROCK-62)**:
  the P0-A2BOOT-C010-AND-UNAME contract (A2-1331 spec slice:
  the production change was still queued when this landed, so the
  slice pins the specified behavior as an independent reference
  model plus sha256-pinned integration points from read-only
  a2-1314 (`4c6d20b2`; `$A2_ACU_TREE`, sibling `a2-1314`
  default): `os/maux/a2boot/main.c` (`$C010` `KBDSTRB`, `key()`
  high-bit read, `countdown()` polling `key()`, the
  `show_menu(); which = countdown();` call site) and
  `third_party/src/maux-patched/src/bin/uname.s` (XCU `snrvma`
  fixed-order field contract). Modeled rules: a stale `$C000`
  latch is cleared via `$C010` before `countdown()` so unattended
  boots return 0; fresh `'1'`/CR -> 0, `'2'` -> 1, `'6'` -> 3,
  other -> 2 (menu); `/etc/wozix-release` (`<40-hex sha>
  <RFC3339Z utc>`) is read with a <=127-byte bound and strict
  shape/charset/range checks; a valid stamp renders
  `1.0+g<sha8>+<HHMM>` (<=24 B, no spaces) with the exact `1.0`
  fallback for absent/malformed files; `uname -a` keeps its five
  fixed-order fields and Drive 1 vs Drive 4 builds stay
  distinguishable. Checks are `acu:c010-stale-trap`/
  `acu:c010-fresh-lost`/`acu:key-map`/`acu:stamp-valid`/
  `acu:stamp-sha-charset`/`acu:stamp-utc-format`/
  `acu:stamp-utc-range`/`acu:stamp-utc-sep`/`acu:stamp-extra`/
  `acu:stamp-truncate`/`acu:stamp-fallback`/
  `acu:stamp-distinct`/`acu:stamp-bound`/`acu:uname-fields`/
  `acu:pin`; sixteen mutations kill (`StaleNoClear`, `ClearLate`,
  `ClearSwallowsFresh`, `UnknownToBoot`, `KeySixAsMenu`,
  `NoShapeCheck`, `OverlongAccept`, `ShaUpperOk`, `ShaShortOk`,
  `UtcNoZOk`, `UtcMonthOk`, `SepTabOk`, `SilentFallback`,
  `ConstantBuildId`, `VersionBloat`, `UnameDropVersion`).

## A2-1332 slice (`msh_line_edit`)

- **`msh_line_edit` (`src/msh_line_edit.rs`, ROCK-63)**: the
  a2-1314 (`4c6d20b2`) msh interactive editor, host-transcribed
  from sha256-pinned read-only bytes (`$A2_MSH_TREE`, sibling
  `a2-1314` default): `apps/maux/msh.c` (`3bb6a812…`),
  `msh_host_test.c` (`a841ab89…`), `docs/msh.md` (`629c9556…`).
  `MAX_LINE` is 255 and printable insert is guarded by
  `ed_len < MAX_LINE - 1`, so the line saturates at 254 with
  mid-line inserts shifting the tail; backspace and
  forward-delete no-op at their bounds; ^A/^E/^U stay in
  bounds and ^K is history-up (there is no kill-to-end). TAB
  completes only at end-of-line on lines up to 120 bytes:
  unique matches append their suffix, multi-matches only the
  longest-common-prefix extension, zero-match and truncated
  (`MAX_ARGS`) lists complete nothing, and `ed_type` refuses a
  suffix that would reach `MAX_LINE`. Checks are
  `mle:insert-bound`/`mle:insert-shift`/`mle:bs-zero`/
  `mle:del-end`/`mle:ctrl-u`/`mle:ctrl-k`/`mle:tab-cursor`/
  `mle:tab-120`/`mle:tab-truncated`/`mle:tab-zero`/
  `mle:tab-overflow`/`mle:pin`; eleven mutations kill
  (`InsertBound`, `InsertNoShift`, `BsZero`, `DelEnd`,
  `CtrlUNoClear`, `CtrlKillsToEnd`, `TabMidCursor`,
  `TabOver120`, `TabTruncated`, `TabZeroTypes`,
  `EdTypePartial`).

## A2-1339 slice (`userdb_core`)

- **`userdb_core` (`src/userdb_core.rs`, ROCK-66)**: the a2-1314
  (`4c6d20b2`) `/etc/passwd` editing core, exercised by compiling
  the real `apps/maux/userdb_core.h` (`22f386de…`) on host over a
  temp copy (`$A2_USERDB_TREE`, sibling `a2-1314` default;
  `userdb_host_test.c` `904d5659…`, `pwdb.h` `ceef63d6…`,
  `pwhash.h` `700fbc67…`, and the host `maux.h` shim also pinned).
  Checks pin user-name shape (1..16 chars,
  `[a-z_][a-z0-9_-]*`), passwd line parsing with
  comment/blank/malformed rejection and fixed-field truncation
  (name/hash/dir/shell caps), leading-digit UID/GID parsing with
  u32 wrap (`12x9` is 12, `-3` is 0), name/ID lookup,
  `udb_next_uid` in the 1000..60000 window (0 at the cap),
  bounded `udb_line` serialization (exact-fit cap accepted,
  one-short refused, zero renders as `0`), and
  `udb_insert`/`udb_remove` buffer edits (leading newline when
  the file lacks one, empty line refused, removed line's newline
  consumed). Signatures are `udb:name-len`/`udb:name-first`/
  `udb:name-upper`/`udb:next-cap`/`udb:next-init`/
  `udb:insert-empty`/`udb:insert-lead-nl`/`udb:line-bound`/
  `udb:catu-zero`/`udb:remove`/`udb:line-uidgid`/`udb:pin`;
  eleven mutations kill (`NameLen17`, `NameFirstDigit`,
  `NameUpperTail`, `NextUidCapSkip`, `NextUidInitOff`,
  `InsertEmptySkip`, `InsertLeadNlSkip`, `LineBoundOff`,
  `CatUZeroSkip`, `RemoveKeepNl`, `LineUidGidSwap`).

## A2-1344 slice (`spflash_direct_root`)

- **`spflash_direct_root` (`src/spflash_direct_root.rs`, ROCK-67)**:
  the A2-1337 (`4a6642d6`, `P0-SPFLASH-DIRECT-ROOT`) direct-Minix
  root-resolution and fail-closed root-guard logic, pinned against
  read-only a2-1337 (`$A2_SDR_TREE`, sibling `a2-1337` default):
  `apps/maux/spflash_core.h` full SHA-256
  `8e32350c061cd985c8d68f1e0626ea0ab2604e809ca91c0694c789b8e2b58946`
  (host-compiled unchanged) and the `spflash --status` branch
  extracted **verbatim** from `apps/maux/spflash.c` SHA-256
  `dc10753e39301548f74e74e0caf156fe39efc4903c207bdca31987ff053c7f24`.
  Modeled rules: SYS_DEVLIST bytes decode slot bits 4-6 / drive bit 7
  ($00/$80 name no device; first block slot wins; units unique and
  ascending; a list with no block device keeps the caller's fallback
  slot); root resolution is fail-closed rule 1 (a ProDOS prefix miss
  returns root unknown, never falls through) / rule 2 (exactly one
  online unit) / rule 3 (unique on-disk Minix v2 signature equal to
  `maux_vstatfs("/")`, 0 or >1 matches unknown); `spflash_guard_write`
  refuses target == resolved root (`SP_GUARD_ROOT`) regardless of
  slot/unit numbering, unknown roots (`SP_GUARD_ROOT_UNKNOWN`) and
  out-of-range targets (`SP_GUARD_RANGE`); `--status` prints
  `root unit <U> (slot <S>); writable units 1..8 except root`, returns
  rc 0 iff U > 0 and writes the undeterminable refusal to stderr when
  U < 0. Checks are `sdr:decode`/`sdr:devset`/`sdr:resolve`/
  `sdr:status`/`sdr:guard`/`sdr:pin`; eighteen mutations kill
  (`DevSlotShift`, `DevSlotZero`, `DevsetFirstSlot`,
  `DevsetSlotFilter`, `DevsetDedup`, `DevsetSort`, `DevsetCap`,
  `RootNameFallthrough`, `RootSingleN`, `RootGeomUnique`,
  `SigEqualFreeb`, `SigEqualState`, `RootSigIndex`, `RootFallback`,
  `GuardRoot`, `StatusRc`, `StatusLine`, `StatusErr`).

## A2-1345 slice (`a2bench_by_handoff`)

- **`a2bench_by_handoff` (`src/a2bench_by_handoff.rs`, ROCK-68)**:
  the a2-1342 (`c60eea43`) `a2bench` `$03E0-$03E2` BY handoff,
  exercised HOST-side by source analysis and simulation over
  SHA-256-pinned temp copies (`$A2_A2BENCH_HANDOFF_TREE`,
  sibling `a2-1342` default): `os/maux/a2pxe/bench_crt.S`
  (`121d3bc2…`), `os/maux/a2pxe/a2bench.h` (`9112d059…`),
  `scripts/check-a2bench.py` (`9fcee92e…`), and
  `os/maux/a2pxe/bench.c` (`5abae397…`, the caller gating).
  Checks pin `go_boot` staging (`$42`→`$03E0`, `$59`→`$03E1`,
  `sp_list+1` unit→`$03E2`, in order, before `jmp $0801`,
  with `X = $2B = $43 = $50` and `rom_text` first), both
  `bench.c` call sites gated on `sp_boot_unit` success
  (console else-branch; UDP `post = 3` only after the
  failure `break`), unit ranges 1-8, the `a2bench.h` BOOT
  documentation, and the checker assertions (failed boot
  unstaged; UDP and serial unit-2 boots stage `42 59 02`);
  simulation predicts the staged bytes per unit and
  `00 00 00` on failure. Signatures are
  `abh:magic0`/`abh:magic1`/`abh:unit-src`/`abh:addr`/
  `abh:jmp-target`/`abh:jmp-missing`/`abh:order`/
  `abh:guard-udp`/`abh:guard`/`abh:checker-fail`/
  `abh:checker-unit`/`abh:header-doc`/`abh:pin`; twelve
  mutations kill (`Magic0Wrong`, `Magic1Wrong`, `Addr1Wrong`,
  `UnitSrcWrong`, `JmpTargetWrong`, `JmpMissing`, `StageSwap`,
  `GuardUdpDrop`, `RangeDropLow`, `CheckerInvertFail`,
  `CheckerWrongUnit`, `HeaderDocWrong`).

## A2-1347 slice (`a2boot_c010_release`)

- **`a2boot_c010_release` (`src/a2boot_c010_release.rs`,
  ROCK-69)**: the A2-1335 + A2-1341 `a2boot` pre-clear and
  build-stamp contracts, exercised HOST-side by source
  analysis and simulation over SHA-256-pinned temp copies
  (`$A2_A2BOOT_C010_TREE`, sibling `a2-1341` default):
  `os/maux/a2boot/main.c` (`480fcc00…`), `a2boot.h`
  (`d33c8e86…`), `stage2.ld` (`91ce9fa2…`),
  `os/maux/a2boot/test/sim.c` (`f34af4f7…`),
  `scripts/test-a2boot.sh` (`7e61a28f…`),
  `scripts/build-direct-workstation-image.sh`
  (`e6045be8…`), and
  `third_party/patches/maux/0031-A2-1335-uname-release-stamp.patch`
  (`7d40b368…`; the brief's `workloads/patches/maux/` path
  does not exist in a2-1341). Checks pin the `$C010`
  pre-clear after `show_menu()` and before `countdown()`
  (fresh press still enters `menu()`), the `sim.c --stale`
  latch fixture and `$C010` handler, both `test-a2boot.sh`
  assertions, the 64 B `cmdline` alias into `BI_CMDLINE`
  keeping `__bss_end <= $2F00`, the builder's
  `<40-hex-sha> <UTC>` stamp into `/etc/wozix-release`, and
  patch 0031's bounded (127 B) reader: exact 61-byte shape,
  UTC punctuation/range validation, `1.0+g<sha8>+<HHMM>`
  rendering, and `1.0` fallback on missing/empty/malformed
  input. Signatures are `acr:preclear-missing`/
  `acr:preclear-order`/`acr:sim-stale`/`acr:test-assert`/
  `acr:bss-alias`/`acr:builder-write`/`acr:builder-sha`/
  `acr:patch-bound`/`acr:patch-shape`/`acr:patch-range`/
  `acr:patch-truncation`/`acr:patch-fallback`/
  `acr:uname-render`/`acr:pin`; twelve mutations kill
  (`PreclearMissing`, `PreclearAfterCountdown`,
  `StaleFixtureDrop`, `SimC010NoStrobeClear`,
  `TestAssertInvert`, `BssAliasRemove`,
  `BuilderWriteWrongPath`, `BuilderShaRegex39`,
  `PatchBound255`, `PatchShape60`, `PatchBuildverDrop`,
  `PatchMonthRange99`).

## A2-1352 slice (`bye_unit_chainboot`)

- **`bye_unit_chainboot` (`src/bye_unit_chainboot.rs`,
  ROCK-70)**: the A2-1294 `bye -u N` chain boot, exercised
  HOST-side by source analysis and simulation over
  SHA-256-pinned temp copies (`$A2_BYE_UNIT_TREE`, sibling
  `a2-1343` default):
  `os/maux/direct/kernel/0036-A2-1294-bye-unit-chainboot.patch`
  (`048d2c15…`), `scripts/check-bye-unit.py` (`c1e4af63…`),
  `scripts/check-bye-args.py` (`a735c48c…`), and
  `os/maux/a2boot/handoff.h` (`2849cbff…`). Checks pin the
  trampoline staging (`$42`→`$03E0`, `$59`→`$03E1`, unit→
  `$03E2`, in source order, only after the block-0 read
  succeeds), the kernel `PRC_BYE_UNIT` 1..8 validation
  (`cmp #9`) and `K_BYE_FINISH` default, `bye.s` CLI parsing
  (exact `-u`, ARGC 3, one digit 1..8 via `sbc #'1'`/`cmp #8`,
  second-digit rejection, bare/path unit 0), trampoline
  softswitch hygiene and CXROM guard, `jmp $0801`, the
  header/kernel/checker agreement on address, magic and max
  unit, stage-1 handoff consumption, and both checker
  scripts' assertion sets; simulations mirror the CLI parse
  and kernel validation under extracted constants.
  Signatures are `buc:header-constants`/`buc:handoff-order`/
  `buc:kernel-bound`/`buc:jmp-finish`/`buc:hygiene`/
  `buc:cxrom-guard`/`buc:cli-consts`/`buc:cli-second-digit`/
  `buc:header-max`/`buc:checker-unit`/`buc:checker-args`/
  `buc:cli-bound`/`buc:cli-parse`/`buc:kernel-sim`/`buc:pin`;
  twelve mutations kill (`Magic0Wrong`, `Magic1Wrong`,
  `HandoffAddrWrong`, `StageOrderSwap`, `KernelBound10`,
  `CliBound9`, `CliSecondDigitDrop`, `JmpTarget0800`,
  `Hygiene80StoreDrop`, `CheckerHandoffUnit2`,
  `ArgsInvalidDrop9`, `HeaderMax7`).

## A2-1359 slice (`spflash_kernel_root`)

- **`spflash_kernel_root` (`src/spflash_kernel_root.rs`,
  ROCK-71)**: the A2-1355 kernel SmartPort mounted-root
  `(slot, unit)` contract, host-compiled from the pinned
  a2-1355 tree (`$A2_SKR_TREE`, sibling `a2-1355` default):
  `apps/maux/spflash_core.h` (`499d8f12…`,
  `spflash_kernel_root_decode()`), `apps/maux/spflash.c`
  (`866b8469…`, rule-0 precedence branch extracted verbatim),
  `apps/maux/spflash_host_test.c` (`82ce2379…`),
  `os/maux/vfs/b59-patches/0017-A2-1355-statfs-root-slot-unit.patch`
  (`02a0c1c2…`, stamp lines extracted verbatim), and
  `sdk/maux/include/maux.h` (`5cf4e7a1…`). Pins the LE stamp
  `[slot 1..7, unit 1..8, 'S', 'P']` (`0x50530000 | unit<<8 |
  slot`), fail-closed decode (zero/corrupt/out-of-range words
  rejected, out-params untouched, NULL-safe), stamp-only-when-valid
  encoding, rule-0 precedence over the legacy A2-1337 chain
  (multi-unit slot 5 unit 4 and cloned A/B images), and the
  root-guard verdicts. Signatures are `skr:decode` /
  `skr:stamp` / `skr:precedence` / `skr:guard` /
  `skr:roundtrip` / `skr:decode-null` / `skr:pin`; fourteen
  mutations kill (`MagicS`, `MagicP`, `SlotHigh`, `SlotLow`,
  `UnitHigh`, `UnitLow`, `SwapOut`, `FailOpen`, `StampMagic`,
  `StampUnitShift`, `StampSlotRange`, `StampUnitRange`,
  `KernelVia`, `PrecedenceDrop`).

## A2-1364 slice (`cogsbench_math_framing`)

- **`cogsbench_math_framing` (`src/cogsbench_math_framing.rs`,
  ROCK-73)**: the A2-1362 CoGS throughput-benchmark pure-C core
  (`apps/maux/cogsbench_core.h` @ `10da67b4`, `c35341e7…`; host
  test `9843a560…`, guest tool `4c0b54b8…` under
  `$A2_COGSBENCH_TREE`, sibling `a2-1362` default), compiled on
  host from a temp copy and driven with parameterized probe ops
  over independent Rust models: 35 curated argv vectors (commands,
  host/port-first, `-n`/`-b`/`-r`, defaults 4/1/256/65536,
  1..100000 / 1..16777215 / 1..65535 bounds, wrapped-decimal and
  non-digit rejection, per-command rejections), 16-bit frame
  header lo/hi round-trips, TCP_PING reply decode (6-byte refusal,
  little-endian RTT, IP tail), min/avg/max (empty average, host
  sum wrap), `ticks*1000/60`, `bytes*60/(ticks*1024)` with the
  zero-tick guard and the 16 MiB / ~1M-tick clamps, `cb_utoa`
  over the full 64-bit argument space (12-digit accumulator, cap
  truncation, NUL) and `cb_kv`/`cb_kvs` (exact-cap boundary,
  off-unchanged on refusal). Signatures are
  `cb:parse`/`cb:frame`/`cb:tcpping`/`cb:stats`/`cb:kbps`/
  `cb:ticks`/`cb:utoa`/`cb:kv`/`cb:kvs`/`cb:driver_crash`/
  `cb:pin`; twenty-one mutations kill (`DecWrapSkip`,
  `DecNonDigit`, `PortUpperSkip`, `FifoDefault255`,
  `TcpDefault2`, `StreamDefaultDen`, `AllCountSkip`,
  `FrameHiLoSwap`, `TcppingLen6`, `TcppingRttEndian`,
  `StatsMinSwap`, `StatsAvgZero`, `Ticks1024`, `KbpsZeroOne`,
  `KbpsBytesClampLo`, `UtoaTruncOff`, `UtoaMsdOrder`,
  `KvFitOff`, `KvDigitOrder`, `KvsFitOff`, `KvsValOrder`).

## A2-1363 slice (`cogsctl_framing`)

- **`cogsctl_framing` (`src/cogsctl_framing.rs`, ROCK-71)**: the
  A2-1360 A2CoGS `/bin/cogsctl` wire framing, reply parsers and
  secret reader, exercised HOST-side against sha256-pinned temp
  copies from the read-only a2-1360 tree (`$A2_COGS_TREE`,
  sibling `a2-1360` default): `apps/maux/cogsctl_core.h`
  (`2f2cd7dd…`) compiled unchanged, the `wait_status`/`read_frame`/
  `flush_card`/`round_trip`/`parse_uint` functions extracted
  brace-verbatim from `apps/maux/cogsctl.c` (`f34d4e82…`) and
  driven against a simulated A2CoGS register/FIFO card, plus pins
  for `apps/maux/cogsctl_host_test.c` (`a639a577…`) and the driver
  `os/maux/direct/drv/cogs.s` (`4de95948…`). Checks pin the
  WIFI_SCAN record list (ssid_len 1..32, no overrun, count cap,
  stable strongest-first sort, duplicate names), the JOIN/SAVE
  request bounds (ssid 1..32, psk 0..63, buffer fit), the HASH
  `algo data_len(LE16) data` framing (0/4/300/2045 accepted, 2046
  refused, 16-bit header never truncated), NETINFO/CARD_INFO/
  TLS_INFO/TIME/LOCALTIME layouts (29-byte header, exact-fit
  6-byte link-layer tail, wired `ssid_len=0`, valid=0 strings,
  LE32 fields), 1904/1970 time conversion, RANDOM/`parse_uint`
  1..255 and 0..65535 bounds, the deferred-event skip (events
  `$93`/`$94`/`$96`/`$97` by length, reply `cmd | $80`, `$93`
  socket `$FF` refusal with the card code, pre-drain 200/post 250
  caps, RXMAX consumption, resync after a failed call) and
  `cogs_secret_read` (cut-not-split at `cap-1`, LF/CR termination,
  EOF -1, empty key). Signatures are `ccf:scan`/`ccf:join`/
  `ccf:hash`/`ccf:net`/`ccf:card`/`ccf:tls`/`ccf:time`/
  `ccf:fmt`/`ccf:secret`/`ccf:meter`/`ccf:parse`/`ccf:frame`/
  `ccf:pin`/`ccf:driver_crash`; 41 mutations kill
  (`ScanOverrun`, `ScanSsidZero`, `ScanSsid33`,
  `ScanSortReverse`, `ScanSortUnstable`, `ScanCountCap`,
  `JoinSsidMax`, `JoinPskMax`, `JoinCapOff`, `HashMax`,
  `HashCapOff`, `HashHiZero`, `TimeShort`, `LocalShort`,
  `NetSsidOverrun`, `NetSsid33`, `NetTailExact`, `CardShort`,
  `TlsValid`, `TlsPfxBound`, `FormatPre1970`, `FormatCap`,
  `SecretCap`, `SecretCr`, `SecretEof`, `RssiBars`, `MeterBars`,
  `ParseCap`, `FrameLenHi`, `FrameStoreHalf`, `ReplyOpMask`,
  `RefuseOp`, `RefuseBody`, `RefuseCode`, `SkipPre200`,
  `SkipPost250`, `TxLenHi`, `RoundTripNarrow`, `CleanReset`,
  `FlushSkip`, `ReadFramePartial`).

## A2-1367 slice (`cogs_timesync_rtc`)

- **`cogs_timesync_rtc` (`src/cogs_timesync_rtc.rs`, ROCK-74)**: the
  A2-1361 A2CoGS `timesync` pure-C clock core
  (`apps/maux/cogs_time.h` @ `a58964cf`, `8851a9a5…`; guest consumer
  `timesync.c` `68cff684…`, host test `lan_utils_host_test.c`
  `949722ad…` under `$A2_COGS_TIME_TREE`, sibling `a2-1361` default),
  compiled on host from a temp copy and driven with parameterized
  probe ops over independent Rust models: little-endian reads over the
  whole byte range, `[op][len_lo][len_hi][payload]` framing (the
  `> 2048` impossible-length rejection, the short-header and
  truncated-payload `read more` results, the advanced cursor), `TIME`
  (`$85`) four LE Unix seconds with the zero and `> 2100-01-01`
  validity gates, `PREFS` (`$86`) result byte + signed LE minutes with
  the ±960-minute (16 h) range rejection, `LOCALTIME` (`$8F`)
  valid:1/auto:1 with the 1904→1970 epoch conversion and timezone
  subtraction (boundary/underflow/overflow rejections), and
  `cogs_choose_time` precedence (`TIME` first → `LOCALTIME`+`PREFS` →
  the clean no-clock rejection, including absent/NULL sources).
  Signatures are
  `ct:le32`/`ct:frame`/`ct:time`/`ct:prefs`/`ct:local`/`ct:choose`/
  `ct:driver_crash`/`ct:pin`; twenty-five mutations kill
  (`Le32HiShift`, `FrameHdrGuard`, `FrameTruncOff`, `FramePosOff`,
  `FrameMaxAccept`, `FrameHiLoSwap`, `TimeLenShort`,
  `TimeZeroAccept`, `TimeMaxAccept`, `PrefsLenShort`,
  `PrefsResultSkip`, `PrefsSignOff`, `PrefsRangeLo`, `PrefsRangeHi`,
  `LocalValidSkip`, `LocalLenShort`, `LocalEpochOff`,
  `LocalEpochBump`, `LocalOffSignSwap`, `LocalNegOffSign`,
  `ChooseTimeInvert`, `ChooseLocalInvert`, `ChooseTzZero`,
  `ChooseNoClockAccept`, `ChooseOrderSwap`).

## A2-1369 slice (`a2hud_progress`)

- **`a2hud_progress` (`src/a2hud_progress.rs`, ROCK-72)**: the
  A2-1356 `576c3131` live-screen HUDs, exercised HOST-side under
  `a2emu65` against sha256-pinned artifacts from the read-only
  a2-1356 tree (`$A2_AHP_TREE`, sibling `a2-1356` default):
  `build/a2pxe/a2bench.res` (`34e13597…`, 12770 B) and
  `build/a2flash/a2flash.bin` (`5a3be65c…`, 3127 B), with source
  pins for `os/maux/a2pxe/bench.c` (`85a6d880…`),
  `os/maux/a2pxe/a2bench.h` (`fb0f04bc…`),
  `os/maux/a2flash/a2flash.s` (`4f9ceac6…`) and the A2-1356 host
  oracle `scripts/check-a2hud.py` (`ed659f41…`). A generated driver
  pokes the real globals, calls the real `status_line` (`$87E3`),
  the real spinner fragment (`$8B9E`, post-`tick()` body of
  `loop()`, with a temp-copy `RTS` at `$8BC8`) and the real
  `hud_format` (`$42F2`), and copies rows 6-9 / the per-tick cell
  sequence / the 26-byte `hudbuf` back for byte-exact comparison
  against an independent Rust model. Checks pin the status labels
  (`PING`/`INFO`/`PEEK`/`POKE`/`RUN $hhhh  A=$hh`/`OUTPUT`/
  `CHAIN`/`REBOOT`/`BOOT <unit>`/`-`), the `ok`/`refused` and
  `via UDP`/`via serial` suffixes, unpadded decimal and uppercase
  `hex16`, the 40-column row bounds (rows 6/9 untouched), the
  spinner cadence (`++spin_ctr & 15`) and frame selection
  (`-|[(spin_ctr >> 4) & 1]`) at `(cols-1, 7)`, and the flash line
  `FLASH U<c> <d5>/<d5> <p3>%` (unit digits/letters, five-digit
  zero padding, 0-total guard, 24-bit `written*100/blocks` with
  the 100% clamp, fixed 25-character width plus the terminator at
  `hudbuf+25`). Signatures are `bench-row6`/`bench-row7`/
  `bench-row8`/`bench-row9`, `spinner-cellseq`/`spinner-ctr`/
  `spinner-cx`/`spinner-cy`, `flash-prefix`/`flash-unit`/
  `flash-written`/`flash-blocks`/`flash-pct`/`flash-percent`/
  `flash-nul`/`flash-pin`; 35 mutations kill (`StatusCommands`,
  `StatusBadFrames`, `StatusRepeats`, `StatusOk`, `StatusRefused`,
  `StatusViaUdp`, `StatusViaSerial`, `StatusPing`, `StatusRunSpace`,
  `StatusBootSpace`, `StatusBootDigit`, `StatusHexAlpha`,
  `StatusDecFinal`, `StatusDecTable`, `StatusClearRow`,
  `SpinnerCadence`, `SpinnerFrame`, `SpinnerRow`, `SpinnerCol`,
  `SpinnerInc`, `FlashUnitDigit`, `FlashUnitAlpha`, `FlashUnitCmp`,
  `FlashDecPlaces`, `FlashDecPad`, `FlashPlaceDigits`,
  `FlashMulCount`, `FlashDivBits`, `FlashClamp`, `FlashZeroGuard`,
  `FlashSepSlash`, `FlashPercent`, `FlashDecTable`, `FlashNul`,
  `FlashLitU`). The real 25-character line terminates one byte past
  the 25-byte `hudbuf` (into `after`); the slice pins that actual
  byte image, so a later buffer-size fix that keeps the line
  identical stays green.

## A2-1371 slice (`cogs_drv_fifo`)

- **`cogs_drv_fifo` (`src/cogs_drv_fifo.rs`, ROCK-76)**: the A2-1360
  A2CoGS Slot 6 FIFO driver `os/maux/direct/drv/cogs.s` @ `19b3c69a`
  (`4de95948…`; register/frame contract `drv/cogs-abi.md` `6e22654b…`,
  vrEmu6502 host test `test/cogs_test.c` `685cce4d…` under
  `$A2_COGS_DRV_TREE`, sibling `a2-1360` default), pinned from source
  and driven as a host C transcription over a deterministic mock card
  (latched RXHI, TX room, SYNC) checked line-for-line against
  independent Rust models: the `$C080 + slot*16` register map with the
  `patch_io` `$80` base and `+$A` SYNC, the `$0200..$C000` main-memory
  buffer bound with the end carry, the `<= 2048` command length gate,
  and the transaction state machine — `$40` TX_READY before a frame and
  each page, `[op][len_lo][len_hi][payload]` order, `$80` RX_AVAIL with
  RXLO latching RXHI and the 256-try availability loop, `min(rlen,
  cap)` store plus the dropped remainder, `R_TRUNC`, the 255-frame
  event bound, `ERROR` socket `$FF` as `R_CARD` with the socket/code
  consumed and the rest discarded, the wait-budget timeout that sets
  `dirty`, and the CONTROL `$08`/`$04` + SYNC resynchronize that the
  entry gate clears but the manual resynchronize operation does not.
  Signatures are `cdf:patch`/`cdf:bounds`/`cdf:len`/`cdf:entry`/
  `cdf:absent`/`cdf:card`/`cdf:trunc`/`cdf:timeout`/`cdf:ghost`/
  `cdf:frame`/`cdf:driver_crash`/`cdf:pin`; twenty-eight mutations kill
  (`PioBaseLow`, `PioSyncOff`, `TxFrameMask`, `TxPageMask`,
  `RxWaitMask`, `LenHiLoSwap`, `HeaderLenLoHi`, `BoundLow0100`,
  `BoundHighC100`, `BoundCarryOff`, `LenGate2049`, `SplitStoreMax`,
  `SplitNoDrop`, `AvailNoClamp`, `AvailHiFirst`, `TimeoutKeepsClean`,
  `TxFullAsTimeout`, `ErrorFfAsEvent`, `ErrorRlenKeeps`,
  `EventBound254`, `ResyncCtrlMissing`, `ResyncNoClear`,
  `ResyncDeadAccept`, `PingExpectC0`, `BadopAccepts5`,
  `AbsentIgnored`, `TruncMissed`, `StatusAlwaysReady`).

## A2-1375 slice (`lsslot_hw_ids`)

- **`lsslot_hw_ids` (`src/lsslot_hw_ids.rs`, ROCK-77)**: the A2-1373
  `/bin/lsslot` read-only hardware identification invariants. The
  **A2CoGS** presence test is `cogs.drv`'s -- ID `$A2` at `+5`, VERSION at
  `+6`, STATUS at `+1`, eight samples, a VERSION that stays put, and a
  VERSION/STATUS that are not the floating-bus values -- and the probe's
  bus discipline is read from the production text: exactly the 21
  `$C080 + slot*16 + {1,5,6}` arms, each an absolute single-cycle `lda`
  through `php`/`plp`, never DATA (`+0`, a FIFO whose read pops a byte),
  never CONTROL (`+4`), and no store cycle anywhere. The **A2Pico2** is a
  SmartPort ROM page whose CRC-16/CCITT-FALSE is `$B67E` (solved with the
  same deterministic last-two-bytes search the A2-1373 host test uses) or
  one carrying an `A2Pico`/`A2retro` tag at any offset, case-sensitive and
  whole-tag; the bench softSP page is a different card and a near miss is
  not it. The **aux RAM** summary is `SYS_KSTAT` `banks_total` x 64 KiB --
  0 unknown, 1 stock, 2..63 expanded, 64+ `RamWorks-compatible` -- never a
  `$C073` probe, and the aux line's emit sequence is pinned as source text.
  The harness host-compiles the pinned `lsslot_core.h` verbatim
  (`$A2_LHI_TREE`, sibling `a2-1373` default; header sha256 `b4e2f270...`
  pinned) against deterministic sample arrays and xorshift32 ROM pages; the
  independent Rust model re-implements the decision, the tags, the
  overlapping SoftSP scan and a bitwise CRC-16. Checks are `cogs`/`page`/
  `aux`/`probe`/`format`/`pin`/`replay`; twenty-six mutations kill
  (`CogsIgnoresId`, `CogsAcceptsFfStatus`, `CogsAcceptsZeroVersion`,
  `CogsAcceptsIdVersion`, `CogsVersionMoves`, `CogsOneSampleOk`,
  `CogsEmptyOk`, `A2picoWrongCrc`, `A2picoTagCaseFold`,
  `A2picoTagPartial`, `A2picoCrcInit`, `A2picoOnlyCrc`,
  `SoftspNoOverlapReset`, `AuxKib32`, `AuxKindBoundary`, `AuxKindStock`,
  `ProbeDataRead`, `ProbeControlRead`, `ProbeIndexed`, `ProbeStore`,
  `ProbeGateDropInternal`, `A2picoGateIgnoresCogs`, `FmtPluralBroken`,
  `FmtUnitBroken`, `FmtZeroUnknown`, `FmtDropsKib`).

## A2-1380 slice (`maux_resolve_route`)

- **`maux_resolve_route` (`src/maux_resolve_route.rs`, ROCK-72)**: the
  A2-1374 `2fe464ba` shared Linux-style resolver and route table, pinned
  read-only from the sibling a2-1374 tree (`$A2_MRR_TREE`, sibling
  `a2-1374` default, fail-closed on drift). A generated case copies the
  sha256-pinned header closure -- `sdk/maux/include/route_core.h`
  (`7fb4cb43…`), `sdk/maux/include/resolve_core.h` (`f06d458d…`),
  `sdk/maux/include/ipv4_text.h` (`723e327e…`),
  `os/maux/netd/ipv4_core.h` (`6dc1a6fe…`),
  `os/maux/netd/dns_core.h` (`462d77a7…`) and `os/maux/netd/vjhc.h`
  (`155885dd…`) -- into a temp dir, compiles it with host
  `gcc -std=gnu99 -O1 -Wall -Wextra -Werror`, and drives the real `rt_*` /
  `rc_*` / `dns_*` functions through a transcript protocol. An
  independent Rust model reimplements every pinned routine and compares
  line-by-line: `rt_parse` (CIDR/netmask/metric/via/src, host-bit
  masking, malformed-line rejection), `rt_lookup` (longest-prefix match,
  lower metric wins a prefix tie, file order wins an exact tie,
  interface eligibility and the single-chip fallback gated to exactly
  one chip), `rt_sl0_routes` (`netd.conf` synthesis),
  `rt_ifaces_from_dmesg` slot tags, `rt_format_table`/`rt_format_get`
  text and bounds; `rc_hosts_lookup` (comments, aliases,
  case-insensitive whole fields, CRLF, caps and over-long-token skips),
  `rc_resolv_parse` (first `nameserver` wins, later lines validated,
  `search` caps), `rc_candidates`/`rc_candidate` assembly,
  `rc_dns_build_a` byte-identical to `dns_build_query` for valid names,
  and `rc_dns_first_a` (compressed-name A reply accepted; wrong id/name,
  NXDOMAIN, TC, no-question, truncated and malformed packets rejected).
  The retained A2-1374 binaries are pinned by SHA-256 --
  `build/bin/maux-llvm/route.bin` (`6ff79b66…`, 27,586 B) and
  `host.bin` (`76cb7b2d…`, 21,210 B) -- together with 16 linked-symbol
  machine-code slices (`rt_parse` `$44F7`, `rt_lookup` `$5696`,
  `rt_format_table` `$2521`, `rt_format_get` `$2882`,
  `rt_sl0_routes` `$4C54`, `rt_ifaces_from_dmesg` `$42E7`,
  `maux_route_table` `$441F`, `maux_route_pick` `$55D4`,
  `maux_ifaces_up` `$41BF`; `resolve_list` `$144B`, `chip_dns` `$1E48`,
  `rc_resolv_parse` `$241B`, `read_file` `$2374`, `rc_dns_first_a`
  `$2BA4`, `rc_dns_build_a` `$2985`, `rc_hosts_lookup` `$3354`; offset =
  VMA - `$0800`) and the two A2-1374 flat-gcc host oracles
  `sdk/maux/common/route_host_test.c` (`bf98980d…`, 93 checks) and
  `resolve_host_test.c` (`d890fad4…`, 111 checks). Signatures are
  `mrr:<input kind>` (`0` parse, `1` lookup, `2` table, `3` get, `4`
  sl0, `5` dmesg, `6` hosts, `7` resolv, `8` candidate, `9`/`10` build,
  `11` reply); 34 mutations kill (`MaskShift`, `MaskContig`,
  `MetricInverted`, `FallbackBoth`, `EligibleOff`, `PrefixRange`,
  `MaskContigParse`, `HostMask`, `UnknownKeyword`, `UnknownIface`,
  `DmesgSlot`, `Sl0Metric`, `Sl0Mask`, `Sl0Gw`, `TableFlags`,
  `TableMetric`, `GetVia`, `GetSrc`, `EqCiFold`, `TokOver`,
  `TokCrDelim`, `ResolvLastNs`, `ResolvSearchCap`, `BuildId`, `BuildQd`,
  `BuildLabel`, `BuildTrail`, `FirstId`, `FirstRcode`, `FirstTc`,
  `FirstQd`, `FirstQname`, `FirstRdlen`, `Candidate`) and the witness
  bundle stays `-Werror`-clean in a temp copy; the pinned bytes are
  never touched.

## Pin index (artifact SHA-256 prefix -> owning slices)

Shared DUT artifacts pinned by more than one slice. Update this
table in the same commit whenever a slice's pin constants change;
`scripts/fold-rock-slice.py` does not maintain it automatically
(fold runs print `pin hint:` rows for missing slice constants and
`--pin <slice>` verifies the table afterwards).

| Artifact (short SHA-256) | Owning slices |
|---|---|
| `stage1.S` `1cc6bd11` | `bye_unit_handoff` (50), `bye_root_handoff` (53), `a2boot_auto_select` (56) |
| `handoff.h` `44c7a1ae` | `bye_unit_handoff` (50; a2-1294 revision) |
| `handoff.h` `2849cbff` | `bye_root_handoff` (53), `a2boot_auto_select` (56; folded revision), `bye_unit_chainboot` (65) |
| `ser.s` applied `96569cd2` | `ssc_hold_tx_dirty` (54) |
| `main.c` `ad30b98e` | `a2boot_auto_select` (56), `a2boot_c010_uname` (59) |
| `uname.s` `08bbc148` | `a2boot_c010_uname` (59) |
| `spflash_core.h` `8e32350c` | `spflash_direct_root` (62; a2-1337 revision) |
| `spflash.c` `dc10753e` | `spflash_direct_root` (62) |
| `ksock.h` `5731c938` | `ksock_udp_reply` (57), `ksock_udp_mailbox` (58) |
| `w5100.s` `3f75353c` | `ksock_udp_reply` (57), `ksock_udp_mailbox` (58) |
| `w5100-abi.md` `52df11ce` | `ksock_udp_mailbox` (58) |
| `sock-abi.md` `16bfbc0a` | `ksock_udp_mailbox` (58) |
| `msh.c` `3bb6a812` | `msh_line_edit` (60) |
| `userdb_core.h` `22f386de` | `userdb_core` (61) |
| `userdb_host_test.c` `904d5659` | `userdb_core` (61) |
| `pwdb.h` `ceef63d6` | `pwdb_pwhash` (47), `userdb_core` (61) |
| `pwhash.h` `700fbc67` | `pwdb_pwhash` (47), `userdb_core` (61) |
| `maux.h` (host test shim) `cfe7d29f` | `userdb_core` (61) |
| `bench_crt.S` `121d3bc2` | `a2bench_by_handoff` (63) |
| `a2bench.h` `9112d059` | `a2bench_boot` (52), `a2bench_by_handoff` (63) |
| `check-a2bench.py` `9fcee92e` | `a2bench_by_handoff` (63) |
| `bench.c` `5abae397` | `a2bench_boot` (52), `a2bench_by_handoff` (63) |
| `a2boot/main.c` `480fcc00` | `a2boot_c010_release` (64) |
| `a2boot/test/sim.c` `f34af4f7` | `a2boot_c010_release` (64) |
| `test-a2boot.sh` `7e61a28f` | `a2boot_c010_release` (64) |
| `build-direct-workstation-image.sh` `e6045be8` | `a2boot_c010_release` (64) |
| `0031-A2-1335-uname-release-stamp.patch` `7d40b368` | `a2boot_c010_release` (64) |
| `stage2.ld` `91ce9fa2` | `a2boot_c010_release` (64) |
| `a2boot.h` `d33c8e86` | `a2boot_c010_release` (64) |
| `0036-A2-1294-bye-unit-chainboot.patch` `048d2c15` | `bye_unit_chainboot` (65) |
| `check-bye-unit.py` `c1e4af63` | `bye_unit_chainboot` (65) |
| `check-bye-args.py` `a735c48c` | `bye_unit_chainboot` (65) |
| `spflash_core.h` `499d8f12` | `spflash_kernel_root` (66; a2-1355 revision) |
| `spflash.c` `866b8469` | `spflash_kernel_root` (66) |
| `spflash_host_test.c` `82ce2379` | `spflash_kernel_root` (66) |
| `0017-A2-1355-statfs-root-slot-unit.patch` `02a0c1c2` | `spflash_kernel_root` (66) |
| `maux.h` `5cf4e7a1` | `spflash_kernel_root` (66) |
| `cogsbench_core.h` `c35341e7` | `cogsbench_math_framing` (67) |
| `cogsbench_host_test.c` `9843a560` | `cogsbench_math_framing` (67) |
| `cogsbench.c` `4c0b54b8` | `cogsbench_math_framing` (67) |
| `cogsctl_core.h` `2f2cd7dd` | `cogsctl_framing` (68) |
| `cogsctl.c` `f34d4e82` | `cogsctl_framing` (68) |
| `cogsctl_host_test.c` `a639a577` | `cogsctl_framing` (68) |
| `cogs.s` `4de95948` | `cogsctl_framing` (68), `cogs_drv_fifo` (71) |
| `cogs_time.h` `8851a9a5` | `cogs_timesync_rtc` (69) |
| `timesync.c` `68cff684` | `cogs_timesync_rtc` (69) |
| `lan_utils_host_test.c` `949722ad` | `cogs_timesync_rtc` (69) |
| `bench.c` `85a6d880` | `a2hud_progress` (70) |
| `a2bench.h` `fb0f04bc` | `a2hud_progress` (70) |
| `a2flash.s` `4f9ceac6` | `a2hud_progress` (70) |
| `check-a2hud.py` `ed659f41` | `a2hud_progress` (70) |
| `a2bench.res` `34e13597` | `a2hud_progress` (70) |
| `a2flash.bin` `5a3be65c` | `a2hud_progress` (70) |
| `a2bench.res` status-line slice `8ecd1e36` | `a2hud_progress` (70) |
| `a2bench.res` spinner slice `21ccd9e8` | `a2hud_progress` (70) |
| `a2flash.bin` hud_format slice `91c509d8` | `a2hud_progress` (70) |
| `a2flash.bin` hudbuf image `659d36ca` | `a2hud_progress` (70) |
| `cogs_test.c` `685cce4d` | `cogs_drv_fifo` (71) |
| `cogs-abi.md` `6e22654b` | `cogs_drv_fifo` (71) |
| `lsslot_core.h` `b4e2f270` | `lsslot_hw_ids` (72) |
| `lsslot.c` `83ae1526` | `lsslot_hw_ids` (72) |
| `lsslot_host_test.c` `8867dc84` | `lsslot_hw_ids` (72) |
| `check-lsslot-cogs-io.py` `cbcb838a` | `lsslot_hw_ids` (72) |
| `check-lsslot-rom.py` `f4de6824` | `lsslot_hw_ids` (72) |
| `route_core.h` `7fb4cb43` | `maux_resolve_route` (73) |
| `resolve_core.h` `f06d458d` | `maux_resolve_route` (73) |
| `ipv4_text.h` `723e327e` | `maux_resolve_route` (73) |
| `ipv4_core.h` `6dc1a6fe` | `maux_resolve_route` (73) |
| `dns_core.h` `462d77a7` | `maux_resolve_route` (73) |
| `vjhc.h` `155885dd` | `maux_resolve_route` (73) |
| `route_host_test.c` `bf98980d` | `maux_resolve_route` (73) |
| `resolve_host_test.c` `d890fad4` | `maux_resolve_route` (73) |
| `route.bin` `6ff79b66` | `maux_resolve_route` (73) |
| `host.bin` `76cb7b2d` | `maux_resolve_route` (73) |

## A2-1394 slice (`cogs_async_fetch`, ROCK-74)

- **`cogs_async_fetch` (`src/cogs_async_fetch.rs`)**: pins the A2-1390
  (`a8b7025b`) owned async CoGS FIFO service and `cogsfetch --json` framing
  by compiling the pinned `cogs_async.c` + `cogsfetch_core.h` verbatim
  against a scripted transport and comparing every transcript line with
  independent Rust models: the `COGS_AQ_FRAME_MAX=1040` submit gate and
  poll clamp, single-owner EBUSY rules (second open/submit, raw write while
  busy), DATA `$91` streaming, HTTP_DONE `$95` completion, ERROR `$93`
  card-code extraction, deadline-at-equality timeout, skipped-event
  counting, the HTTP/JSON_GET builders and accumulator, the
  DATA/HTTP_DONE/ERROR parsers, and the HASH one-shot helpers. 24 targeted
  mutations of temp copies of the pinned sources must all be killed.
| `cogs_async.c` `192876a3` | `cogs_async_fetch` (74) |
| `cogs.h` `8aa5df4e` | `cogs_async_fetch` (74) |
| `cogsfetch_core.h` `0e57867e` | `cogs_async_fetch` (74) |
| `cogsfetch.c` `3f6aae29` | `cogs_async_fetch` (74) |

## A2-1401 slice (`cogs_offload_callers`, ROCK-75)

- **`cogs_offload_callers` (`src/cogs_offload_callers.rs`)**: pins the
  A2-1397 (`2de16cab`) Step B CoGS offload callers: `httpget https://`
  scheme dispatch (card STREAM|HDRS path vs plain `lan_parse_url`, never
  a silent downgrade), host/port/path boundaries, RESOLVE `$0B`
  build/parse gates and result-to-errno mapping, RANDOM `$31` count
  bounds, short-reply rejection, worthwhile decisions, and 255-byte
  chunking. Framing sources compile verbatim from the pinned tree;
  LLVM-MOS-only glue (`httpget.c`, `random.c`, `resolve_cogs.c`,
  `cogs_open.c`) is pinned by SHA-256 and mirrored. 23 targeted
  mutations of temp copies must all be killed.
| `cogs_async.c` `91b213a6` | `cogs_offload_callers` (75) |
| `cogs.h` `df522f56` | `cogs_offload_callers` (75) |
| `lanfmt.h` `9c5d189b` | `cogs_offload_callers` (75) |
| `httpget.c` `0230718a` | `cogs_offload_callers` (75) |
| `random.c` `698f385b` | `cogs_offload_callers` (75) |
| `resolve_cogs.c` `3e20f267` | `cogs_offload_callers` (75) |
| `cogs_open.c` `4fe27a49` | `cogs_offload_callers` (75) |

## A2-1405 slice (`pty_a2xterm_poll`, ROCK-76)

- **`pty_a2xterm_poll` (`src/pty_a2xterm_poll.rs`)**: pins the A2-1399
  (`73f72c64`) tickless a2xterm-over-PTY fix: `net_poll_fd()` returns the
  kernel fd only for a live chip connection and `-1` otherwise (never
  conflating handle 0 with fd 0); the extracted a2xterm loop head polls
  PTY master + net fd with deadline 0 under the `nfd>=0 && nfd<8` guard;
  loop-exit decisions (poll error/EOF/disconnect/event paths); PTY
  slave-write -> master POLLIN semantics; `POLL_INIT`/`PRC_POLL` fixture
  and `kernel-island` stamp pins. `net_poll_fd` and the loop head are
  extracted brace-verbatim from pinned sources at build time; mutations
  are needle-derived across the pinned files. 11 mutations, all killed.
| `net.c` `f164d0f3` | `pty_a2xterm_poll` (76) |
| `net.h` `8a01b29f` | `pty_a2xterm_poll` (76) |
| `a2xterm.c` `6c89660c` | `pty_a2xterm_poll` (76) |
| `check-direct-pty.py` `a3534b1c` | `pty_a2xterm_poll` (76) |
| `build-direct-minix-image.sh` `d5a4d656` | `pty_a2xterm_poll` (76) |

## A2-1408 slice (`cogs_hash_pkg_manifest`, ROCK-77)

- **`cogs_hash_pkg_manifest` (`src/cogs_hash_pkg_manifest.rs`)**: pins the
  A2-1406 (`598c9dd3`) HASH-offer policy: `COGS_HASH_AQ_MAX` (1037) is the
  binding cap (not the card FIFO's 2045), `cogs_aq_hash_once` returns the
  card digest identical to software SHA-256 or falls back on open
  failure/ERROR/timeout/short reply while always closing the session and
  calling the idle hook between empty polls; pkg legacy 5-field manifest
  lines parse with an empty digest and verify by size alone while
  6-field lines pin the 64-char digest gate and `pkg_cogs_fits` 1..=1037
  offer; `test-lan-utils.sh` is HOST-only unless `--emu`. Framing
  compiles from pinned sources, pkg parts are extracted brace-verbatim,
  mutations are needle-derived. 11 mutations, all killed.
| `cogs_async.c` `b4f0d9da` | `cogs_hash_pkg_manifest` (77) |
| `cogs.h` `ca9980bf` | `cogs_hash_pkg_manifest` (77) |
| `pkg.c` `ffcbd30b` | `cogs_hash_pkg_manifest` (77) |
| `test-lan-utils.sh` `6fef3eeb` | `cogs_hash_pkg_manifest` (77) |
| `0008-sha256sum-…patch` `4bb6b30e` | `cogs_hash_pkg_manifest` (77) |

## Harness hardening (A2-1419)

Sibling-worktree source pins (`caf_tree`, `co_tree`, `hp_tree`,
`pt_tree`) now share `pin_tree::resolve_pinned_tree`: candidate
worktrees first (SHA-verified), then materialization from the pinned
git object (`git cat-file`) when the sibling has folded away. The
campaign manifest checker gained `--compare A B`, which gates both
manifests and compares them after stripping wall-clock fields and
`rustc_version` (still recorded raw).

## A2-1420 slice (`ls_shellsort_readdir`, ROCK-78)

- **`ls_shellsort_readdir` (`src/ls_shellsort_readdir.rs`)**: pins the
  A2-1388 (`ce3d199b`) Bank-59 names-only readdir fast path
  (`mx_readdir_names` extracted brace-verbatim from pinned
  `minix_ro.c`: one zone pass, sparse holes and `ino==0` skipped,
  30-byte name bound, size-clamped trailing slot, callback early
  stop) and the `ls` Shellsort (`0033`): gap `n/2` halving with an
  unsigned `SORTLIM` inner bound (no 128-cap) and ENTCMP ties made
  total by original-index ascending, reproducing stable insertion
  order under plain/`-r`/`-t`/`-t -r`. The Shellsort output order
  must equal a stable-sort parity oracle; compare/shift counters
  pin the algorithm shape. Tree resolved via
  `pin_tree::resolve_pinned_tree` (git-object fallback).
  10 mutations, all killed.
| `minix_ro.c` `9da82a44` | `ls_shellsort_readdir` (78) |
| `minix_ro.h` `dd352f40` | `ls_shellsort_readdir` (78) |
| `0033-…patch` `2db11614` | `ls_shellsort_readdir` (78) |

## A2-1439 slice (`cogs_phasec_stepb_contract`, ROCK-81)

- **`cogs_phasec_stepb_contract` (`src/cogs_phasec_stepb_contract.rs`)**:
  pins the A2-1429 (`e12f1f9e`) unified Step B six-caller contract
  HOST-side. The pinned `scripts/bench-cogs-phase-c.py` is imported
  under `python3` and its real `summarize_step_b()`/`summarize()` are
  driven with crafted records: all six callers
  (`cogsfetch`/`httpget`/`sha256sum`/`rand`/`timesync`/`host`)
  required when `--step-b` is active, `fallback` with a non-zero rc
  accepted and rc 0 rejected, `ok` with rc != 0 rejected, missing /
  unknown / rc-less / bad-status step_b records rejected, plain Phase C
  runs optional. The pinned
  `scripts/build-direct-workstation-image.sh` (`CLASSIC`) and
  `scripts/build-playground-card.sh` (`TOOLS`, sourced by the image
  script) must list all six callers between them (the check that would
  have caught the missing `/bin/sha256sum` found by A2-1429), and the
  pinned `scripts/test-cogs-callers.py` must build its needle lists
  with `needles.append(...)`. Tree resolved via
  `pin_tree::resolve_pinned_tree` (git-object fallback). 7 mutations,
  all killed.

## A2-1445 slice (`bench_cmd_audit_contract`, ROCK-82)

- **`bench_cmd_audit_contract` (`src/bench_cmd_audit_contract.rs`)**:
  pins the A2-1432 (`0524a1ec`) `scripts/bench-cmd-audit.py` physical
  bench `/bin` audit runner HOST-side. The pinned runner is materialized
  through `pin_tree` (git-object fallback: the A2-1432 worktree is
  pruned and the file is not in this branch's tree) and driven under
  `python3 -I -B` against synthetic mock fixtures: classification
  (`clean`, `missing-help`, `broken-flag`, `stubbed`, `timeout`),
  destructive allowlist skip without a probe, inherited-only entries
  outside the in-tree manifest, per-verdict counts /
  missing-on-target / inherited-only accounting, the no-default-
  transport and serial-device guards (never `/dev/ttyUSB0` without
  `--allow-physical`), non-zero exits for missing arguments and
  malformed fixtures, required JSON keys with sorted keys, and
  byte-identical JSON+Markdown reruns. 8 mutations, all killed.
- **Supporting fix (ROCK-80 `cogs_resolve_fallthrough`)**: the pinned
  A2-1424 file list now carries the full include closure
  (`kstat.h`/`ksock.h`/`maux.h`/`net.h`/`resolve_core.h`/`ipv4_text.h`
  and `os/maux/netd/{dns_core,ipv4_core,vjhc}.h`), so the
  git-object fallback tree still compiles standalone after the
  `a2-1424` sibling worktree is pruned.

## Harness hardening (A2-1453)

`pin_tree` gains an env-gated forced git-object fallback:
`A2_EPHYRA_FORCE_GIT_FALLBACK=1` (truthy `1`/`true`/`TRUE`/`yes`) makes
`resolve_pinned_tree`/`resolve_with` bypass the env override, sibling
worktrees and the repo root entirely and materialize strictly from the
pinned git objects, so a slice whose pin list is incomplete fails loudly
instead of silently reading an unpruned sibling checkout.
`tests/pin_tree_forced_fallback_slice.rs` resolves every pinned slice
(bench/ca/caf/hp/co/ps/rf/ct/ls/pt) this way and verifies all pins; the
`pin_tree` unit tests cover explicit-force candidate bypass and the flag
spellings. All 82 slices pass `campaign --smoke` with the switch on.

## A2-1459 slice (`vfs_mount_fallback`, ROCK-83)

- **`vfs_mount_fallback` (`src/vfs_mount_fallback.rs`)**: pins the
  A2-1412 (`68fcbb96`) Bank-59 VFS mount routing: the fixed-point
  lookup and exact-point rule from `os/maux/direct/mount_core.h` plus
  the `path_enter()` body extracted brace-verbatim from
  `os/maux/direct/pdos.c` are compiled into a host driver and driven
  over `/`, `/bin/...`, `/mnt`, `/mnt/`, `/mnt/x`, `/mntx`, `/mnt2`,
  `/home`, `/home/`, `/home/apple`, `/homes`, `/homemade`, `/MNT`,
  nested paths and a relative path, with the /mnt and /home slots
  mounted or not. Every `(route slot, rc, exact point, final path)` is
  compared against an independent Rust model: component boundaries are
  never prefix matches, a relative path is `E_NOTFOUND` and keeps its
  bytes, mounted points strip the prefix (`/mnt`/`/home` become `/`),
  and an unmounted fixed point falls back to the root with the full
  path kept (the A2-1412 `skip` reset). 8 mutations, all killed.

## A2-1462 slice (`verbose_boot_rc_conf`, ROCK-84)

- **`verbose_boot_rc_conf` (`src/verbose_boot_rc_conf.rs`)**: pins the
  A2-1385 (`4ffeadc7`) verbose-boot contract. The real
  `apps/maux/rc_conf.h` parser is compiled into a host driver and fed
  crafted `/etc/rc.conf` texts (`BOOT_VERBOSE` YES/NO/1/0/true/false/
  on/off, case-insensitive keys, whitespace and tabs, quoted values,
  inline and full-line comments, unknown keys, missing '=', malformed
  bools, unbalanced/mixed quotes, CRLF, last-key-wins, the 160-byte
  line limit, the off-by-default field), and `publish_root_line()` is
  extracted brace-verbatim from the pinned `pdos.c` to pin the
  `PD_MOUNT` metadata packing (s_ninodes u16 LE at parms+6, arg[4]/arg[5]
  VFS/tmpfs banks at parms+8, clean flag at parms+10). 12 mutations
  (`Rc*` on `rc_conf.h`, `Svc*` on `pdos.c`), all killed.

## A2-1464 slice (`a2xterm_mock_x11_spans`, ROCK-85)

- **`a2xterm_mock_x11_spans` (`src/a2xterm_mock_x11_spans.rs`)**: pins
  the A2-1428 (`776ec092`) `scripts/a2xterm-mock-x11.py`. The pinned
  mock's real `Mock.row()`/`Mock.serve()` run under `python3 -I -B`
  against synthetic X11 request streams: multi-span `ImageText8` ops at
  `(x, y)` assemble into an 80-column row (`col = x/8`, `col+i` clamped,
  later spans overwrite earlier ones, out-of-order spans and row
  `y/cell_h`), the exit trigger fires only when the **assembled** row
  contains `expect` (either draw order, any cell row, exactly once), an
  incomplete marker never fires, and `serve()` always finalizes when the
  request stream ends. Every observable is compared with the independent
  Rust model. 7 mutations (`Xm*`), all killed.

## A2-1472 slice (`ansi_color_remote`, ROCK-86)

- **`ansi_color_remote` (`src/ansi_color_remote.rs`)**: pins the
  A2-1470 (`1cc69b53`) `P2-ANSI-COLOR-REMOTE` contract. The pinned
  `a2xterm_core.h` SGR parser and `color_gate.h` helpers run in a
  host-compiled C driver: 8-color SGR (0 reset, 1/22 bold, 30..37/39
  fg, 40..47/49 bg, combined, empty `ESC[m`, unknown codes consumed,
  packed per-cell attrs + bold bitset, default pen untouched),
  `--color[=auto|always|never]` gating (auto = tty + ANSI/VT100/xterm
  TERM + no `NO_COLOR`; always wins; never off; invalid parses to
  -1), and the pinned mock X11 server's AllocColor (op 84) reply
  against the `x11_alloc_color` contract. Every observable is
  compared with the independent Rust model. 8 mutations (`Anc*`),
  all killed.

## A2-1475 slice (`top_coproc_panel`, ROCK-87)

- **`top_coproc_panel` (`src/top_coproc_panel.rs`)**: pins the
  A2-1469 (`b898d6da`) `top -c` coprocessor panel. The pinned
  `top_core.h` formatters and STATUS parser run in a host C driver
  (HW caps bitmask names incl. unknown-bits `+XX`, slot publication
  with `c%02x` fallback, mem/timer/net rows with NULL-map fallbacks
  and clamps, CoGS absent/busy/timeout/card-error/unavailable/OK
  rows, the detail row incl. negative temperature, and the 9/11/17
  byte parse shapes), and the real `top.c` runs under
  `top_host_stub.c` for the present/absent/busy/timeout/noop3
  scenarios plus batch-without-panel and usage. The `-c` flag, the
  absent-card fallback (op-3 map proves no CoGS, bus untouched),
  the LC-overlay `hw_cogs_row` dispatch, the `x` toggle anchor and
  the 80-column bound are all pinned. Every observable is compared
  with the independent Rust model. 9 mutations (`Tpc*`), all killed.

## A2-1476 slice (`wozix_ssh_bridge`, ROCK-88)

- **`wozix_ssh_bridge` (`src/wozix_ssh_bridge.rs`)**: pins the
  A2-1471 (`1a64ab34`) Stage-1 SSH PTY bridge. The pinned
  `wozix-ssh-bridge.py` runs under `python3 -I -B` against the
  independent Rust model: the `--require-ssh-auth` publickey gate
  (`$SSH_USER_AUTH` proof, password-only refused), the
  private-target / `--bind` guard (loopback/RFC1918/link-local only
  unless `--allow-public`; public refused with exit 4), the
  `--max-sessions` exclusive-create slot cap with dead-pid reclaim
  and clean release (exit 3 when full), NAWS announce/resize
  framing with 0..=0xFFFF clamping, structured JSON audit records,
  and the `strip_iac`/`translate_lf` byte transforms. The sshd
  example's publickey-only anchors are checked on every build copy.
  8 mutations (`Wsb*`), all killed.

## A2-1479 slice (`crtblank_screensaver`, ROCK-89)

- **`crtblank_screensaver` (`src/crtblank_screensaver.rs`)**: pins
  the A2-1468 (`a1af1576`) `/bin/crtblank`. The pinned
  `crtblank_core.h` runs in a host C driver against the independent
  Rust model: `cb_parse_seconds`/`cb_parse` (timeout 1..86400 with
  overflow guard, `-h`→-2, `-n`, `-m/-c` flags, `-t`/`--timeout=N`,
  unknown→-1, default 300), the bounded bouncing mover (width
  clamped to cols, wraps at cols-width/rows, 80x24/40x24/degenerate
  and full cycles), the clear/MouseText-glyph/cursor-move/clock
  byte sequences with small-buffer refusal, and the `now +
  timeout*60` idle deadline. The tick-slept `maux_poll` wait, the
  frame cadence and the clear+home restore in `crtblank.c` are
  anchor-checked on every build copy. 8 mutations (`Crt*`), all
  killed.

## A2-1483 slice (`lsslot_cleanroom_sigs`, ROCK-90)

- **`lsslot_cleanroom_sigs` (`src/lsslot_cleanroom_sigs.rs`)**: pins
  the A2-1477 (`e53124c1`) clean-room `slot_sig.h` registry. The
  pinned `slot_sig.h`/`lsslot_core.h`/`top_core.h` run in a host C
  driver against the independent Rust model: Tech Note #8 generic
  firmware IDs ($Cn05=$38 family: SSC/mouse/printer/Pascal) and the
  ProDOS block family ($Cn07 $00/$03 SmartPort, $3C Disk II), the
  softSP tag scan, A2CoGS sample validation, lsslot label
  precedence (CoGS > W5100 > Mockingboard > ROM class) and probe
  gates (`lss_wants_via` discipline: never write a recognised ROM
  or the slot-3 internal ROM), CRC-16/CCITT + A2Pico2 tag
  recognition, DS1216E BCD validation (24 h/12 h), and the `top -c`
  compact names. 8 mutations (`Lsc*`), all killed.

## A2-1487 slice (`crtblank_color_gate`, ROCK-91)

- **`crtblank_color_gate` (`src/crtblank_color_gate.rs`)**: pins
  the `5d30ffb9` fold of A2-1468 `/bin/crtblank` and A2-1470
  `color_gate.h`. One host C driver includes both pinned headers:
  the crtblank saver state machine (idle deadline
  `now + timeout*60`, tick-slept `maux_poll` wake on key/signal,
  frame cadence `next + CB_FRAME_TICKS`, drew-gated clear+home
  restore, immediate "awake" message, exit rule
  `cb_stop ? 0 : rc < 0 ? 1 : 0`) driven by scripted
  tick/key/signal events, plus `color_gate_on`/`color_gate_parse`
  (auto = tty + ANSI/VT100/xterm TERM + no NO_COLOR; always wins;
  never off; invalid -1) and the clear/glyph/move/clock sequences.
  8 mutations (`Cbg*`), all killed.

## A2-1491 slice (`a2xterm_sgr_lc_overlay`, ROCK-92)

- **`a2xterm_sgr_lc_overlay` (`src/a2xterm_sgr_lc_overlay.rs`)**:
  pins the A2-1488 (`22a172fc`) LC-overlay a2xterm and the A2-1485
  (`d3406597`) heap-limit wrap guard. The pinned
  `a2xterm_core.h` runs in a host C driver (SGR feeds incl. 7/27
  and other unknown codes consumed, packed fg/bg nibbles with
  default 0, bold bitset, malformed CSI: empty/`;;` params, >8
  param truncation, 255 saturation, unknown finals), and
  `check-tool-stack.py`'s `heap_limit`/`heap_gate` run under
  `python3 -I -B` (16-bit limit, wrap iff below the $800 reserve
  line, allocating tools hard-fail, inert otherwise,
  comment-stripped alloc scan). The `.lc.text` XT_LC define and
  the AllocColor `*257u` palette call are full-line anchors.
  8 mutations (`Asl*`), all killed.

## A2-1493 slice (`dead_code_trampolines`, ROCK-93)

- **`dead_code_trampolines` (`src/dead_code_trampolines.rs`)**: pins
  the A2-1490 (`16886614`) `scripts/check-dead-code.py` trampoline
  rooting and the `0043-A2-1490-dead-code-reclaim.patch` kernel
  reclaim. Synthetic Merlin/ca65 listings rendered from a `DctCase`
  are analyzed by the pinned gate under `python3 -I -B` and its JSON
  report is compared against the independent Rust reachability
  model: `jsr KSEG_CALL`/`B1_CALL` + `da <sym>` or `da {$ADDR}` roots
  the operand target while a `nop` gap or a commented operand does
  not, `VR_INS` stays allowlisted while retired `LP_BYEDET` is
  flagged, code-byte `--min-size` (16) bounds findings vs
  `dead_small`, strict comment stripping, fall-through and Bank-1
  export roots are enforced, and the patch is anchor-checked to
  delete all seven routines (382 B; 326 B base + `LP_BYEDET` 56 B)
  with no re-add lines. 10 mutations (`Dct*`) across trampoline,
  allowlist, dead-detection and self-test controls, all killed with
  a per-mutant audit log.

## A2-1496 slice (`rc3_p0_fixes`, ROCK-94)

- **`rc3_p0_fixes` (`src/rc3_p0_fixes.rs`)**: pins the four A2-1492
  (`427c23a8`) physical RC3 P0 fixes. The pinned `cogs_open.c` +
  `cogs_async.c` run as a generated host engine driver (garbage stack
  `struct cogs_aq` opens, second opener EBUSY, close releases, reopen
  works); the `cogs_port.c` lease block and release/break statements
  are extracted verbatim into a second driver that leases a real file
  (`O_CREAT|O_EXCL` -> EEXIST->EBUSY, `unlink` release/break, and the
  lease object must be a regular file, not a directory); the pinned
  `inetd_conf.h` parser runs behind the whole-conf window expression
  taken from `inetd.c`'s `main()` (service past byte 1200 found at
  4096, lost at the old 1200 window); the 0043 patch (`sta :cmd`,
  never `:cmd+1`, plus the MNTROW Main->user COPYOUT) and the
  `direct.s` `[ OK ] CPU 65C02` banner (no enhanced suffix) are
  text-model checks. 11 mutations (`Rc3*`) across cogs open, cogs
  lease, patch, inetd and banner, all killed with a per-mutant audit
  log written outside the reserved `/tmp/wozix-ephyra-*` prefix.

## A2-1500 slice (`crt_auto_blank_contract`, ROCK-95)

- **`crt_auto_blank_contract` (`src/crt_auto_blank.rs`)**: pins the
  A2-1494 (`77c00a9f`) `P2-CRT-AUTO-BLANK` invariants via `pin_tree`
  git-object fallback (`apps/maux/crtidle_core.h`, `apps/maux/mshwrap.c`,
  `etc/rc.conf`). The pinned pure-C `crtidle_core.h` runs verbatim as a
  generated host driver: `CRTBLANK_TIMEOUT` parsing (default 300, 0
  disables, clamp 86400, invalid/negative falls back), the byte-wise
  `/etc/rc.conf` scanner (comments, first-assignment-wins, CR and
  high-bit tolerant, EOF without newline counts), the local-console
  device gate (`SYS_FDSTAT` $80-$83 only; SSC $85, PTY $86-$8D and
  pipes/files/sockets bypass), idle deadline / poll budget / 32-bit
  tick wraparound, and the clean-prompt tail matcher (the 7-bit mask
  lives in `mshwrap.c`'s relay; the matcher itself is exact). The
  `mshwrap.c` call sites (env, both-fd gate, mask, expiry/deadline,
  blanker argv) and the `CRTBLANK_TIMEOUT=300` rc.conf default are
  SHA-256 + text pinned. 16 mutations (`Cab*`) across parse, scan,
  console, deadline, tail, wrapper text and rc.conf, all killed with
  a per-mutant audit log outside the reserved `/tmp/wozix-ephyra-*`
  prefix.

## A2-1504 slice (`cogs_xport_lifetime_contract`, ROCK-96)

- **`cogs_xport_lifetime_contract` (`src/cogs_xport_lifetime.rs`)**:
  pins the A2-1499 (`3b28baad`) dangling-stack-transport UB fix via
  `pin_tree` git-object fallback (`cogs_open.c`, `cogs_async.c`,
  `cogs_port.c`, `cogs_port.h`, `cogs.h`, `kstat.h`, `maux.h`,
  `cogsfetch.c`). `cogs_port_xport_default()` must return the one
  file-scope `static const` transport (identical pointer across
  repeated calls, ops table intact after nested frames are popped
  and clobbered); `cogs_open_default()` must bind `aq->x` to that
  instance, never a stack copy; `cogs_port_xport()` copies from the
  same instance; `cogsfetch` binds the default pointer, never the
  address of a local. The pinned `cogs_async.c` + `cogs_open.c`
  compile verbatim with the `default_xport` block and port-xport
  functions extracted verbatim from `cogs_port.c` (LLVM-MOS-only
  file; its static `port_*` ops are faked in the driver), built
  with clang ASan+UBSan use-after-return detection when available.
  12 mutations (`Xt*`) across the default instance, the copy-out
  helper, `cogs_open_default`, `cogs_aq_open`'s store, and
  `cogsfetch`, all killed with a per-mutant audit log outside the
  reserved `/tmp/wozix-ephyra-*` prefix.

## A2-1511 slice (`oft_tag_ksock_pty_contract`, ROCK-97)

- **`oft_tag_ksock_pty_contract` (`src/oft_tag_ksock_pty.rs`)**: pins
  the A2-1498 (`b6e7c903`) OFT tag-collision fix via `pin_tree`
  git-object fallback (0039 patch, `ksockt.c`,
  `check-direct-ksock-abi.py`, `check-direct-ksock.py`,
  `test-direct-minix.sh`). Parses every `OFT_* equ` in the patch's
  `mm.annex2.equ` section (BLK=4, SOCK=6, PTYM=7, PTYS=8) and asserts
  strict uniqueness; extracts the ordered `cmp #OFT_*` dispatch
  compares for read/write/poll/inc-obj/pty-dec from the patch hunks
  and simulates value routing, so a socket fd reaches the socket
  arm (`SK_IO`) and never a PTY arm, PTY ends reach only theirs, and
  the PTY_DEC direction (SREF vs MREF) stays correct. The pinned
  a2emu65 harness expectations (hook reach, close frees entry + fd
  bit, socket INC_OBJ_A leaves PTY refs alone) and the `ksockt
  wedge` spawn shape are text-pinned. 13 mutations (`Ot*`): six tag
  collisions, read/write arm swaps, missing PTY arms on read/poll/
  inc, swapped dec direction, and a restaged abi socket tag, all
  killed with a per-mutant audit log outside the reserved
  `/tmp/wozix-ephyra-*` prefix.

## A2-1517 slice (`cogs_xport_lifetime_harness_contract`, ROCK-98)

- **`cogs_xport_lifetime_harness_contract`
  (`src/cogs_xport_lifetime_harness.rs`)**: companion to ROCK-96
  (same A2-1499 `3b28baad` rev; distinct name because ROCK-96 owns
  `cogs_xport_lifetime_contract`). Pins the regression *harness*
  the fix shipped, via `pin_tree` git-object fallback
  (`cogs_open_host_test.c`, `test-cogs-async.py`, plus `cogs_port.c`,
  `cogs_port.h`, `cogs_open.c`, `cogsfetch.c`): the fake static
  `fx_xport` and its getter, `open_in_sibling_frame`, the 768-byte
  volatile `clobber_stack`, the poll/close-after-pop checks, the
  sanitized runner's clang preference,
  `-fsanitize-address-use-after-return=always` flag,
  `detect_stack_use_after_return=1` runtime detection, and the
  sanitized host-test run; production bind sites re-pinned as
  probes. 13 mutations (`Hn*`) across the fx transport, the
  lifetime case, the ASan runner, and the production binds, all
  killed with a per-mutant audit log outside the reserved
  `/tmp/wozix-ephyra-*` prefix.

## A2-1520 slice (`crt_auto_blank_wake_contract`, ROCK-99)

- **`crt_auto_blank_wake_contract` (`src/crt_auto_blank_wake.rs`)**:
  companion to ROCK-95 (same A2-1494 `77c00a9f` rev; distinct name
  because ROCK-95 owns `crt_auto_blank_contract`). Pins the mshwrap
  wake-on-keypress and timeout-precedence semantics via `pin_tree`
  git-object fallback (`crtidle_core.h`, `mshwrap.c`, `etc/rc.conf`):
  prompt-only expiry, foreground `/bin/crtblank -n -m -c` reap with
  the wake key consumed by the saver, prompt redraw + `last_key`
  reset after blank, relay key fold + idle reset, and
  `mw_timeout` precedence (env wins incl. invalid→300, else
  rc.conf scan, else 300), with the modelled wake sequence driven
  by the parsed core constants. 10 mutations (`Cw*`) across the
  blank cycle, idle clock, env precedence and core constants, all
  killed with a structured per-mutant audit log. ROCK-95 also gains
  `pub family()` and `cab: mutation <tag> killed=<bool> sig=<kind>`
  audit lines.

## A2-1525 slice (`pty_sync_ptmp_contract`, ROCK-100)

- **`pty_sync_ptmp_contract` (`src/pty_sync_ptmp.rs`)**: pins the
  A2-1521 (`7864dcde`) patch-0045 fix via `pin_tree` git-object
  fallback (the 0045 patch, `check-crtidle-sim.py`, and the
  workstation image build script). The added-lines window of
  `PRC_INC_OBJ_A`'s `:ptyincd` arm is probed at the controlling
  statements: both `P_TMP`/`P_TMP2` saves precede `jsr
  PRC_PTY_SYNC`, restores are LIFO (`pla`/`sta P_TMP2` before
  `pla`/`sta P_TMP`), the sync stays inside the arm, and the
  PTY_MREF/PTY_SREF refcount arms keep their direction; a modelled
  inherit sequence (master/slave/socket) derives preservation and
  refcount bumps from the parsed patch. The hardened sim gate
  (real `ls /etc` listing, on-card redirect check, never the typed
  echo) and the `/bin/msh` wiring are text-pinned. 10 mutations
  (`Psp*`) across save, restore-LIFO, PTY arm, harness and wiring,
  all killed with a structured per-mutant audit log.

## A2-1527 slice (`ptmp_clobber_guard_contract`, ROCK-101)

- **`ptmp_clobber_guard_contract` (`src/ptmp_clobber_guard.rs`)**:
  pins the A2-1524 (`56ef2dfb`) static guard via `pin_tree`
  git-object fallback (`scripts/check-ptmp-clobber.py`,
  `scripts/test-harness-failfast-host.sh`). A miniature CFG
  analysis in Rust replays the guard's own synthetic shapes
  (unpatched flagged at `PRC_DFLT_FDS`/`P_TMP2`, patched clean,
  caller-side save/restore, dead rewrite, branch-exclusive arms
  kept apart, merged path flagged) with the cell set and
  `preserves()` recognition derived from the pinned script text;
  the script's self-test/live strings and the failfast wiring are
  text-pinned. 10 mutations (`Pcg*`) across the guard core,
  self-test/live strings and wiring, all killed with a structured
  per-mutant audit log, clean witness first.

## A2-1532 slice (`oft_tags_and_poll_gate_contract`, ROCK-102)

- **`oft_tags_and_poll_gate_contract` (`src/oft_tags_poll_gate.rs`)**:
  pins A2-1509 (`c81ad644`) via `pin_tree` git-object fallback
  (`scripts/check-oft-tags.py`, `scripts/test-direct-minix.sh`,
  `apps/maux/a2xterm.c`). A Rust model of the checker's `scan()`
  replays its self-test fixture shapes (good set, `PTYM=SOCK`
  duplicate, `PTYS=PTYM` duplicate, hex `$` forms, same-name
  redefinition) with hex handling and the clash condition derived
  from the pinned script text; the a2xterm multi-fd poll gate is
  probed at its controlling statement (own-bit test before the PTY
  `read`, read inside the gate, single-fd poll and wmask own bit).
  10 mutations (`Otp*`) across tag scan, poll gate and wiring, all
  killed with a structured per-mutant audit log, clean witness
  first.

## A2-1535 slice (`inetd_disconnect_relisten_contract`, ROCK-103)

- **`inetd_disconnect_relisten_contract`
  (`src/inetd_disconnect_relisten.rs`)**: pins A2-1531
  (`648d938b`) Part 1 via `pin_tree` git-object fallback
  (`apps/maux/inetd.c`, `inetd_bridge_host_test.c`,
  `test-maux-inetd-bridge-host.sh`). Tick-exact Rust models of
  `child_terminate` (WNOHANG grace poll → SIGTERM → SIGKILL at the
  reap deadline, only bounded blocking reap thereafter) and the
  bounded 16-try `relisten` loop run over constants parsed from
  the pinned source; controlling-statement probes cover poll
  order, escalation order and the single blocking reap, plus the
  host-test reconnect/relisten/`--repro` anchors. 10 mutations
  (`Idr*`) across grace, reap deadline, escalation, relisten bound
  and anchors, all killed behaviourally (0 build-error kills) with
  a structured per-mutant audit log, clean witness first.

## A2-1536 slice (`a2prof_folded_and_buildvcs_contract`, ROCK-104)

- **`a2prof_folded_and_buildvcs_contract`
  (`src/a2prof_folded_buildvcs.rs`)**: pins A2-1529
  (`85c28747`) via `pin_tree` git-object fallback
  (`internal/prof/folded.go`, `cmd/a2prof/main.go`,
  `cmd/a2prof/folded_cli_test.go`, `internal/prof/folded_test.go`,
  `scripts/check-go-buildvcs.py`). A Rust reimplementation of the
  folded export (sorted by region then PC; nil, zero-cycle and
  synthetic `[…]` locations skipped; `region:$PC cycles` lines)
  runs the pinned fixture expectations over flags parsed from the
  pinned source, with probes on the `-folded` CLI flag and `-`
  stdout wiring, the advisor `--profile` round-trip assertions,
  and the widened all-`*.go` buildvcs scan. 10 mutations (`Afb*`)
  across sort order, skip rules, line format, CLI wiring, buildvcs
  scan and advisor round trip, all killed behaviourally (0
  build-error kills) with a structured per-mutant audit log, clean
  witness first.

## A2-1538 slice (`pty_open_exclusivity_contract`, ROCK-105)

- **`pty_open_exclusivity_contract`
  (`src/pty_open_exclusivity.rs`)**: pins A2-1533
  (`9355d9ef`) via `pin_tree` git-object fallback
  (`os/maux/direct/bank1_pty.inc`, `scripts/check-direct-pty.py`,
  `scripts/test-maux-inetd-telnet-sim.py`,
  `apps/maux/inetd_bridge_host_test.c`,
  `scripts/test-maux-inetd-bridge-host.sh`). A Rust model of the
  `b1_pty_open` decision over flags parsed from the pinned source
  (per-direction ref checks, direction select, busy error code)
  with isolated per-rule scenarios (busy master, busy slave,
  complementary direction, fresh pair), plus probes on the
  checker exclusivity regression (RES+44/RES+45), the telnet sim
  typeahead/console invariants and the bridge bytes contract. 10
  mutations (`Poe*`) across ref checks, direction select, busy
  error, checker regression, telnet sim and bridge bytes, all
  killed behaviourally (0 build-error kills) with a structured
  per-mutant audit log, clean witness first.

## A2-1540 slice (`inetd_multisession_and_pty_audit_contract`, ROCK-106)

- **`inetd_multisession_and_pty_audit_contract`
  (`src/inetd_multisession_pty_audit.rs`)**: pins A2-1537
  (`a74d8213`) via `pin_tree` git-object fallback
  (`scripts/test-maux-inetd-telnet-sim.py`,
  `apps/maux/inetd_bridge_host_test.c`, `apps/maux/inetd.c`,
  `sdk/maux/common/pty.c`). A Rust model of the `pty_open_any`
  allocator over flags parsed from the pinned source (scan start,
  pair range, slave-fail handling, fail-closed return) with
  isolated per-rule scenarios (five sequential sessions on the
  free pairs, all busy, pair 0 free, slave-held pair 0), plus
  probes on the sim stress case, the `HELLO\r\n` wait and the
  inetd fail-closed branch. 10 mutations (`Ima*`) across the PTY
  allocator, HELLO CRLF wait, sim stress and inetd fail-closed
  families, all killed behaviourally (0 build-error, 0
  struct-only kills) with a structured per-mutant audit log,
  clean witness first.

## A2-1542 slice (`bulkio_page_bound_and_bench_contract`, ROCK-107)

- **`bulkio_page_bound_and_bench_contract`
  (`src/bulkio_page_bound.rs`)**: pins A2-1539
  (`7616875e`) via `pin_tree` git-object fallback
  (`scripts/bench-bulkio-copy.py`,
  `docs/architecture/maux-optimization-playbook.md`,
  `os/maux/direct/bulkio.s`, `os/maux/direct/test/bulkio_bench.s`,
  `os/maux/direct/bulkio.cfg`). Window-scoped probes on the
  `copy` routine (ascending `@load`/`@store` walk, page loop),
  candidate-vs-page arithmetic parsed from the playbook row and
  the cfg (`296 B > 256 B`), the bench repair invariants
  (always-measured optimized variant, cross-bank `aux42` cases,
  bank parameter) and the driver seeds (`$53`/`$52`,
  single-sourced includes). 10 mutations (`Bpb*`) across page
  bound, candidate record, bench repair and driver seeds, all
  killed behaviourally (0 build-error, 0 struct-only kills) with
  a structured per-mutant audit log, clean witness first. This
  task also hardened the ROCK-95..106 lib audit tests with
  `sig=struct`/`sig=build-error` guards and fixed the four
  struct-only kills they exposed (otp/cab/xt probes).

## A2-1545 slice (`msh_fork_lc_reload_and_stage_runner_contract`, ROCK-108)

- **`msh_fork_lc_reload_and_stage_runner_contract`
  (`src/msh_fork_lc_reload.rs`)**: pins A2-1530
  (`16747bae`) via `pin_tree` git-object fallback
  (`apps/maux/msh.c`, `scripts/test-direct-workstation.sh`,
  `scripts/check-net-raw.py`). A Rust model of the
  `maux_lc_reload` source resolution over flags parsed from the
  pinned function body (argv[0]-first open, PATH fallback,
  signature check) with isolated scenarios, plus probes on the
  stage-runner contract (`--list-stages`, `--stage` validation,
  `--continue`, stage order, netraw stage) and the multi-FD poll
  audit wiring. 10 mutations (`Mfr*`) across reload resolution,
  stage runner and audit contract, all killed behaviourally (0
  build-error, 0 struct-only kills) with a structured per-mutant
  audit log, clean witness first. This task also migrated
  `bye_root_handoff` and `ssc_hold_tx_dirty` to `pin_tree`
  git-object fallback (they previously resolved only through the
  `a2-1303` sibling worktree).

## A2-1548 slice (`pty_open_exclusivity_and_inetd_reaccept_contract`, ROCK-109)

- **`pty_open_exclusivity_and_inetd_reaccept_contract`
  (`src/pty_exclusivity_reaccept.rs`)**: pins A2-1533
  (`9355d9ef`) via `pin_tree` git-object fallback
  (`os/maux/direct/bank1_pty.inc`, `scripts/check-direct-pty.py`,
  `scripts/test-maux-inetd-telnet-sim.py`,
  `apps/maux/inetd_bridge_host_test.c`, `apps/maux/inetd.c`). A
  Rust model of the allocator-plus-teardown sequence over flags
  parsed from the pinned open window and inetd session-end path
  (per-direction exclusivity, release on teardown, fail-closed
  drop, relisten bound) with isolated scenarios, plus checker
  exclusivity/multi-pair and host/sim reaccept probes. 10
  mutations (`Per*`) across exclusivity, teardown release,
  fail-closed/relisten, checker regression and reaccept proof,
  all killed behaviourally (0 build-error, 0 struct-only kills)
  with a structured per-mutant audit log, clean witness first.
  This task also migrated `inetd_telnet_text`, `ksock_udp_reply`
  and `inetd_conf_parse` to `pin_tree` git-object fallback.

## A2-1555 slices (`mshwrap_poll_16bit_clamp_contract` ROCK-110, `a2mux_core_state_contract` ROCK-111)

- **`mshwrap_poll_16bit_clamp_contract` (`src/mshwrap_poll_clamp.rs`)**:
  pins A2-1553 (`69684de2`) via `pin_tree` git-object fallback
  (`apps/maux/crtidle_core.h`, `apps/maux/mshwrap.c`,
  `apps/maux/crtidle_host_test.c`, `scripts/check-65c02-code.py`).
  A Rust model of `ci_poll_ms()` over parameters parsed from the
  pinned core (30000 ms clamp, 60 Hz tick, `-1` disabled sentinel,
  tick comparison before multiply, wrap-safe tick subtraction)
  across production defaults 300/600/3600 s, the 30 s clamp
  boundary, due-at-deadline and cross-wrap scenarios, plus
  mshwrap callsite / host-proof / checker-guard probes. 10
  mutations, all killed behaviourally (0 build-error, 0
  struct-only kills), clean witness first.
- **`a2mux_core_state_contract` (`src/a2mux_core_state.rs`)**:
  pins A2-1550 (`df1554f0`) via `pin_tree` git-object fallback
  (`apps/maux/a2mux_core.h`, `apps/maux/a2mux.c`,
  `apps/maux/a2mux_host_test.c`). A Rust model of the core state
  machine over parameters parsed from the pinned sources
  (max-4 windows, `^A` prefix arm/literal/switch range, close
  reseat and step wrap, 256 B ring dropping newest when full,
  first-free slot allocation, spawn guard, `TERM=vt100`).
  10 mutations, all killed behaviourally (0 build-error, 0
  struct-only kills), clean witness first.

## A2-1561 slices (`wpu_rp2350_bsp_contract` ROCK-112, `wpu_fpga_bus_trace_contract` ROCK-113)

- **`wpu_rp2350_bsp_contract` (`src/wpu_rp2350_bsp_contract.rs`)**:
  pins A2-1551 (`a262b7e2`) via `pin_tree` git-object fallback
  (`firmware/wpu-rp2350/{include/wpu_abi.h,include/wpu_bsp.h,src/wpu_crc.c,
  src/wpu_ring.c,src/wpu_proto.c,src/wpu_board_a2pico2.c,src/wpu_board_cogs.c}`).
  A model of the WPU v0.1 contract over facts parsed from the pinned
  sources: the wire ABI constants; a conforming sender always builds
  frames with the ABI-fixed CRC-16/CCITT-FALSE (0x1021/0xFFFF) over
  header+payload while the receiver uses the parsed poly/init and the
  chained `wpu_crc16_update` scope (guarding the A2-1551 header-only CRC
  bug that faulted every nonzero-payload frame); the version/length/
  request-type gates and their distinct fault statuses; the ring
  power-of-two and min-cap init gates plus the write/read clamps; the
  board posture (A2Pico2 reversible UF2+BOOTSEL, CoGS carrier
  `coGS_guard` + `WPU_REC_OWNER_ONLY` + owner-gated reset cap, both pin
  maps UNPROBED) and the validator's guard-without-owner / duplicate
  probed-GPIO refusals. 14 mutations, all killed behaviourally
  (0 build-error, 0 struct-only kills), clean witness first.
- **`wpu_fpga_bus_trace_contract` (`src/wpu_fpga_bus_trace_contract.rs`)**:
  pins A2-1559 (`0911bd0e`) via `pin_tree` git-object fallback
  (`docs/hardware/wpu/a2fpga-bus-trace-architecture.md`,
  `firmware/wpu-fpga/{include/a2fpga_trace.h,include/a2fpga_capture.h,
  include/a2fpga_replay.h,src/a2fpga_capture.c,src/a2fpga_replay.c,
  test/test_a2fpga_trace.c}`). A model of the passive `a2trace_v1`
  core over facts parsed from the pinned sources: capture policy
  (trigger OFF/ONLY/WINDOW with the trigger event inside the window,
  overwrite + drop accounting, wrapping 32-bit deltas, address/$C0xx/
  flag filters); the codec's five validations (magic, header/record
  sizes, whole records, `recorded` agreement, truncated-record and
  `total_cycles` rejection); the fabric LUT budget and 64 KiB ring
  identity; the read-only passive posture (PASSIVE ONLY claim and the
  absence of any bus-drive construct); and replay semantics (SYNC
  opcode fetches, $C0xx histogram + softswitch/slot split, marker
  records not counted as reads, IRQ->RTI latency, max IRQ gap).
  19 mutations, all killed behaviourally (0 build-error, 0
  struct-only kills), clean witness first.

## A2-1570 slices (`wpu_offload_runtime_contract` ROCK-114, `maux_rescue_image_contract` ROCK-115)

- **`wpu_offload_runtime_contract` (`src/wpu_offload_runtime_contract.rs`)**:
  pins A2-1560 (`b0043f46`) via `pin_tree` git-object fallback
  (`firmware/wpu-runtime/include/wpu_mod.h`, `src/wpu_verify.c`,
  `src/wpu_vm.c`, `test/test_wpu_runtime.c`, and the architecture doc).
  A model over facts parsed from the pinned sources: the `wpu_mod_v1`
  header/ABI constants (magic/version/header, ceilings, capability bits,
  opcode and host-call ids, error codes); verifier invariants (magic,
  version, ceiling, CRC, opcode, jump-boundary, import and capability
  gates, stack-depth dataflow); and VM invariants (fuel metering per
  instruction and per scanned host-call byte, bounds-checked memory,
  POP/PC traps, divide-by-zero, empty-RET = 0, 5-bit shift masking).
  24 mutations, all killed behaviourally (`sig=line*`, 0 build-error,
  0 struct-only kills), clean witness first.
- **`maux_rescue_image_contract` (`src/maux_rescue_image_contract.rs`)**:
  pins A2-1563 (`77365fba`) via `pin_tree` git-object fallback
  (`scripts/build-rescue-image.sh`, `scripts/test-rescue-image-host.sh`,
  `docs/architecture/maux-rescue-image.md`). A model over facts parsed
  from the pinned shell/Python/doc text: exactly 2 MiB (4096 x 512 B),
  `SOURCE_DATE_EPOCH=1767225600` + ProDOS date normalization, `RESCUE`
  volume, the 19-tool recovery roster, absent-in-tree tools never staged,
  excluded daemons/toolchain never staged, atomic `tmp`+`os.replace`
  output with the carrier boot-block assert, no `/dev/ttyUSB0` or
  canonical `wozix` reference, the HOST suite's exact-size /
  SHA-replay / `--image` match / list-equality / cleanup checks, and the
  manifest's Drive-7 / 2 MiB / 0-kernel-bytes claims. 16 mutations, all
  killed behaviourally (`sig=line*`, 0 build-error, 0 struct-only
  kills), clean witness first.

## A2-1576 slices (`wpuasm_and_wpuctl_file_offload_contract` ROCK-116, `pdos_neg_cache_contract` ROCK-117)

- **`wpuasm_and_wpuctl_file_offload_contract` (`src/wpuasm_wpuctl_file_offload.rs`)**:
  pins A2-1574 (`c6b1b69a`) `tools/wpuasm.py` (48-byte `wpu_mod_v1`
  header with 4-byte zero pad before imports, CRC-32 over code only,
  disassembly gates, asm->dis->asm round-trip, built-in `sum`/`xor`
  parity), `apps/maux/wpuctl.c` + `wpuctl_core.h` (`load -f`/`run`
  strict bounds via `WCTL_MOD_MAX`, oversize `-2` rejection, truncated
  module rejection, always-unload after exec), `scripts/check-wpuctl-slotio.py`
  single-bus-cycle `$C0n0` zp-indirect guard, and the POSIX-sh bash
  guard atop `scripts/build-direct-minix-image.sh`. 14 mutants.
- **`pdos_neg_cache_contract` (`src/pdos_neg_cache.rs`)**: pins A2-1568
  (`f4d0b261`) `os/maux/direct/pdos.c` `RC_NEG` (`0xFFFF`) negative-entry
  cache in `resolved[4]` (hit on repeated miss, no false negatives for
  existing files, `RC_LEN=28` short-path limit, invalidation via
  `drop_paths()`/`drop_lookup()` on mount/mutating calls and `pd_who`,
  round-robin eviction) and the Bank-59 `$BBB0` end / 32 B margin below
  `$BBD0` in `docs/architecture/rc1-memory-map.md`. 10 mutants.

## A2-1583 slice (`a2mux_phase2_detach_reattach_contract` ROCK-118)

- **`a2mux_phase2_detach_reattach_contract` (`src/a2mux_phase2_detach_reattach.rs`)**:
  pins A2-1575 (`4959574b`) `apps/maux/a2mux_core.h` (prefix machine incl.
  `^A d` detach and literal-prefix forward, window bookkeeping over
  `A2MUX_MAXWIN=4`, 1 KiB redraw tail dropping oldest), `a2mux_session.h`
  (session record codec, 1..15-char names under `/var/run/a2mux/`,
  attach-handshake DFA with false-start replay), and `a2mux.c`
  (`A2MUX_SRV_MAXWIN = PTY_PAIRS-1 = 3` session windows, clear+peek replay
  without consuming, teardown unlink). 12 mutants.

## A2-1587 slice (`wpu_runtime_verifier_contract` ROCK-119)

- **`wpu_runtime_verifier_contract` (`src/wpu_runtime_verifier.rs`)**:
  pins A2-1560 (`b0043f46`) `firmware/wpu-runtime/` (`wpu_mod.h`,
  `wpu_verify.c`, `wpu_vm.c`, `test_wpu_runtime.c`): header magic/version/
  reserved/CRC/caps-mask format gates and ceilings, import-table exact-cap
  and duplicate gating, code tiling with jump alignment, stack-depth
  dataflow (underflow/overflow/join consistency), and fuel-metered VM
  traps (fuel, bounds, divide-by-zero, masked shifts). 14 mutants.

## A2-1594 slice (`wpu_trace_wsp_and_wpuctl_contract` ROCK-120)

- **`wpu_trace_wsp_and_wpuctl_contract` (`src/wpu_trace_wsp_and_wpuctl.rs`)**:
  pins A2-1589/A2-1590 (`833044ff`) `firmware/wpu-rp2350/include/wpu_trace_svc.h`
  + `src/wpu_trace_svc.c` (TRACE_ARM/STATUS/DRAIN_CHUNK/RESET types,
  arm-decode gates with field ids, bounded chunked drain with `last`),
  `firmware/wpu-fpga/include/a2fpga_trace.h` (`a2trace_v1` magic/header/
  record size behind the 31-record chunk budget), and `apps/maux/wpuctl_core.h`
  (`WCTL_CAP_TRACE`, status-parse length gate, trace constants). 12 mutants.

## A2-1599 slice (`wpu_pack_and_slots_contract` ROCK-121)

- **`wpu_pack_and_slots_contract` (`src/wpu_pack_and_slots.rs`)**: pins
  A2-1596/A2-1597 (`5a56bb3a`) `firmware/wpu-runtime/src/wpu_pack.c`
  (verified pack/inspect, bounded read, magic/crc/truncated/oversize
  bad fixtures), `include/wpu_refmod.h` (shared sum/xor/crc32 images,
  72 B, fuel 1000), `src/wpu_rp2350_bridge.c` + `include/wpu_rp2350_bridge.h`
  (`WPU_BRIDGE_SLOTS=3`, in-place duplicate replacement, first-empty,
  round-robin eviction), and `src/wpu_bench.c` (64/256/1024/4096 sizes,
  smoke 64/256, `fuel_used = 1000 - fuel_left`). 12 mutants. Also pins
  the `pin_tree` probe-all hardening (candidate trees must match every
  pinned file before acceptance; drifted sibling falls back in one step).

## A2-1603 slice (`wpu_multiframe_exec_contract` ROCK-122)

- **`wpu_multiframe_exec_contract` (`src/wpu_multiframe_exec.rs`)**: pins
  A2-1598 (`e9053d2f`) `wpu_mod.h` + `wpu_rp2350_bridge.h/.c` + `wpu_vm.c` +
  `wpu_verify.c` + `apps/maux/wpuctl_core.h`: EXEC_BEGIN/CHUNK/END
  (`0x27/0x28/0x29`) staging gates (in_len <= 4096 and <= mem_ceiling,
  strictly increasing offsets, no past-total chunks, exact END, error
  clearing + fresh-BEGIN recovery), single-frame EXEC `0x23` <=248 B
  compatibility, `WPU_HOST_INPUT_LEN` (6) / `WPU_CAP_INPUT_LEN` (bit 5),
  and the wpuctl 248/249 single-vs-staged boundary with >4096 refusal.
  12 mutants.

## A2-1605 slice (`a2mux_phase34_lifecycle_and_geom_contract` ROCK-123)

- **`a2mux_phase34_lifecycle_and_geom_contract` (`src/a2mux_phase34_lifecycle_and_geom.rs`)**:
  pins A2-1600 (`37aef2c4`) `apps/maux/a2mux.c` + `a2mux_core.h` +
  `a2mux_session.h` + `scripts/test-a2mux-mame.sh`: child env
  `TERM=vt100`/`COLUMNS`/`LINES` with inherited values dropped, dynamic
  geometry clamped 40..200 x 12..80 (80x24 fallback, first-attach
  window 0), `A2MUX2` record + 8+2 attach handshake, bounded `^A ,`
  titles (15 chars), `ls` geometry summary, `kill` SIGTERM, stale reap,
  `^A ?` help. Probes use the shared `probe_window` routine-window
  helper. 12 mutants.

## A2-1609 slices (`wpu_exec_read_4k_output_contract` ROCK-124, `a2mux_phase5_lc_reload_and_margin_contract` ROCK-125)

- **`wpu_exec_read_4k_output_contract` (`src/wpu_exec_read_4k_output.rs`)**:
  pins A2-1602 (`fc352c60`) bridge header/source + trace header +
  `wpuctl.c`/`wpuctl_core.h`: EXEC_READ 0x2A bounded drain (<=248 B/fr,
  <=4096 B staged, offset/length/staged gates, completion clears,
  rejected reads intact), unified `WPU_BR_HOOK_MASK`/`WPU_TRACE_HOOK_MASK`,
  `wpuctl exec --out` inline-vs-drain boundary at 252 B and
  `load (too large)` diagnostic. 12 mutants.
- **`a2mux_phase5_lc_reload_and_margin_contract` (`src/a2mux_phase5_lc_reload_and_margin.rs`)**:
  pins A2-1604 (`011fefeb`) `a2mux.c` + `test-a2mux-host.sh` + `Makefile`:
  `MAUX_LC=1` `.lc.text` cold split, `maux_lc_reload()` first in the
  `do_session` child (signature-verified, host `(void)0` fallback),
  >=4096 B `$BE00` margin guard, `^A ?` help overlay dismiss/redraw,
  `-h`/`--help` exit 0. 12 mutants.
