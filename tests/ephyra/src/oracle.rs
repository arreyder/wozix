//! Property glue and the JSON oracle record (plan §3.3–§3.5).
//!
//! Each oracle check gets its own `assert!` line under its own
//! `ephyra::signature(...)`, so shrinking never drifts between distinct
//! bugs. The record emitted per concrete run carries seed/iteration/replay
//! from Ephyra plus the case, verdict, signature, cycles, and named checks.

use crate::case::{B1Case, B1cCase, DoasCase, KstatCase, KstatMaskCase, PkgCase, RamworksCase, RunlevelCase, SscCase, Zx02Plan, BASE_SHA, CopyCase, Direction, EPHYRA_REV};
use crate::driver::{CaseResult, artifact_map};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

fn require(cond: bool, signature: &str, msg: &str) {
    if !cond {
        ephyra::signature(signature.to_string());
        assert!(cond, "{msg}");
    }
}

/// Run one case through the driver and assert every oracle check in a
/// fixed order (err_cell before cells_preserved, so the mutation control
/// reports `copyin:err_cell` even though the mutated store also disturbs
/// the length cell).
pub fn assert_case(case: &CopyCase, mutate: bool) {
    let r = crate::driver::run_case(case, mutate).expect("a2emu65 driver run");
    let d = match case.direction {
        Direction::CopyIn => "copyin",
        Direction::CopyOut => "copyout",
    };
    require(r.checks.bytes_arrived, &format!("{d}:bytes_arrived"), "bytes differ");
    require(r.checks.guard_before, &format!("{d}:guard_before"), "guard before target moved");
    require(r.checks.guard_after, &format!("{d}:guard_after"), "guard after target moved");
    require(r.checks.err_cell == 0, &format!("{d}:err_cell"), "K_CPY_ERR nonzero on a successful copy");
    require(r.checks.softswitches_main, &format!("{d}:softswitches_main"), "RAMRD/RAMWRT/ALTZP not main");
    require(r.checks.lc_preserved, &format!("{d}:lc_preserved"), "LC state not preserved");
    require(r.checks.sp_preserved, &format!("{d}:sp_preserved"), "SP changed across the call");
    require(r.checks.cells_preserved, &format!("{d}:cells_preserved"), "K_CPY cells changed");
    require(r.checks.irq_marker_ok, &format!("{d}:irq_marker_ok"), "an IRQ ran with I set");
    require(
        r.status_line.starts_with("HALT="),
        &format!("{d}:driver_halt"),
        "a2emu65 did not halt at the halt pc",
    );
}

/// Stable JSON oracle record (plan §3.3). Additive fields only in later
/// phases; `mutated` records whether the deliberate-mutation control was
/// active for this concrete run.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct OracleRecord {
    pub property: String,
    pub seed: u64,
    pub iteration: u64,
    pub replay: String,
    pub base: String,
    pub ephyra_rev: String,
    pub case: CopyCase,
    pub mutated: bool,
    pub verdict: String,
    pub failure_signature: Option<String>,
    pub cycles: u64,
    pub checks: crate::driver::Checks,
    pub status_line: String,
    pub artifacts: BTreeMap<String, String>,
}

impl OracleRecord {
    pub fn concrete(property: &str, case: &CopyCase, mutated: bool, result: &CaseResult) -> OracleRecord {
        OracleRecord {
            property: property.to_string(),
            seed: 0,
            iteration: 0,
            replay: "concrete:0".to_string(),
            base: BASE_SHA.to_string(),
            ephyra_rev: EPHYRA_REV.to_string(),
            case: case.clone(),
            mutated,
            verdict: if result.passed { "pass".into() } else { "fail".into() },
            failure_signature: result.failure_signature.clone(),
            cycles: result.cycles,
            checks: result.checks.clone(),
            status_line: result.status_line.clone(),
            artifacts: artifact_map(),
        }
    }

    pub fn to_json(&self) -> String {
        serde_json::to_string(self).expect("oracle record serializes")
    }
}

