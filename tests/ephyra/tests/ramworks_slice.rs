//! A2-1121: RamWorks top-relative bank-layout slice — property search over
//! probed bank counts, the P5.2 edge cases, and the deliberate-mutation
//! negative control (pre-P5.2 hard-coded Bank-59/Bank-58 placement) with
//! 2x identical replay and a shrinker search.

use a2_ephyra_adapter::case::{RamworksCase, ramworks_gen};
use a2_ephyra_adapter::oracle::assert_ramworks_case;
use a2_ephyra_adapter::ramworks::{
    A2K_TMPFS_BANKS, A2K_TMPFS_NONE, TMPFS_BANK_HARD, VFS_BANK_HARD, layout, run_ramworks,
};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(banks: u16, tmpfs_build: bool) -> RamworksCase {
    RamworksCase { banks, tmpfs_build }
}

#[test]
fn ramworks_shrink_candidates_are_bounded_and_smaller() {
    let c = case(128, true);
    let cands = ramworks_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate {cand:?} not smaller");
        assert!(cand.in_support(), "candidate {cand:?} out of support");
    }
}

#[test]
fn ramworks_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21121)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("ramworks_shrink"),
        ramworks_gen(),
        |c: &RamworksCase| c.in_support(),
        |c: &RamworksCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("ramworks_mutate"),
        ramworks_gen(),
        |c: &RamworksCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn ramworks_property() {
    let config = Config::default()
        .name("ramworks_layout")
        .seed(0xA21122)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, ramworks_gen(), |c: RamworksCase| {
        assert_ramworks_case(&c, false);
    });
    assert!(report.passed(), "RamWorks layout property failed:\n{report}");
}

#[test]
fn ramworks_edge_case_layouts() {
    // The A2-1122 gate's pins: N=4 (tmpfs off, plane 3/$FF/3), N=7 (tmpfs
    // off), N=8 (tmpfs = 5), and the assignment's N=16/64/non-power-of-two.
    let four = layout(&case(4, true), false);
    assert_eq!(four.vfs, 3);
    assert_eq!(four.tmpfs, None);
    assert_eq!(four.park, 2);
    assert_eq!((four.cur, A2K_TMPFS_NONE, four.vfs), (3, 0xFF, 3));
    assert_eq!(four.free_list, vec![2]);

    let seven = layout(&case(7, true), false);
    assert_eq!((seven.vfs, seven.tmpfs), (6, None));

    let eight = layout(&case(8, true), false);
    assert_eq!((eight.vfs, eight.tmpfs, eight.park), (7, Some(5), 6));

    let sixteen = layout(&case(16, false), false);
    assert_eq!((sixteen.vfs, sixteen.tmpfs), (15, None));
    assert_eq!(sixteen.free_list.first(), Some(&2));
    assert_eq!(sixteen.free_list.last(), Some(&14));
    assert_eq!(sixteen.free_list.len(), 13);

    let sixty_four = layout(&case(64, true), false);
    assert_eq!((sixty_four.vfs, sixty_four.tmpfs, sixty_four.park), (63, Some(61), 62));
    assert!(sixty_four.free_list.len() <= 46);
    assert!(sixty_four.pool.len() > 0, "overflow banks join the pool");

    // Non-power-of-two probes still partition every bank exactly once.
    for banks in [5u16, 9, 13, 37, 63, 127] {
        let l = layout(&case(banks, banks >= A2K_TMPFS_BANKS), false);
        let mut seen = std::collections::BTreeSet::new();
        for (_, b) in l.partition() {
            assert!(seen.insert(b), "bank {b} assigned twice at N={banks}");
        }
        assert_eq!(seen.len(), banks as usize, "N={banks} uncovered banks");
    }
}

/// Mandatory negative control: the pre-P5.2 hard-coded placement must fail
/// `ramworks:in_range` on a smaller card, reproduce identically on two
/// concrete replays, shrink to `A2K_MIN_BANKS`, and pass unmutated.
#[test]
fn ramworks_mutation_negative_control() {
    let c = case(16, true);

    let clean = run_ramworks(&c, false).expect("clean ramworks run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");

    let mutated = run_ramworks(&c, true).expect("mutated ramworks run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("ramworks:in_range"),
        "mutated signature: {mutated:?}"
    );
    assert_eq!(mutated.vfs, VFS_BANK_HARD);
    assert_eq!(mutated.tmpfs, Some(TMPFS_BANK_HARD));

    let replay1 = run_ramworks(&c, true).expect("replay 1");
    let replay2 = run_ramworks(&c, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.vfs, replay2.vfs);
    assert_eq!(replay1.tmpfs, replay2.tmpfs);
    assert!(mutated.replay_identical);

    // Search under mutation: shrinks to the smallest supported card.
    let config = Config::default()
        .name("ramworks_mutation_control")
        .seed(0xA21123)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, ramworks_gen(), |rc: RamworksCase| {
        let res = run_ramworks(&rc, true).expect("model run");
        if !res.passed {
            assert_ramworks_case(&rc, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(debug.contains("banks: 4"), "shrunk counterexample must reach A2K_MIN_BANKS, got {debug}");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"ramworks:in_range"),
        "expected ramworks:in_range signature, got {signatures:?} (report: {report})"
    );
}
