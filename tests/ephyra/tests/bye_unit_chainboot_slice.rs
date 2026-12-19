//! A2-1352: ROCK Slice 64 `bye_unit_chainboot` -- the A2-1294
//! bye -u chain-boot trampoline, CLI validation, and
//! $03E0-$03E2 handoff invariants exercised by source
//! analysis and simulation over SHA-pinned temp copies,
//! against independent spec models.

use a2_ephyra_adapter::bye_unit_chainboot::{BUC_MUTATIONS, BucMut, buc_pins, buc_tree, buc_witness_case, run_buc};
use a2_ephyra_adapter::case::{BucCase, BucInput, buc_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &BucCase) {
    match run_buc(c, BucMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = buc_tree().expect("pinned tree resolves");
    for (name, ok) in buc_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = buc_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_buc(&case, BucMut::Clean).unwrap();
    let b = run_buc(&case, BucMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = buc_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in BUC_MUTATIONS {
        let r = run_buc(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("buc_cases").seed(0xA2_1352).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, buc_gen(), |case: BucCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "bye_unit_chainboot property failed:\n{report}");
    let base = Config::default().seed(0xA2_1352).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("buc_shrink"),
        buc_gen(),
        |c: &BucCase| c.in_support(),
        |c: &BucCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("buc_mutate"),
        buc_gen(),
        |c: &BucCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        BucInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
        BucInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
        BucInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        BucInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        BucInput { kind: 4, a: 1, b: 0, c: 0, d: 0 },
        BucInput { kind: 4, a: 3, b: 0, c: 0, d: 0 },
        BucInput { kind: 5, a: 255, b: 0, c: 0, d: 0 },
        BucInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
    ] {
        let case = BucCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