/// Bank-1 slice oracle (A2-1092): one signature per check, in driver
/// order (`bank2_restore` before the dup2 checks, so the deliberate
/// mutation reports `b1:bank2_restore`).
pub fn assert_b1_case(case: &B1Case, mutate: bool) {
    let r = crate::bank1::run_b1(case, mutate).expect("a2emu65 bank1 driver run");
    require(r.checks.fdstat_result, "b1:fdstat_result", "b1_fdstat result/err mismatch");
    require(r.checks.bank1_restore, "b1:bank1_restore", "entry bank 1 not restored");
    require(r.checks.fdstat_bank2_result, "b1:fdstat_bank2_result", "b1_fdstat from bank 2 result mismatch");
    require(r.checks.bank2_restore, "b1:bank2_restore", "entry bank 2 not restored after B1_CALL");
    require(r.checks.dup2_result, "b1:dup2_result", "b1_dup2 ERR_INVAL path mismatch");
    require(r.checks.dup2_bank_restore, "b1:dup2_bank_restore", "entry bank 1 not restored after dup2");
    require(r.checks.dup2set_col, "b1:dup2set_col", "b1_dup2_set fd column write missing");
    require(r.checks.irq_window_ok, "b1:irq_window_ok", "IRQ-window call differs from uninterrupted baseline");
    require(r.checks.irq_bad_clear, "b1:irq_bad_clear", "IRQ handler BAD flag set");
    require(
        r.status_line.starts_with("HALT="),
        "b1:driver_halt",
        "a2emu65 did not halt at the halt pc",
    );
}

/// Differential CRC oracle (A2-1093 signatures, `diff:*`):
/// LLVM-MOS C form first, so the mutated-fold build reports
/// `diff:slip_crc16_llvm_c`.
pub fn assert_diff_case(case: &crate::case::DiffCase, mutate: bool) {
    let r = crate::diff::run_diff(case, mutate).expect("differential guest run");
    require(r.checks.llvm_c, "diff:slip_crc16_llvm_c", "LLVM-MOS C slip_crc16 != host CCITT-FALSE");
    require(r.checks.llvm_asm, "diff:slip_crc16_llvm_asm", "LLVM-MOS asm slip_crc16 != host CCITT-FALSE");
    require(r.checks.cc65, "diff:slip_crc16_cc65", "cc65 slip_crc16 != host CCITT-FALSE");
    require(r.checks.ppp_asm, "diff:ppp_fcs16_asm", "asm ppp_fcs16 != host reflected FCS");
}

/// tinyfmt differential oracle (A2-1100): LLVM-MOS form first, so the
/// mutated-header build reports `tiny:tinyfmt_llvm_c`.
pub fn assert_tiny_case(case: &crate::case::TinyCase, mutate: bool) {
    let r = crate::diff::run_tiny(case, mutate).expect("tinyfmt guest run");
    require(r.checks.llvm_c, "tiny:tinyfmt_llvm_c", "LLVM-MOS tinyfmt output != host reference");
    require(r.checks.cc65, "tiny:tinyfmt_cc65", "cc65 tinyfmt output != host reference");
}

/// FD/proc sequence oracle (A2-1094): per-op result/err/bank signatures
/// in sequence order, then final columns.
pub fn assert_proc_case(case: &crate::case::ProcCase, mutate: bool) {
    let r = crate::proc::run_proc(case, mutate).expect("a2emu65 proc driver run");
    let mut model = case.clone();
    for (i, op) in case.ops.iter().enumerate() {
        let got = r.op_results[i];
        let want_bank = if op.bank2 { 0x80 } else { 0x00 };
        require(got[2] == want_bank, "proc:bank_restore", "B1_CALL did not restore entry bank");
        if let Some((wr, we)) = model.apply(op) {
            match op.kind {
                crate::case::OpKind::Fdstat => {
                    require(got[0] == wr, "proc:fdstat_result", "b1_fdstat result mismatch");
                    require(got[1] == we, "proc:fdstat_err", "b1_fdstat err mismatch");
                }
                crate::case::OpKind::Dup2 => {
                    require(got[0] == wr, "proc:dup2_result", "b1_dup2 result mismatch");
                    require(got[1] == we, "proc:dup2_err", "b1_dup2 err mismatch");
                }
                crate::case::OpKind::Dup2Set => {}
            }
        }
    }
    require(r.checks.fd_cols_ok, "proc:fd_cols", "final FD columns != model");
    require(
        r.status_line.starts_with("HALT="),
        "proc:driver_halt",
        "a2emu65 did not halt at the halt pc",
    );
}

