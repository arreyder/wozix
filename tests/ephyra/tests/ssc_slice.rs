//! A2-1116: SSC masked-TX `SER_SAMPLE` high-water slice — property search
//! over the transcribed ring/RTS model, the fixed-vs-pre-fix differential,
//! and the deliberate-mutation negative control (pre-0024 sampler) with
//! 2x identical replay and a shrinker search.

use a2_ephyra_adapter::case::{SscCase, ssc_gen};
use a2_ephyra_adapter::oracle::assert_ssc_case;
use a2_ephyra_adapter::ssc::{SER_HIWATER, run_ssc, simulate_clean, simulate_prefix};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn killable() -> SscCase {
    // A long masked-TX window with no drains: the pre-0024 sampler walks
    // the ring to 255 and drops; the fixed sampler holds at the water
    // mark and survives.
    SscCase {
        initial_bytes: 200,
        burst: 100,
        window_cycles: 400_000,
        inflight: 0,
        polls: 0,
        drain_per_poll: 0,
        resume_cycles: 0,
        release_level: 0,
    }
}

#[test]
fn ssc_shrink_candidates_are_bounded_and_smaller() {
    let case = SscCase {
        initial_bytes: 250,
        burst: 200,
        window_cycles: 600_000,
        inflight: 4,
        polls: 8,
        drain_per_poll: 64,
        resume_cycles: 5_000,
        release_level: 64,
    };
    let cands = ssc_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate {c:?} not smaller");
        assert!(c.in_support(), "candidate {c:?} out of support");
    }
}

#[test]
fn ssc_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21116)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("ssc_shrink"),
        ssc_gen(),
        |c: &SscCase| c.in_support(),
        |c: &SscCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("ssc_mutate"),
        ssc_gen(),
        |c: &SscCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn ssc_property() {
    let config = Config::default()
        .name("ssc_high_water")
        .seed(0xA21117)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, ssc_gen(), |case: SscCase| {
        assert_ssc_case(&case, false);
    });
    assert!(report.passed(), "SSC property failed:\n{report}");
}

#[test]
fn ssc_fixed_holds_at_water_and_prefix_drops() {
    let case = killable();
    let clean = simulate_clean(&case);
    assert_eq!(clean.drops, 0, "the fixed sampler must not drop: {clean:?}");
    assert!(clean.holds >= 1, "the fixed sampler must hold at the water mark: {clean:?}");
    assert!(
        clean.max_ring
            <= case.initial_bytes.max(SER_HIWATER) + case.inflight as u16 + 1,
        "the ring must stop at the water mark + in-flight allowance: {clean:?}"
    );
    assert_eq!(clean.taken, clean.delivered, "no byte may be lost: {clean:?}");

    let prefix = simulate_prefix(&case);
    assert!(
        prefix.drops > 0,
        "the pre-0024 sampler must reproduce the drop bug: {prefix:?}"
    );
    assert_eq!(
        prefix.taken + prefix.drops,
        prefix.delivered,
        "even the buggy sampler is accounted for: {prefix:?}"
    );
    // A reader draining mid-window can keep even the pre-fix sampler
    // under the ring capacity: the slice covers both regimes. (The short
    // window makes the drains frequent relative to the 1063-cycle
    // character time.)
    let drained = SscCase {
        window_cycles: 20_000,
        polls: 8,
        drain_per_poll: 64,
        ..case
    };
    let prefix_drained = simulate_prefix(&drained);
    assert_eq!(prefix_drained.drops, 0, "drains keep the prefix sampler safe: {prefix_drained:?}");
}

/// Mandatory negative control: the pre-fix sampler must fail
/// `ssc:no_drop`, reproduce identically on two concrete replays, shrink
/// to a no-drain schedule, and pass unmutated at the same case.
#[test]
fn ssc_mutation_negative_control() {
    let case = killable();

    let clean = run_ssc(&case, false).expect("clean ssc run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");

    let mutated = run_ssc(&case, true).expect("mutated ssc run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("ssc:no_drop"),
        "mutated signature: {mutated:?}"
    );
    assert!(mutated.drops > 0, "the pre-fix sampler must drop: {mutated:?}");

    let replay1 = run_ssc(&case, true).expect("replay 1");
    let replay2 = run_ssc(&case, true).expect("replay 2");
    assert_eq!(replay1.trace_hash, replay2.trace_hash);
    assert_eq!(replay1.trace_hash, mutated.trace_hash);
    assert_eq!(replay1.drops, mutated.drops);
    assert!(mutated.replay_identical);

    // Search under mutation: shrinks to a no-drain schedule.
    let config = Config::default()
        .name("ssc_mutation_control")
        .seed(0xA21118)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, ssc_gen(), |c: SscCase| {
        let res = run_ssc(&c, true).expect("model run");
        if !res.passed {
            assert_ssc_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(debug.contains("polls: 0"), "shrunk counterexample must keep no drains, got {debug}");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"ssc:no_drop"),
        "expected ssc:no_drop signature, got {signatures:?} (report: {report})"
    );
}
