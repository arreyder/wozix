//! A2-1332: ROCK Slice 58 `msh_line_edit` -- the a2-1314 msh
//! interactive line editor and TAB completion invariants
//! against independent Rust models.

use a2_ephyra_adapter::case::{MleCase, MleInput, mle_gen};
use a2_ephyra_adapter::msh_line_edit::{MLE_MUTATIONS, MleMut, mle_pins, mle_tree, mle_witness_case, run_mle};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MleCase) {
    match run_mle(c, MleMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mle_tree().expect("pinned tree resolves");
    for (name, ok) in mle_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = mle_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_mle(&case, MleMut::Clean).unwrap();
    let b = run_mle(&case, MleMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = mle_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in MLE_MUTATIONS {
        let r = run_mle(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mle_cases").seed(0xA2_1332).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, mle_gen(), |case: MleCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "msh_line_edit property failed:\n{report}");
    let base = Config::default().seed(0xA2_1332).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("mle_shrink"),
        mle_gen(),
        |c: &MleCase| c.in_support(),
        |c: &MleCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("mle_mutate"),
        mle_gen(),
        |c: &MleCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        MleInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
        MleInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
        MleInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
        MleInput { kind: 1, a: 1, b: 0, c: 0, d: 0 },
        MleInput { kind: 2, a: 2, b: 0, c: 0, d: 0 },
        MleInput { kind: 3, a: 1, b: 0, c: 0, d: 0 },
        MleInput { kind: 3, a: 3, b: 0, c: 0, d: 0 },
    ] {
        let case = MleCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