/// VFS slice oracle (A2-1095): per-op rc's first (in sequence order via
/// the driver checks), then image invariants in checker order.
pub fn assert_vfs_case(case: &crate::case::VfsCase, mutate: bool) {
    let r = crate::vfs::run_vfs(case, mutate).expect("vfs harness run");
    require(r.checks.op_rcs_ok, "vfs:op_rc", "op return codes != model");
    require(r.checks.cut_state_ok, "vfs:cut_state", "crash-cut prefix state != model prefix");
    require(r.checks.imap_ok, "vfs:imap_inconsistent", "imap bits != reachable inodes");
    require(r.checks.zmap_ok, "vfs:zmap_inconsistent", "zmap bits != referenced zones (or double-allocated)");
    require(r.checks.link_counts_ok, "vfs:link_count", "inode nlinks != dir entry counts");
    require(r.checks.dir_entries_ok, "vfs:dir_entry", "image tree != model tree");
    require(r.checks.contents_ok, "vfs:contents", "file contents != model");
    require(r.checks.fsck_ok, "vfs:fsck", "fsck.minix -f -n failed");
}

/// Net/SLIP oracle (A2-1096): encoder bytes first (so the mutated
/// escape reports `net:encode_mismatch`), then rx events/counters.
pub fn assert_net_case(case: &crate::case::NetCase, mutate: bool) {
    let r = crate::net::run_net(case, mutate).expect("net harness run");
    require(r.checks.encode_ok, "net:encode_mismatch", "slip_encode output != model encoder");
    require(r.checks.rx_events_ok, "net:rx_event", "receiver events != model receiver");
    require(r.checks.counters_ok, "net:state_counters", "receiver counters != model counters");
}

/// Adversarial cycle guardrail oracle (A2-1098): copy correctness,
/// then exact determinism, then the cycle bound.
pub fn assert_perf_case(case: &crate::case::PerfCase, mutate: bool) {
    let r = crate::perf::run_perf(case, mutate).expect("a2emu65 perf run");
    require(r.checks.copy_ok, "perf:copy_failed", "COPYIN case failed its copy oracle");
    require(r.checks.deterministic_ok, "perf:nondeterministic", "guest cycles differ across replays");
    require(r.checks.bound_ok, "perf:cycle_bound", "guest cycles exceed Pareto guardrail bound");
}

/// `KSEG_CALL` / `KSTAT_MASK` oracle (A2-1109). The op-1 records are
/// checked first (a corrupted flat path reports `kstat:op1_state`), then
/// the op-2 mask parities; the IRQ leg reports `kstat:irq_ramrd_main`
/// when the handler ever sees RAMRD aux.
pub fn assert_kstat_case(case: &KstatCase, mutate: bool) {
    let r = crate::kstat::run_kstat(case, mutate).expect("a2emu65 kstat driver run");
    require(r.checks.op1_state, "kstat:op1_state", "op-1 records != case table");
    require(r.checks.mask_parity, "kstat:mask_parity", "op-2 mask != case table in kernel bit order");
    require(r.checks.count_popcount, "kstat:count_popcount", "op-2 count != popcount(mask)");
    require(r.checks.reserved_zero, "kstat:reserved_zero", "op-2 reserved byte nonzero");
    require(r.checks.unknown_op_inval, "kstat:unknown_op_inval", "unknown op did not report ERR_INVAL");
    require(r.checks.irq_result, "kstat:irq_result", "IRQ run op-2 result != baseline");
    require(r.checks.irq_ramrd_main, "kstat:irq_ramrd_main", "IRQ handler observed RAMRD aux");
    require(
        r.status_line.starts_with("HALT="),
        "kstat:driver_halt",
        "a2emu65 did not halt at the halt pc",
    );
}

