//! A2-1109: `KSEG_CALL` / `KSTAT_MASK` IRQ-safety slice — property search
//! over generated annex state tables, an IRQ-offset sweep proving the
//! handler never observes RAMRD aux, and the deliberate-mutation negative
//! control (temp KSEG copy: active-path `ror` -> `lsr`) with 2x concrete
//! replay and shrinker search.
//!
//! Artifacts resolve via `A2_KSTAT_*` env vars, this worktree's
//! `build/direct`, or the sibling `a2-1103/build/direct` tree (read-only).

use a2_ephyra_adapter::case::{KstatCase, kstat_gen};
use a2_ephyra_adapter::kstat::{kstat_artifacts, run_kstat};
use a2_ephyra_adapter::oracle::assert_kstat_case;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fixed_case() -> KstatCase {
    let mut states = vec![0u8; 48];
    states[0] = 2; // idle
    states[1] = 1; // init
    states[7] = 4; // a zombie
    KstatCase { states, irq_offset: Some(600) }
}

#[test]
fn kstat_artifacts_resolve() {
    let a = kstat_artifacts().expect("kstat artifacts must resolve (env, build/direct, or sibling a2-1103)");
    assert!(a.kernel.exists() && a.kseg.exists(), "kernel/KSEG must exist");
}

#[test]
fn kstat_shrink_candidates_are_bounded_and_smaller() {
    let mut states = vec![1u8; 48];
    states[5] = 0;
    let case = KstatCase { states, irq_offset: Some(2999) };
    let cands = kstat_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate {c:?} not smaller");
        assert!(c.in_support(), "candidate {c:?} out of support");
    }
}

#[test]
fn kstat_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21109)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("kstat_shrink"),
        kstat_gen(),
        |c: &KstatCase| c.in_support(),
        |c: &KstatCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("kstat_mutate"),
        kstat_gen(),
        |c: &KstatCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn kstat_property() {
    let config = Config::default()
        .name("kstat_mask_parity")
        .seed(0xA2110A)
        .tests(30)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, kstat_gen(), |case: KstatCase| {
        assert_kstat_case(&case, false);
    });
    assert!(report.passed(), "KSTAT_MASK property failed:\n{report}");
}

#[test]
fn kstat_irq_sweep_never_ramrd_aux() {
    // Sweep the op-2 window: every run passes, the handler never observes
    // RAMRD aux, and at least one injection is taken (the fixture's `cli`
    // makes pending IRQs fire before the call).
    let mut taken = 0;
    // a2emu65 drops an injection that lands in a masked stretch (the
    // KSEG call window is SEI-masked by design); the sweep steps finely
    // enough to also hit the enabled stretches around it.
    for off in (0u32..=2800).step_by(25) {
        let case = KstatCase { states: fixed_case().states, irq_offset: Some(off) };
        let r = run_kstat(&case, false).expect("kstat irq sweep run");
        assert!(r.passed, "irq offset {off} must pass: {r:?}");
        assert_eq!(r.irq_counts[1], 0, "handler observed RAMRD aux at offset {off}");
        taken += (r.irq_counts[0] >= 1) as u32;
    }
    assert!(taken >= 4, "expected the sweep to take interrupts, got {taken}");
}

/// Mandatory negative control: the mutated KSEG `ror` must fail
/// `kstat:mask_parity`, reproduce identically on two concrete replays,
/// shrink to the minimal live-slot case, and pass unmutated at the same
/// case.
#[test]
fn kstat_mutation_negative_control() {
    let case = fixed_case();

    let clean = run_kstat(&case, false).expect("clean kstat run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");

    let mutated = run_kstat(&case, true).expect("mutated kstat run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("kstat:mask_parity"),
        "mutated signature: {mutated:?}"
    );
    assert_eq!(mutated.mask.get(6), Some(&3), "count still reports three live slots");

    let replay1 = run_kstat(&case, true).expect("replay 1");
    let replay2 = run_kstat(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.cycles, replay2.cycles);
    assert_eq!(replay1.mask, replay2.mask);
    assert_eq!(replay1.op1, replay2.op1);

    // Search under mutation: shrinks to a single live slot, no IRQ.
    let config = Config::default()
        .name("kstat_mutation_control")
        .seed(0xA2110B)
        .tests(30)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, kstat_gen(), |c: KstatCase| {
        let res = run_kstat(&c, true).expect("driver run");
        if !res.passed {
            assert_kstat_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(
        debug.contains("irq_offset: None"),
        "shrunk counterexample must drop the IRQ axis, got {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"kstat:mask_parity"),
        "expected kstat:mask_parity signature, got {signatures:?} (report: {report})"
    );
}
