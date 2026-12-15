//! A2-1109: P4.10c expanded LC bank-1 island slice — property search over
//! the fixture's parm axes, an in-island IRQ sweep, and the deliberate
//! mutation negative control (temp island copy: the `B1_PSTAT` vector
//! retargeted at `B1_FDSTAT`) with 2x concrete replay and shrinker search.
//!
//! Artifacts resolve via `A2_B1C_*` env vars, this worktree's
//! `build/direct`, or the sibling `a2-1090/build/direct` tree (read-only).

use a2_ephyra_adapter::b1c::{b1c_artifacts, island_labels, run_b1c};
use a2_ephyra_adapter::case::{B1cCase, b1c_gen};
use a2_ephyra_adapter::oracle::assert_b1c_case;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fixed_case() -> B1cCase {
    B1cCase { pstat_slot: 0, signo: 1, action: 2, irq_offset: Some(600) }
}

#[test]
fn b1c_artifacts_resolve() {
    let a = b1c_artifacts().expect("b1c artifacts must resolve (env, build/direct, or sibling a2-1090)");
    assert!(a.kernel.exists() && a.bank1_bin.exists() && a.bank1_lbl.exists());
    let l = island_labels(&a).expect("island labels must parse");
    for (name, v) in [("addbank", l.pool_addbank), ("release", l.pool_release), ("syscall", l.pool_syscall)] {
        assert!((0xD000..0xE000).contains(&v), "{name} = ${v:04X} outside the island");
    }
}

#[test]
fn b1c_shrink_candidates_are_bounded_and_smaller() {
    let case = B1cCase { pstat_slot: 63, signo: 15, action: 0, irq_offset: Some(1300) };
    let cands = b1c_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate {c:?} not smaller");
        assert!(c.in_support(), "candidate {c:?} out of support");
    }
}

#[test]
fn b1c_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21109)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("b1c_shrink"),
        b1c_gen(),
        |c: &B1cCase| c.in_support(),
        |c: &B1cCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("b1c_mutate"),
        b1c_gen(),
        |c: &B1cCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn b1c_property() {
    let config = Config::default()
        .name("b1c_expanded_island")
        .seed(0xA2110C)
        .tests(24)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, b1c_gen(), |case: B1cCase| {
        assert_b1c_case(&case, false);
    });
    assert!(report.passed(), "P4.10c island property failed:\n{report}");
}

#[test]
fn b1c_irq_sweep_inside_island() {
    // Sweep the island window: every run passes and at least one interrupt
    // lands inside $D0xx-$D5xx (the handler's INSIDE flag) — proving
    // survival is exercised, not vacuous.
    let mut inside = 0;
    let mut taken = 0;
    for off in (0u32..=1300).step_by(25) {
        let case = B1cCase { irq_offset: Some(off), ..fixed_case() };
        let r = run_b1c(&case, false).expect("b1c irq sweep run");
        assert!(r.passed, "irq offset {off} must pass: {r:?}");
        if r.inside {
            inside += 1;
            assert_eq!(r.irqs, 1, "in-island interrupt must be taken exactly once at offset {off}");
        }
        taken += (r.irqs >= 1) as u32;
    }
    assert!(taken >= 10, "expected interrupts to be taken, got {taken}");
    assert!(inside >= 3, "expected several in-island interrupts across the sweep, got {inside}");
}

/// Mandatory negative control: the retargeted PSTAT vector must fail
/// `b1c:pstat_model`, reproduce identically on two concrete replays,
/// shrink to the minimal case, and pass unmutated at the same case.
#[test]
fn b1c_mutation_negative_control() {
    let case = fixed_case();

    let clean = run_b1c(&case, false).expect("clean b1c run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");

    let mutated = run_b1c(&case, true).expect("mutated b1c run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("b1c:pstat_model"),
        "mutated signature: {mutated:?}"
    );

    let replay1 = run_b1c(&case, true).expect("replay 1");
    let replay2 = run_b1c(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.cycles, replay2.cycles);
    assert_eq!(replay1.res, replay2.res);
    assert_eq!(replay1.annex, replay2.annex);
    assert_eq!(replay1.pstat_buf, replay2.pstat_buf);

    // Search under mutation: shrinks to the minimal parm axes.
    let config = Config::default()
        .name("b1c_mutation_control")
        .seed(0xA2110D)
        .tests(24)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, b1c_gen(), |c: B1cCase| {
        let res = run_b1c(&c, true).expect("driver run");
        if !res.passed {
            assert_b1c_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(
        debug.contains("pstat_slot: 0") && debug.contains("signo: 1") && debug.contains("action: 2"),
        "shrunk counterexample must reach the minimal axes, got {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"b1c:pstat_model"),
        "expected b1c:pstat_model signature, got {signatures:?} (report: {report})"
    );
}
