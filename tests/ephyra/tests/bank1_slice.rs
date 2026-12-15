//! A2-1092: LC Bank-1 `B1_CALL` ABI & IRQ-timing slice — property search
//! over the `check-direct-bank1.py` fixture axes, an IRQ-offset sweep
//! proving in-island interrupts survive, and the deliberate-mutation
//! negative control (temp kernel copy: `lda $C083` → `lda $C08B` in
//! `B1_CALL`'s bank-2 restore) with 2x concrete replay.
//!
//! Artifacts resolve via `A2_BANK1_*` env vars, this worktree's
//! `build/direct`, or the sibling `a2-1085/build/direct` tree
//! (read-only). Missing artifacts fail with a named error.

use a2_ephyra_adapter::bank1::{bank1_artifacts, cc65_bin, run_b1};
use a2_ephyra_adapter::case::{B1Case, b1_gen};
use a2_ephyra_adapter::oracle::assert_b1_case;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fixed_case() -> B1Case {
    B1Case { oft_type: 3, newfd: 8, irq_offset: Some(100) }
}

#[test]
fn bank1_artifacts_resolve() {
    bank1_artifacts().expect("bank1 artifacts must resolve (env, build/direct, or sibling a2-1085)");
    cc65_bin().expect("ca65/ld65 must resolve (A2_CC65_BIN or a2-1085 toolchain)");
}

#[test]
fn b1_shrink_candidates_are_bounded_and_smaller() {
    // Regression (A2-1089 OOM): one-step candidates only.
    let case = B1Case { oft_type: 0xFF, newfd: 255, irq_offset: Some(880) };
    let cands = b1_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate {c:?} not smaller");
        assert!(c.in_support(), "candidate {c:?} out of support");
    }
}

#[test]
fn b1_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21092)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("b1_shrink"),
        b1_gen(),
        |c: &B1Case| c.in_support(),
        |c: &B1Case| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("b1_mutate"),
        b1_gen(),
        |c: &B1Case| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn b1_property() {
    let config = Config::default()
        .name("b1_call_abi_irq")
        .seed(0xA21093)
        .tests(30)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, b1_gen(), |case: B1Case| {
        assert_b1_case(&case, false);
    });
    assert!(report.passed(), "B1_CALL property failed:\n{report}");
}

#[test]
fn b1_irq_sweep_inside_island() {
    // Sweep the IRQ offset across the whole 900-cycle window: every run
    // passes, and at least one interrupt must land inside the island
    // (the fixture handler's INSIDE flag) — proving survival is exercised,
    // not vacuous.
    let mut inside_count = 0;
    // The in-island window is only a few dozen cycles wide (the Python
    // gate sweeps step 3); use step 2 across 0..=920 so shifted RC1 builds
    // still land multiple interrupts inside the island.
    for off in (0u32..=920).step_by(2) {
        let case = B1Case { oft_type: 3, newfd: 8, irq_offset: Some(off) };
        let r = run_b1(&case, false).expect("b1 irq sweep run");
        assert!(r.passed, "irq offset {off} must pass: {r:?}");
        if r.inside {
            inside_count += 1;
            assert_eq!(r.irqs, 1, "in-island interrupt must be taken exactly once at offset {off}");
        }
    }
    assert!(inside_count >= 3, "expected several in-island interrupts across the sweep, got {inside_count}");
}

/// Mandatory negative control: mutated `B1_CALL` bank-2 restore must fail
/// `b1:bank2_restore`, reproduce identically on two concrete replays,
/// shrink to the minimal case, and pass unmutated at the same case.
#[test]
fn b1_mutation_negative_control() {
    let case = fixed_case();

    let clean = run_b1(&case, false).expect("clean b1 run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");

    let mutated = run_b1(&case, true).expect("mutated b1 run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("b1:bank2_restore"),
        "mutated signature: {mutated:?}"
    );
    assert_eq!(mutated.res.get(4), Some(&0x00), "bank2 entry stays in bank 1 after mutated restore");

    // Concrete replay, twice: identical verdict, signature, cycles, RES.
    let replay1 = run_b1(&case, true).expect("replay 1");
    let replay2 = run_b1(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.cycles, replay2.cycles);
    assert_eq!(replay1.res, replay2.res);

    // Search under mutation: shrinks to the minimal case (size 0 axes).
    let config = Config::default()
        .name("b1_mutation_control")
        .seed(0xA21094)
        .tests(30)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, b1_gen(), |c: B1Case| {
        let res = run_b1(&c, true).expect("driver run");
        if !res.passed {
            assert_b1_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(
        debug.contains("oft_type: 3") && debug.contains("newfd: 8"),
        "shrunk counterexample must reach the minimal axes, got {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"b1:bank2_restore"),
        "expected b1:bank2_restore signature, got {signatures:?} (report: {report})"
    );
}
