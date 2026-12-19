//! A2-1241: ROCK Slice 32 `a2boot_select` — the P6.10 `a2boot` universal
//! auto-select (`/boot/wozix128` on one aux bank with the `/boot/maux`
//! fallback, manual key 2 never diverted) and the one-bank literal-loader
//! placement arithmetic (`A2K_PARK_BANK`/`A2K_STAGE_LO`/`A2K_VFS_BANK`),
//! differential against an independent Rust reference model.

use a2_ephyra_adapter::a2boot_select::{AbMut, diff_report, run_ab, run_ab_clean};
use a2_ephyra_adapter::case::{AbCase, AbInput, ab_gen};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(inputs: &[(u8, u8, u8)]) -> AbCase {
    AbCase {
        inputs: inputs
            .iter()
            .map(|&(banks, which, wozix)| AbInput { banks, which, wozix })
            .collect(),
    }
}

fn pass(c: &AbCase) {
    match run_ab(c, AbMut::Clean) {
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
fn ab_parity_pins() {
    // The P6.10 decision corners.
    pass(&case(&[
        (1, 0, 1), // one bank + slim image -> /boot/wozix128
        (1, 0, 0), // one bank, no slim image -> /boot/maux
        (1, 1, 1), // manual key 2 -> /boot/maux.old, never diverted
        (1, 2, 1),
        (2, 0, 1), // two banks -> /boot/maux
        (4, 0, 1), // the structural floor -> /boot/maux
        (8, 0, 0),
        (16, 0, 1),
    ]));
    pass(&case(&[(64, 0, 0), (128, 0, 1)]));
    // Manual choices are never diverted, at any bank count.
    for banks in [0u8, 1, 2, 3, 4, 8, 64] {
        pass(&case(&[
            (banks, 1, 0),
            (banks, 1, 1),
            (banks, 2, 0),
            (banks, 2, 1),
        ]));
    }
    // The placement table at every machine size, including the
    // degenerate counts whose wraps stay pinned.
    pass(&case(&[
        (0, 0, 0),
        (1, 0, 1),
        (2, 0, 0),
        (3, 0, 1),
        (4, 0, 0),
        (8, 0, 1),
        (16, 0, 0),
        (64, 0, 1),
    ]));
    // One-bank selection with both slim-image states, plus the guard's
    // refusal below A2K_MIN_BANKS for non-wozix128 picks.
    pass(&case(&[
        (1, 0, 1),
        (1, 0, 0),
        (3, 0, 1),
        (3, 0, 0),
    ]));
}

#[test]
fn ab_mutation_negative_controls() {
    let one = case(&[(1, 0, 1)]);
    pass(&one);
    let r = run_ab(&one, AbMut::NoOneBankAuto).expect("run");
    assert!(!r.passed, "NoOneBankAuto must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("ab:select"), "{r:?}");

    let r = run_ab(&one, AbMut::ParkUnderflow).expect("run");
    assert!(!r.passed, "ParkUnderflow must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("ab:range"), "{r:?}");

    let r = run_ab(&one, AbMut::StageLoWrong).expect("run");
    assert!(!r.passed, "StageLoWrong must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("ab:place"), "{r:?}");

    // The clean replay is byte-identical for a multi-input case.
    let multi = case(&[
        (1, 0, 1),
        (1, 1, 0),
        (4, 0, 0),
        (8, 0, 1),
        (64, 2, 1),
    ]);
    let r = run_ab(&multi, AbMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay, "{r:?}");
}

#[test]
fn ab_shrink_candidates_are_bounded_and_smaller() {
    let c = case(&[(1, 0, 1), (4, 0, 0), (8, 1, 1), (64, 2, 0)]);
    let cands = ephyra::Gen::shrink_candidates(&ab_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn ab_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1241)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("ab_shrink"),
        ab_gen(),
        |c: &AbCase| c.in_support(),
        |c: &AbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("ab_mutate"),
        ab_gen(),
        |c: &AbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn ab_property() {
    let config = Config::default()
        .name("ab_cases")
        .seed(0xA2_1242)
        .tests(100)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, ab_gen(), |case: AbCase| {
        pass(&case);
    });
    assert!(report.passed(), "a2boot_select property failed:\n{report}");
}

#[test]
fn ab_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("ab_mutation")
        .seed(0xA2_1243)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, ab_gen(), |case: AbCase| {
        let res = run_ab_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "ab:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("ab:")),
        "expected an ab signature in {signatures:?}"
    );
}
