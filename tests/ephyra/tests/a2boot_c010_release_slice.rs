//! A2-1347: ROCK Slice 63 `a2boot_c010_release` -- the
//! A2-1335 + A2-1341 a2boot $C010 pre-clear and
//! /etc/wozix-release stamp invariants exercised by source
//! analysis and simulation over SHA-pinned temp copies,
//! against independent spec models.

use a2_ephyra_adapter::a2boot_c010_release::{ACR_MUTATIONS, AcrMut, acr_pins, acr_tree, acr_witness_case, run_acr};
use a2_ephyra_adapter::case::{AcrCase, AcrInput, acr_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AcrCase) {
    match run_acr(c, AcrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = acr_tree().expect("pinned tree resolves");
    for (name, ok) in acr_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = acr_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_acr(&case, AcrMut::Clean).unwrap();
    let b = run_acr(&case, AcrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = acr_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in ACR_MUTATIONS {
        let r = run_acr(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("acr_cases").seed(0xA2_1347).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, acr_gen(), |case: AcrCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "a2boot_c010_release property failed:\n{report}");
    let base = Config::default().seed(0xA2_1347).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("acr_shrink"),
        acr_gen(),
        |c: &AcrCase| c.in_support(),
        |c: &AcrCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("acr_mutate"),
        acr_gen(),
        |c: &AcrCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        AcrInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
        AcrInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
        AcrInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        AcrInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        AcrInput { kind: 4, a: 0, b: 0, c: 0, d: 0 },
        AcrInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
        AcrInput { kind: 6, a: 7, b: 0, c: 0, d: 0 },
        AcrInput { kind: 6, a: 2, b: 0, c: 0, d: 0 },
    ] {
        let case = AcrCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
