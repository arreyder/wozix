//! A2-1128: P4.11a kstat_mask slice — the batched 48-bit live mask must
//! equal a full 48-slot scan over arbitrary spawn/zombie/reap/reuse
//! schedules (slot 0, byte boundaries, slot 47), with the two wrong
//! scans as mutation controls (off-by-one rotation, dropped top byte),
//! a shrinker, and 2x identical concrete replay.

use a2_ephyra_adapter::case::{KstatMaskCase, PcbOp, kstat_mask_gen};
use a2_ephyra_adapter::kstat_mask::{MaskMode, live_slots, mask_reference, run_kstat_mask, run_kstat_mask_mode, table};
use a2_ephyra_adapter::oracle::assert_kstat_mask_case;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(ops: Vec<PcbOp>) -> KstatMaskCase {
    KstatMaskCase { ops }
}

fn run(c: &KstatMaskCase) -> a2_ephyra_adapter::kstat_mask::KstatMaskResult {
    run_kstat_mask(c, false).expect("model run")
}

#[test]
fn kstat_mask_boundaries_and_schedule_pins() {
    // Empty table: all zero, count 0.
    let empty = run(&case(vec![]));
    assert!(empty.passed);
    assert_eq!(empty.mask, vec![0; 6]);

    // Slot 0 -> bit 0 of byte 0; slot 7 -> bit 7 (the patch's order).
    let p0 = run(&case(vec![PcbOp::Spawn { slot: 0, state: 1 }]));
    assert_eq!(p0.mask, vec![0x01, 0, 0, 0, 0, 0]);
    let p7 = run(&case(vec![PcbOp::Spawn { slot: 7, state: 1 }]));
    assert_eq!(p7.mask, vec![0x80, 0, 0, 0, 0, 0]);
    // Byte boundary: slot 8 is bit 0 of byte 1.
    let p8 = run(&case(vec![PcbOp::Spawn { slot: 8, state: 1 }]));
    assert_eq!(p8.mask, vec![0x00, 0x01, 0, 0, 0, 0]);
    // Top slot: slot 47 is bit 7 of byte 5.
    let p47 = run(&case(vec![PcbOp::Spawn { slot: 47, state: 1 }]));
    assert_eq!(p47.mask, vec![0, 0, 0, 0, 0, 0x80]);
    assert!(p47.checks.top_byte, "slot 47 must be the top mask bit");

    // Every byte boundary pair: slots 8g and 8g+7 are bits 0 and 7.
    let spread: Vec<PcbOp> = [0u8, 7, 8, 15, 16, 23, 24, 31, 32, 39, 40, 47]
        .iter()
        .map(|s| PcbOp::Spawn { slot: *s, state: 1 })
        .collect();
    let r = run(&case(spread));
    assert_eq!(r.mask, vec![0x81; 6]);
    assert_eq!(r.count, 12);
    assert_eq!(r.live, vec![0, 7, 8, 15, 16, 23, 24, 31, 32, 39, 40, 47]);

    // Full table: all ones, count 48.
    let full: Vec<PcbOp> = (0..48u8).map(|s| PcbOp::Spawn { slot: s, state: 1 }).collect();
    let f = run(&case(full));
    assert_eq!(f.mask, vec![0xFF; 6]);
    assert_eq!(f.count, 48);
    assert!(f.checks.equivalent, "batched mask must equal the reference");

    // Zombies and stopped slots are LIVE (state != PCB_UNUSED); a reaped
    // slot is not. Spawn -> Zombie -> Reap -> Spawn is slot reuse.
    let sched = run(&case(vec![
        PcbOp::Spawn { slot: 0, state: 1 },
        PcbOp::Spawn { slot: 7, state: 4 }, // zombie
        PcbOp::Zombie { slot: 0 },
        PcbOp::Reap { slot: 7 },
        PcbOp::Spawn { slot: 0, state: 5 }, // reuse after reap
        PcbOp::SpawnNext { state: 3 },      // lowest unused = slot 1
    ]));
    assert_eq!(sched.live, vec![0, 1]);
    assert_eq!(sched.mask, vec![0x03, 0, 0, 0, 0, 0]);
    assert!(sched.checks.equivalent && sched.checks.count);
}

