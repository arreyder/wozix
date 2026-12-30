//! A2-1339: ROCK Slice 61 `userdb_core` -- the a2-1314
//! userdb_core.h name, lookup and editing invariants
//! exercised through the real header compiled on host, against
//! independent Rust models.

use a2_ephyra_adapter::case::{UdbCase, UdbInput, udb_gen};
use a2_ephyra_adapter::userdb_core::{UDB_MUTATIONS, UdbMut, udb_pins, udb_tree, udb_witness_case, run_udb};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &UdbCase) {
    match run_udb(c, UdbMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = udb_tree().expect("pinned tree resolves");
    for (name, ok) in udb_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = udb_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_udb(&case, UdbMut::Clean).unwrap();
    let b = run_udb(&case, UdbMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = udb_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in UDB_MUTATIONS {
        let r = run_udb(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("udb_cases").seed(0xA2_1339).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, udb_gen(), |case: UdbCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "userdb_core property failed:\n{report}");
    let base = Config::default().seed(0xA2_1339).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("udb_shrink"),
        udb_gen(),
        |c: &UdbCase| c.in_support(),
        |c: &UdbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("udb_mutate"),
        udb_gen(),
        |c: &UdbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        UdbInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
        UdbInput { kind: 1, a: 3, b: 0, c: 0, d: 0 },
        UdbInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        UdbInput { kind: 3, a: 0, b: 2, c: 0, d: 0 },
        UdbInput { kind: 4, a: 0, b: 2, c: 0, d: 0 },
        UdbInput { kind: 5, a: 3, b: 0, c: 0, d: 0 },
        UdbInput { kind: 6, a: 0, b: 1, c: 0, d: 0 },
        UdbInput { kind: 7, a: 0, b: 0, c: 0, d: 0 },
    ] {
        let case = UdbCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
