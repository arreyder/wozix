//! A2-1236: ROCK Slice 31 `dirty_cycle` — the Minix v2 volume dirty/clean
//! lifecycle (`mx_mount_rw` -> first-mutation dirty mark -> `mx_sync`
//! flush-then-VALID -> unclean drops -> the A2-902 clock stamps) with
//! the pinned guest fsck verdicts and repair implications, differential
//! against an independent Rust reference model. (The dispatch re-used the
//! name `dirty_mount_fsck`; Slice 29 owns the boot-policy half, so this
//! slice is named `dirty_cycle` for the volume-lifecycle half.)

use a2_ephyra_adapter::case::{DcCase, DcOp, dc_gen};
use a2_ephyra_adapter::dirty_cycle::{DcMut, diff_report, run_dc, run_dc_clean};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(ops: Vec<DcOp>) -> DcCase {
    DcCase { ops }
}

fn pass(c: &DcCase) {
    match run_dc(c, DcMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    diff_report(c).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn dc_parity_pins() {
    // A clean lifecycle: write, sync, unclean drop, remount, read back.
    pass(&case(vec![
        DcOp::Now { t: 0x1234_5678 },
        DcOp::Mount,
        DcOp::MkFile { name: 1, data: vec![1, 2, 3, 4] },
        DcOp::Sync,
        DcOp::Drop,
        DcOp::Mount,
        DcOp::Cat { name: 1 },
        DcOp::Stat { name: 1 },
        DcOp::Drop,
    ]));
    // An unclean shutdown marks the volume dirty; the boot check sees it,
    // and the unsynced file is gone after the crash.
    pass(&case(vec![
        DcOp::Mount,
        DcOp::MkFile { name: 2, data: vec![9, 9, 9] },
        DcOp::Drop,
        DcOp::Fsck,
        DcOp::Mount,
        DcOp::Cat { name: 2 },
        DcOp::Sync,
        DcOp::Drop,
        DcOp::Fsck,
    ]));
    // Sync idempotence and the clean/dirty cycle around it.
    pass(&case(vec![
        DcOp::Mount,
        DcOp::Sync,
        DcOp::Sync,
        DcOp::MkFile { name: 3, data: vec![7] },
        DcOp::Sync,
        DcOp::MkFile { name: 4, data: vec![] },
        DcOp::Sync,
        DcOp::Drop,
        DcOp::Mount,
        DcOp::Cat { name: 3 },
        DcOp::Cat { name: 4 },
    ]));
    // Poked dirty/corrupt s_state values: the checker flags, the repair
    // restores 1, and a second check is clean and idempotent.
    for v in [0u8, 2, 0x80, 0xFF] {
        pass(&case(vec![
            DcOp::Poke { off: 1042, val: v },
            DcOp::Poke { off: 1043, val: 0 },
            DcOp::Mount,
            DcOp::Fsck,
            DcOp::Repair,
            DcOp::Fsck,
            DcOp::Repair,
        ]));
    }
    // Bad magic: the mount fails closed, the checker flags the magic, and
    // the repair refuses without writing VALID.
    pass(&case(vec![
        DcOp::Poke { off: 1040, val: 0x34 },
        DcOp::Poke { off: 1041, val: 0x12 },
        DcOp::Mount,
        DcOp::Fsck,
        DcOp::Repair,
        DcOp::Fsck,
    ]));
    // The A2-902 clock: nonzero stamps all three times; a zero top byte
    // leaves them zero.
    for t in [0u32, 1, 0x1234_5678, 0x7F00_0001] {
        pass(&case(vec![
            DcOp::Now { t },
            DcOp::Mount,
            DcOp::MkFile { name: 5, data: vec![1] },
            DcOp::Stat { name: 5 },
            DcOp::Sync,
            DcOp::Stat { name: 5 },
            DcOp::Drop,
        ]));
    }
    // Unmounted guards, missing files and re-creation.
    pass(&case(vec![
        DcOp::Cat { name: 1 },
        DcOp::Stat { name: 1 },
        DcOp::MkFile { name: 1, data: vec![1] },
        DcOp::Sync,
        DcOp::Mount,
        DcOp::Cat { name: 1 },
        DcOp::Stat { name: 6 },
        DcOp::MkFile { name: 1, data: vec![2] },
        DcOp::Drop,
    ]));
}

#[test]
fn dc_mutation_negative_controls() {
    let crash = case(vec![
        DcOp::Mount,
        DcOp::MkFile { name: 1, data: vec![1] },
        DcOp::Drop,
        DcOp::Fsck,
    ]);
    pass(&crash);
    let r = run_dc(&crash, DcMut::NoMarkDirty).expect("run");
    assert!(!r.passed, "NoMarkDirty must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("dc:state"), "{r:?}");

    let r = run_dc(&crash, DcMut::StateNotFault).expect("run");
    assert!(!r.passed, "StateNotFault must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("dc:fsck"), "{r:?}");

    let touch = case(vec![
        DcOp::Now { t: 0x7F00_0001 },
        DcOp::Mount,
        DcOp::MkFile { name: 1, data: vec![1, 2] },
        DcOp::Stat { name: 1 },
    ]);
    pass(&touch);
    let r = run_dc(&touch, DcMut::NoTouch).expect("run");
    assert!(!r.passed, "NoTouch must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("dc:times"), "{r:?}");

    let unfix = case(vec![
        DcOp::Poke { off: 1040, val: 0x34 },
        DcOp::Poke { off: 1041, val: 0x12 },
        DcOp::Poke { off: 1042, val: 0 },
        DcOp::Mount,
        DcOp::Fsck,
        DcOp::Repair,
    ]);
    pass(&unfix);
    let r = run_dc(&unfix, DcMut::UnfixDropped).expect("run");
    assert!(!r.passed, "UnfixDropped must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("dc:repair"), "{r:?}");

    // The clean replay is byte-identical for a multi-op case.
    let multi = case(vec![
        DcOp::Mount,
        DcOp::MkFile { name: 1, data: vec![5; 40] },
        DcOp::Sync,
        DcOp::Drop,
        DcOp::Mount,
        DcOp::Cat { name: 1 },
    ]);
    let r = run_dc(&multi, DcMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay, "{r:?}");
}

#[test]
fn dc_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        DcOp::Mount,
        DcOp::MkFile { name: 1, data: vec![1, 2, 3] },
        DcOp::Fsck,
        DcOp::Sync,
        DcOp::Stat { name: 1 },
    ]);
    let cands = ephyra::Gen::shrink_candidates(&dc_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn dc_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1236)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("dc_shrink"),
        dc_gen(),
        |c: &DcCase| c.in_support(),
        |c: &DcCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("dc_mutate"),
        dc_gen(),
        |c: &DcCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn dc_property() {
    let config = Config::default()
        .name("dc_cases")
        .seed(0xA2_1237)
        .tests(80)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, dc_gen(), |case: DcCase| {
        pass(&case);
    });
    assert!(report.passed(), "dirty_cycle property failed:\n{report}");
}

#[test]
fn dc_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("dc_mutation")
        .seed(0xA2_1238)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, dc_gen(), |case: DcCase| {
        let res = run_dc_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "dc:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("dc:")),
        "expected a dc signature in {signatures:?}"
    );
}
