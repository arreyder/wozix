//! ROCK-P1a vertical slice: COPYIN/COPYOUT properties over generated cases,
//! shrinker/mutator verification, the deliberate-mutation negative control
//! with 2x concrete replay, and the LSEG2/LC Bank-1 window check.
//!
//! Artifacts resolve via env vars, this worktree's `build/direct/…`, or the
//! sibling `a2-1065` build tree (see `driver::artifacts`). Missing artifacts
//! fail the tests with a named error rather than skipping silently.

use a2_ephyra_adapter::case::{CardState, CopyCase, Direction, copy_gen};
use a2_ephyra_adapter::driver::{artifacts, run_case, run_copyin, run_lseg2_window};
use a2_ephyra_adapter::oracle::assert_case;
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fixed_case(direction: Direction) -> CopyCase {
    CopyCase {
        direction,
        length: 200,
        src_offset: 0,
        dst_offset: 0,
        card_state: CardState::Ram1,
        bank: 3,
        irq_at_cycle: None,
        data_seed: 7,
    }
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    // Regression (A2-1089 OOM): the shrinker must emit one-step candidates
    // only. Ephyra's verifier collects all visited candidates, so a
    // recursive shrinker expands exponentially (49 GiB RSS observed).
    use ephyra::Gen as _;
    let case = CopyCase {
        direction: Direction::CopyIn,
        length: 600,
        src_offset: 200,
        dst_offset: 100,
        card_state: CardState::Rom,
        bank: 7,
        irq_at_cycle: Some(1234),
        data_seed: 99,
    };
    let cands = copy_gen(Direction::CopyIn).shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate {c:?} not smaller");
        assert!(c.in_support(), "candidate {c:?} out of support");
    }
}

#[test]
fn artifacts_resolve() {
    artifacts().expect("direct-image artifacts must resolve (env, build/direct, or sibling a2-1065)");
}

#[test]
fn copyin_property() {
    let config = Config::default()
        .name("copyin_copyout_abi")
        .seed(0xA21088)
        .tests(60)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, copy_gen(Direction::CopyIn), |case: CopyCase| {
        assert_case(&case, false);
    });
    assert!(report.passed(), "copyin property failed:\n{report}");
}

#[test]
fn copyout_property() {
    let config = Config::default()
        .name("copyout_abi")
        .seed(0xA21089)
        .tests(60)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, copy_gen(Direction::CopyOut), |case: CopyCase| {
        assert_case(&case, false);
    });
    assert!(report.passed(), "copyout property failed:\n{report}");
}

#[test]
fn shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2108A)
        .tests(300)
        .budget(Duration::from_secs(120))
        .no_regressions();
    for direction in [Direction::CopyIn, Direction::CopyOut] {
        let shrunk = check_shrinker(
            &config.clone().name(format!("shrink_{direction:?}")),
            copy_gen(direction),
            |c: &CopyCase| c.in_support(),
            |c: &CopyCase| c.size(),
        );
        assert!(shrunk.passed(), "check_shrinker failed for {direction:?}:\n{shrunk}");
        let mutated = check_mutator(
            &config.clone().name(format!("mutate_{direction:?}")),
            copy_gen(direction),
            |c: &CopyCase| c.in_support(),
        );
        assert!(mutated.passed(), "check_mutator failed for {direction:?}:\n{mutated}");
    }
}

/// Mandatory negative control (plan §4): the mutated LC copy must fail with
/// `copyin:err_cell`, reproduce identically on two concrete replays, shrink
/// to at most 8 bytes under the Ephyra search, and pass unmutated at the
/// exact same seed/case.
#[test]
fn mutation_negative_control() {
    let case = fixed_case(Direction::CopyIn);

    // Same case, unmutated: passes.
    let clean = run_copyin(&case, false).expect("clean copyin run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");

    // Mutated: fails specifically at the error cell.
    let mutated = run_copyin(&case, true).expect("mutated copyin run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("copyin:err_cell"),
        "mutated case signature: {mutated:?}"
    );
    assert_eq!(mutated.checks.err_cell, 0xAA, "preset error cell survives the mutated store");

    // Concrete replay, twice: identical verdict, signature, and cycles.
    let replay1 = run_copyin(&case, true).expect("replay 1");
    let replay2 = run_copyin(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.cycles, replay2.cycles, "cycle counts must be deterministic");
    assert_eq!(replay1.checks.err_cell, replay2.checks.err_cell);

    // Search under mutation: Ephyra must find the failure, name it, and
    // shrink the counterexample to at most 8 bytes of length.
    let config = Config::default()
        .name("copyin_mutation_control")
        .seed(0xA2108B)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, copy_gen(Direction::CopyIn), |c: CopyCase| {
        let res = run_case(&c, true).expect("driver run");
        if !res.passed {
            assert_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    let length = extract_length(&debug).unwrap_or_else(|| panic!("no length in counterexample debug: {debug}"));
    assert!(
        length <= 8,
        "shrunk counterexample length must be <= 8 bytes, got {length} from {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"copyin:err_cell"),
        "expected copyin:err_cell signature, got {signatures:?} (report: {report})"
    );
}

fn extract_length(debug: &str) -> Option<u16> {
    // Counterexample Debug renders CopyCase fields in declaration order.
    let start = debug.find("length:")? + "length:".len();
    let num: String = debug[start..].trim_start().chars().take_while(|c| c.is_ascii_digit()).collect();
    num.parse().ok()
}

#[test]
fn lseg2_bank_windows() {
    let arts = artifacts().expect("artifacts");
    let image = std::fs::read(&arts.lseg2).expect("read LSEG2 image");
    assert_eq!(image.len(), 1024);

    let bank2 = run_lseg2_window(true).expect("bank 2 window run");
    assert_eq!(bank2, image, "bank-2 $D000 window must read back the LSEG2 image");

    let bank1 = run_lseg2_window(false).expect("bank 1 window run");
    assert_ne!(bank1, image, "bank-1 $D000 window must not alias the bank-2 image");

    // Determinism: same selection again, identical bytes.
    let bank2_again = run_lseg2_window(true).expect("bank 2 window rerun");
    assert_eq!(bank2_again, bank2);
}