/// P4.10c expanded island oracle (A2-1109): the A2-1085 base entries,
/// then the expanded entries in fixture order, then the interrupt window.
/// The deliberate mutation retargets the PSTAT vector, so the first
/// failing signature is `b1c:pstat_model`.
pub fn assert_b1c_case(case: &B1cCase, mutate: bool) {
    let r = crate::b1c::run_b1c(case, mutate).expect("a2emu65 b1c driver run");
    require(r.checks.fdstat_bank1, "b1c:fdstat_bank1", "fdstat from bank 1 result/err mismatch");
    require(r.checks.fdstat_bank2_restore, "b1c:fdstat_bank2_restore", "fdstat from bank 2 result/bank mismatch");
    require(r.checks.dup2_inval, "b1c:dup2_inval", "dup2 ERR_INVAL path mismatch");
    require(r.checks.dup2_bank_restore, "b1c:dup2_bank_restore", "dup2 entry bank not restored");
    require(r.checks.dup2set_col, "b1c:dup2set_col", "dup2_set fd column write missing");
    require(r.checks.pool_init_cells, "b1c:pool_init_cells", "POOL_INIT vector cells != island entries");
    require(r.checks.pool_init_bank, "b1c:pool_init_bank", "POOL_INIT entry bank not restored");
    require(r.checks.sig_zro_row, "b1c:sig_zro_row", "PRC_SIG_ZRO did not zero its row");
    require(r.checks.sig_tst_flags, "b1c:sig_tst_flags", "PRC_SIG_TST carry sequence != clear/set/clear");
    require(r.checks.sig_dsp_actions, "b1c:sig_dsp_actions", "PRC_SIG_DSP DFL/IGN/CATCH mismatch");
    require(r.checks.sigpend_result, "b1c:sigpend_result", "PRC_SIGPEND result/pending mismatch");
    require(r.checks.signal_model, "b1c:signal_model", "PRC_SIGNAL previous action / row bits != model");
    require(r.checks.sig_inh_copy, "b1c:sig_inh_copy", "PRC_SIG_INH did not copy the IGN bytes");
    require(r.checks.pstat_model, "b1c:pstat_model", "PRC_PSTAT buffer != planted PCB record");
    require(r.checks.irq_window_ok, "b1c:irq_window_ok", "IRQ-window run differs from the uninterrupted baseline");
    require(r.checks.irq_bad_clear, "b1c:irq_bad_clear", "IRQ handler BAD flag set");
    require(
        r.status_line.starts_with("HALT="),
        "b1c:driver_halt",
        "a2emu65 did not halt at the halt pc",
    );
}

/// SSC flow-control oracle (A2-1116, 0026 update A2-1127): drops first,
/// so the pre-0026 mutation reports `ssc:no_drop`; then conservation, the
/// ring capacity, the write-window hold and read-window release, the
/// A2-1106 water rule, and 2x identical replay.
pub fn assert_ssc_case(case: &SscCase, mutate: bool) {
    let r = crate::ssc::run_ssc(case, mutate).expect("ssc model run");
    require(r.checks.no_drop, "ssc:no_drop", "a byte was dropped (NET_STATB+4)");
    require(r.checks.conservation, "ssc:conservation", "taken + drops != delivered");
    require(r.checks.ring_cap, "ssc:ring_cap", "ring exceeded its 255-byte capacity");
    require(r.checks.tx_hold, "ssc:tx_hold", "a masked write window did not hold the sender");
    require(r.checks.window_release, "ssc:window_release", "a read window did not release via SER_FREE");
    require(r.checks.water_hold, "ssc:water_hold", "no RTS hold at the high water");
    require(r.replay_identical, "ssc:replay", "two identical replays diverged");
}

/// RamWorks layout oracle (A2-1121): range/disjointness first, so the
/// pre-P5.2 hard-coded placement reports `ramworks:in_range` on a
/// smaller card; then conservation, the top-relative rules, the free-list
/// cap and the `$52-$54` plane.
pub fn assert_ramworks_case(case: &RamworksCase, mutate: bool) {
    let r = crate::ramworks::run_ramworks(case, mutate).expect("ramworks model run");
    require(r.checks.in_range, "ramworks:in_range", "a named bank is out of range");
    require(r.checks.disjoint, "ramworks:disjoint", "a bank carries two reservations");
    require(r.checks.conservation, "ramworks:conservation", "the partition does not cover 0..N");
    require(r.checks.vfs_top, "ramworks:vfs_top", "the VFS is not the top bank");
    require(r.checks.tmpfs_rule, "ramworks:tmpfs_rule", "tmpfs placement/auto-disable mismatch");
    require(r.checks.free_cap, "ramworks:free_cap", "free list exceeds PBP_FLCAP");
    require(r.checks.plane, "ramworks:plane", "the $52-$54 placement plane is wrong");
    require(r.checks.min_banks, "ramworks:min_banks", "below the A2K_MIN_BANKS floor");
    require(r.replay_identical, "ramworks:replay", "two identical placements diverged");
}