#[test]
fn kstat_mask_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        PcbOp::Spawn { slot: 47, state: 5 },
        PcbOp::SpawnNext { state: 2 },
        PcbOp::Reap { slot: 8 },
    ]);
    let cands = kstat_mask_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate {cand:?} not smaller");
        assert!(cand.in_support(), "candidate {cand:?} out of support");
    }
}

#[test]
fn kstat_mask_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2113A)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("kstat_mask_shrink"),
        kstat_mask_gen(),
        |c: &KstatMaskCase| c.in_support(),
        |c: &KstatMaskCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("kstat_mask_mutate"),
        kstat_mask_gen(),
        |c: &KstatMaskCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn kstat_mask_property() {
    let config = Config::default()
        .name("kstat_mask_contract")
        .seed(0xA2113B)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, kstat_mask_gen(), |c: KstatMaskCase| {
        if c.in_support() {
            assert_kstat_mask_case(&c, false);
        }
    });
    assert!(report.passed(), "kstat_mask property failed:\n{report}");
}

/// Mandatory negative control: the off-by-one rotation (`Shift`) and the
/// dropped top byte (`TopByte`) must both be caught; clean passes, two
/// concrete mutated replays are identical, and the search shrinks to the
/// single minimal spawn.
#[test]
fn kstat_mask_mutation_negative_control() {
    let pinned = case(vec![
        PcbOp::Spawn { slot: 0, state: 1 },
        PcbOp::Spawn { slot: 47, state: 1 },
    ]);

    let clean = run(&pinned);
    assert!(clean.passed, "unmutated case must pass: {clean:?}");
    assert_eq!(clean.mask, vec![0x01, 0, 0, 0, 0, 0x80]);

    // Off-by-one rotation: the first slot of a group lands on bit 7.
    let shifted = run_kstat_mask(&pinned, true).expect("shifted run");
    assert!(!shifted.passed, "shifted case must fail");
    assert_eq!(shifted.failure_signature.as_deref(), Some("kstat_mask:equivalent"));
    assert_ne!(shifted.mask, clean.mask);

    // Dropped top byte: slots 40-47 vanish.
    let top = run_kstat_mask_mode(&pinned, MaskMode::TopByte).expect("top-byte run");
    assert!(!top.passed, "top-byte case must fail");
    assert_eq!(top.mask[5], 0, "the top byte is dropped");
    // A slot-47-only case is exactly what TopByte loses.
    let only47 = case(vec![PcbOp::Spawn { slot: 47, state: 1 }]);
    assert!(run(&only47).passed);
    assert_eq!(
        run_kstat_mask_mode(&only47, MaskMode::TopByte).unwrap().failure_signature.as_deref(),
        Some("kstat_mask:equivalent")
    );
    // No live slots: neither mutation diverges.
    assert!(run_kstat_mask(&case(vec![]), true).unwrap().passed);
    assert!(run_kstat_mask_mode(&case(vec![]), MaskMode::TopByte).unwrap().passed);

    // 2x identical concrete replay of the mutated model.
    let replay1 = run_kstat_mask(&pinned, true).expect("replay 1");
    let replay2 = run_kstat_mask(&pinned, true).expect("replay 2");
    assert_eq!(replay1.mask, replay2.mask);
    assert_eq!(replay1.count, replay2.count);
    assert!(shifted.checks.equivalent == false);

    // The clean reference scan and the clean patch agree on the raw table.
    let t = table(&pinned);
    assert_eq!(mask_reference(&t).0.to_vec(), clean.mask);
    assert_eq!(live_slots(&pinned), vec![0, 47]);

    // Search under mutation: shrinks to the single minimal spawn.
    let config = Config::default()
        .name("kstat_mask_mutation_control")
        .seed(0xA2113C)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, kstat_mask_gen(), |km: KstatMaskCase| {
        if !km.in_support() {
            return;
        }
        let res = run_kstat_mask(&km, true).expect("model run");
        if !res.passed {
            assert_kstat_mask_case(&km, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(
        debug.contains("ops: [Spawn { slot: 0, state: 1 }]"),
        "shrunk counterexample must be the single minimal spawn, got {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"kstat_mask:equivalent"),
        "expected kstat_mask:equivalent signature, got {signatures:?} (report: {report})"
    );
}
