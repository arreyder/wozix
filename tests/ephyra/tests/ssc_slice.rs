//! A2-1116/A2-1127: SSC flow-control slice — property search over the
//! transcribed ring/RTS/window model (patch 0026 gating), the
//! fixed-vs-pre-0026 differential, and the deliberate-mutation negative
//! control (released-during-write + sticky hold) with 2x identical replay
//! and a shrinker search.

use a2_ephyra_adapter::case::{SscCase, ssc_gen};
use a2_ephyra_adapter::oracle::assert_ssc_case;
use a2_ephyra_adapter::ssc::{SER_HIWATER, run_ssc, simulate_clean, simulate_prefix};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn killable() -> SscCase {
    // A masked write window long enough for the pre-0026 (released) gating
    // to let the peer run the burst into the 255-byte ring.
    SscCase {
        initial_bytes: 200,
        burst: 100,
        inflight: 0,
        write_windows: 1,
        write_cycles: 200_000,
        read_windows: 0,
        read_cycles: 1_000,
        resume_cycles: 0,
    }
}

#[test]
fn ssc_shrink_candidates_are_bounded_and_smaller() {
    let case = SscCase {
        initial_bytes: 250,
        burst: 200,
        inflight: 4,
        write_windows: 3,
        write_cycles: 300_000,
        read_windows: 2,
        read_cycles: 300_000,
        resume_cycles: 5_000,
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
        .seed(0xA21127)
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
        .name("ssc_flow_control")
        .seed(0xA21128)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, ssc_gen(), |case: SscCase| {
        if case.in_support() {
            assert_ssc_case(&case, false);
        }
    });
    assert!(report.passed(), "SSC property failed:\n{report}");
}

#[test]
fn ssc_write_gating_and_window_release() {
    let case = killable();

    // Post-0026: the write window holds the peer for its whole length, so
    // the burst never enters the ring and nothing is dropped.
    let clean = simulate_clean(&case);
    assert_eq!(clean.drops, 0, "0026 must not drop: {clean:?}");
    assert!(clean.holds >= 1, "the write window must hold RTS high: {clean:?}");
    assert_eq!(clean.delivered, 0, "a held write window delivers nothing: {clean:?}");

    // Pre-0026: SER_TXBYTE asserted SER_CMD_ON, so the peer ran the burst
    // into the ring; the original ssc-burst overrun.
    let prefix = simulate_prefix(&case);
    assert!(prefix.drops > 0, "the pre-0026 gating must reproduce the overrun: {prefix:?}");
    assert_eq!(prefix.taken + prefix.drops, prefix.delivered);

    // Read windows open through SER_FREE (clear the hold) post-0026 and
    // stay sticky pre-0026.
    let windy = SscCase {
        initial_bytes: 0,
        burst: 10,
        write_windows: 1,
        write_cycles: 200_000,
        read_windows: 2,
        read_cycles: 100_000,
        inflight: 0,
        resume_cycles: 0,
    };
    let clean_w = simulate_clean(&windy);
    assert_eq!(clean_w.frees_in_read, 2, "every read window frees the sender");
    assert!(!clean_w.held_at_end, "the final read window must release the hold");
    let prefix_w = simulate_prefix(&windy);
    assert_eq!(prefix_w.frees_in_read, 0, "pre-0026 read windows never free");
}

/// Mandatory negative control: the pre-0026 gating must fail
/// `ssc:no_drop`, reproduce identically on two concrete replays, shrink
/// to a single write window, and pass unmutated at the same case.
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
    assert!(mutated.drops > 0, "the pre-0026 gating must drop: {mutated:?}");

    let replay1 = run_ssc(&case, true).expect("replay 1");
    let replay2 = run_ssc(&case, true).expect("replay 2");
    assert_eq!(replay1.trace_hash, replay2.trace_hash);
    assert_eq!(replay1.trace_hash, mutated.trace_hash);
    assert_eq!(replay1.drops, mutated.drops);
    assert!(mutated.replay_identical);

    // Search under mutation: keeps a single write window, no read window.
    let config = Config::default()
        .name("ssc_mutation_control")
        .seed(0xA21129)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, ssc_gen(), |c: SscCase| {
        if !c.in_support() {
            return;
        }
        let res = run_ssc(&c, true).expect("model run");
        if !res.passed {
            assert_ssc_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(
        debug.contains("write_windows: 1"),
        "shrunk counterexample must keep a write window, got {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| *s == "ssc:no_drop" || *s == "ssc:tx_hold" || *s == "ssc:window_release"),
        "expected a pre-0026 gating signature, got {signatures:?} (report: {report})"
    );
}
