//! A2-1325: ROCK Slice 56 `a2boot_auto_select` -- the a2-1321
//! a2boot unit auto-select, mx_mount magic validation, and
//! 128-bank count_banks ceiling against independent Rust models.

use a2_ephyra_adapter::a2boot_auto_select::{BAS_MUTATIONS, BasMut, bas_pins, bas_tree, bas_witness_case, run_bas};
use a2_ephyra_adapter::case::{BasCase, BasInput, bas_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &BasCase) {
    match run_bas(c, BasMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = bas_tree().expect("pinned tree resolves");
    for (name, ok) in bas_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = bas_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_bas(&case, BasMut::Clean).unwrap();
    let b = run_bas(&case, BasMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = bas_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in BAS_MUTATIONS {
        let r = run_bas(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 6, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("bas_cases").seed(0xA2_1325).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, bas_gen(), |case: BasCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "a2boot_auto_select property failed:\n{report}");
    let base = Config::default().seed(0xA2_1325).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("bas_shrink"),
        bas_gen(),
        |c: &BasCase| c.in_support(),
        |c: &BasCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("bas_mutate"),
        bas_gen(),
        |c: &BasCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        BasInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
        BasInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
        BasInput { kind: 1, a: 1, b: 0, c: 0, d: 0 },
        BasInput { kind: 1, a: 7, b: 0, c: 0, d: 0 },
        BasInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
        BasInput { kind: 2, a: 2, b: 0, c: 0, d: 0 },
    ] {
        let case = BasCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
