//! A2-1313: ROCK Slice 53 `bye_root_handoff` -- the A2-1303
//! (`34004495`) `bye -u N` BI_UNIT root propagation contract
//! against independent Rust models.

use a2_ephyra_adapter::bye_root_handoff::{BRH_MUTATIONS, BrhMut, brh_pins, brh_tree, brh_witness_case, run_brh};
use a2_ephyra_adapter::case::{BrhCase, BrhInput, brh_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &BrhCase) {
    match run_brh(c, BrhMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = brh_tree().expect("pinned tree resolves");
    for (name, ok) in brh_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = brh_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_brh(&case, BrhMut::Clean).unwrap();
    let b = run_brh(&case, BrhMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = brh_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in BRH_MUTATIONS {
        let r = run_brh(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("brh_cases").seed(0xA2_1313).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, brh_gen(), |case: BrhCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "bye_root_handoff property failed:\n{report}");
    let base = Config::default().seed(0xA2_1313).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("brh_shrink"),
        brh_gen(),
        |c: &BrhCase| c.in_support(),
        |c: &BrhCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("brh_mutate"),
        brh_gen(),
        |c: &BrhCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        BrhInput { kind: 0, a: 6, b: 0, c: 0, d: 0 },
        BrhInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
        BrhInput { kind: 1, a: 7, b: 0, c: 0, d: 0 },
        BrhInput { kind: 1, a: 2, b: 0, c: 0, d: 0 },
        BrhInput { kind: 2, a: 2, b: 0, c: 0, d: 0 },
        BrhInput { kind: 2, a: 5, b: 0, c: 0, d: 0 },
        BrhInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
    ] {
        let case = BrhCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
