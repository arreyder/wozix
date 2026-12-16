//! A2-1345: ROCK Slice 62 `a2bench_by_handoff` -- the a2-1342
//! a2bench $03E0-$03E2 BY-handoff invariants exercised by
//! source analysis and simulation over SHA-pinned temp
//! copies, against an independent spec model.

use a2_ephyra_adapter::a2bench_by_handoff::{ABH_MUTATIONS, AbhMut, abh_pins, abh_tree, abh_witness_case, run_abh};
use a2_ephyra_adapter::case::{AbhCase, AbhInput, abh_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AbhCase) {
    match run_abh(c, AbhMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = abh_tree().expect("pinned tree resolves");
    for (name, ok) in abh_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = abh_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_abh(&case, AbhMut::Clean).unwrap();
    let b = run_abh(&case, AbhMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = abh_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in ABH_MUTATIONS {
        let r = run_abh(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("abh_cases").seed(0xA2_1345).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, abh_gen(), |case: AbhCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "a2bench_by_handoff property failed:\n{report}");
    let base = Config::default().seed(0xA2_1345).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("abh_shrink"),
        abh_gen(),
        |c: &AbhCase| c.in_support(),
        |c: &AbhCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("abh_mutate"),
        abh_gen(),
        |c: &AbhCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        AbhInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
        AbhInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
        AbhInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        AbhInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        AbhInput { kind: 4, a: 0, b: 0, c: 0, d: 0 },
        AbhInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
        AbhInput { kind: 6, a: 0, b: 2, c: 0, d: 0 },
        AbhInput { kind: 7, a: 0, b: 0, c: 0, d: 0 },
    ] {
        let case = AbhCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