/// P5.1 runlevel oracle (A2-1127): the real `rc_conf.h` must parse the
/// rendered conf, resolve the boot level the way `service.c` does, and
/// agree with the model on every boot-effective ENABLE_*; the mutated
/// preset header reports `runlevel:enables`.
pub fn assert_runlevel_case(case: &RunlevelCase, mutate: bool) {
    let r = crate::runlevel::run_runlevel(case, mutate).expect("runlevel driver run");
    require(r.checks.rc_ok, "runlevel:rc_ok", "rc_conf_parse rejected the rendered rc.conf");
    require(r.checks.boot_level, "runlevel:boot_level", "boot runlevel resolution != model");
    require(r.checks.enables, "runlevel:enables", "boot-effective ENABLE_* != model");
    require(r.checks.replay_identical, "runlevel:replay", "two identical driver runs diverged");
}

/// P4.11a kstat_mask oracle (A2-1128): the batched `SYS_KSTAT` op 2 mask
/// must equal a full 48-slot scan, keep slot 0 / slot 47 on the patch's
/// bit order, count exactly the live slots, and replay identically. The
/// mutation is the off-by-one rotation (`kstat_mask:equivalent`).
pub fn assert_kstat_mask_case(case: &KstatMaskCase, mutate: bool) {
    let r = crate::kstat_mask::run_kstat_mask(case, mutate).expect("kstat_mask model run");
    require(r.checks.equivalent, "kstat_mask:equivalent", "batched mask != 48-slot reference scan");
    require(r.checks.slot0, "kstat_mask:slot0", "slot 0 is not bit 0 of byte 0");
    require(r.checks.top_byte, "kstat_mask:top_byte", "slot 47 is not bit 7 of byte 5");
    require(r.checks.count, "kstat_mask:count", "live count != popcount(mask)");
    require(r.checks.replay_identical, "kstat_mask:replay", "two identical model runs diverged");
}

/// P4.6 doas oracle (A2-1128): the real `doas_core.h` parser/matcher must
/// agree with the transcription per line, per rule, on the first match
/// and the resulting decision, and on the total match count. The
/// mutation flips `doas_first` to last-match (`doas:first_match`).
pub fn assert_doas_case(case: &DoasCase, mutate: bool) {
    let r = crate::doas::run_doas(case, mutate).expect("doas driver run");
    require(r.checks.parse_lines, "doas:parse", "per-line parse result != model");
    require(r.checks.rule_fields, "doas:fields", "parsed rule fields != model");
    require(r.checks.first_match, "doas:first_match", "first matching rule != model");
    require(r.checks.decision, "doas:decision", "action/nopass decision != model");
    require(r.checks.nmatch, "doas:nmatch", "matching rule count != model");
    require(r.checks.replay_identical, "doas:replay", "two identical driver runs diverged");
}

/// P3.3/P4.6 zx02 oracle (A2-1130): the real `unzx02_core.h` decoder must
/// round-trip every EOS plan byte-for-byte and agree with the transcription
/// on every stream (including truncated/corrupt ones). The mutation is the
/// off-by-one back-reference offset (`zx02:model`).
pub fn assert_zx02_case(plan: &Zx02Plan, mutate: bool) {
    let r = crate::zx02::run_zx02(plan, mutate).expect("zx02 driver run");
    require(r.checks.roundtrip, "zx02:roundtrip", "clean decoder did not reproduce the intended payload");
    require(r.checks.model, "zx02:model", "driver decode != reference decode");
    require(r.checks.replay_identical, "zx02:replay", "two identical driver runs diverged");
}

/// P4.7 pkg oracle (A2-1130): the real `pkg.c` must parse each cache file,
/// merge them in order, and upgrade `installed.txt` exactly as the
/// transcription predicts (rc, final database, final bindir). The primary
/// mutation disables the SHA-256 verify (`pkg:rc`/`pkg:bin`/`pkg:db`).
pub fn assert_pkg_case(case: &PkgCase, mutate: bool) {
    let r = crate::pkg::run_pkg(case, mutate).expect("pkg driver run");
    require(r.checks.parse, "pkg:parse", "per-file index parse != model");
    require(r.checks.merge, "pkg:merge", "merged cache entries != model");
    require(r.checks.rc, "pkg:rc", "cmd_upgrade exit status != model");
    require(r.checks.db, "pkg:db", "final installed.txt != model");
    require(r.checks.bin, "pkg:bin", "final bindir contents != model");
    require(r.checks.replay_identical, "pkg:replay", "two identical driver runs diverged");
}
