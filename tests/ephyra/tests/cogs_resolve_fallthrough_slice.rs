//! A2-1430: ROCK Slice 80 `cogs_resolve_fallthrough` -- the shipped A2-1424
//! (`9ea4fcde`) `cogs_aq_resolve_once` + `maux_resolve` CoGS-first
//! fall-through pinned HOST-side: the real `resolve.c` + `cogs_async.c`
//! compile from a `pin_tree` materialization against fake ksock/FIFO/
//! gateway transports, and an independent Rust model predicts every
//! transcript line.

use a2_ephyra_adapter::case::{RfCase, RfInput, rf_gen};
use a2_ephyra_adapter::cogs_resolve_fallthrough::{
    RF_MUTATIONS, RfMut, rf_pins, rf_tree, rf_witness_case, run_rf,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &RfCase) {
    match run_rf(c, RfMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(p0: u32, p1: u32, p2: u32, p3: u32) -> RfInput {
    RfInput { p0, p1, p2, p3, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = rf_tree().expect("pinned tree resolves");
    for (name, ok) in rf_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = rf_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_rf(&case, RfMut::Clean).unwrap();
    let b = run_rf(&case, RfMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = rf_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in RF_MUTATIONS {
        let r = run_rf(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("rf_cases")
        .seed(0xA2_1430)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, rf_gen(), |case: RfCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_resolve_fallthrough property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1430)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("rf_shrink"),
        rf_gen(),
        |c: &RfCase| c.in_support(),
        |c: &RfCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("rf_mutate"),
        rf_gen(),
        |c: &RfCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let cases = [
        mk(0, 0, 0, 0),   // card answer short-circuits UDP
        mk(0, 0, 0, 1),   // ... also with the gateway enabled
        mk(1, 0, 0, 0),   // short $8B falls through
        mk(2, 0, 0, 0),   // $93 ERROR falls through
        mk(3, 0, 0, 0),   // deadline falls through
        mk(4, 0, 0, 0),   // ENODEV falls through
        mk(5, 0, 0, 0),   // EBUSY falls through
        mk(6, 0, 0, 0),   // no backend -> UDP
        mk(4, 1, 0, 0),   // truncated UDP reply
        mk(4, 2, 0, 1),   // no UDP chip -> gateway
        mk(4, 3, 0, 1),   // UDP deadline -> gateway
        mk(0, 0, 1, 1),   // literal
        mk(0, 0, 2, 1),   // /etc/hosts
        mk(0, 0, 3, 1),   // empty name
        mk(0, 0, 4, 1),   // overlong name + gateway
        mk(0, 0, 4, 0),   // overlong name, fail closed
    ];
    for c in cases {
        let case = RfCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
