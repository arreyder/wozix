//! A2-1309: ROCK Slice 51 `idle_t1_rearm` -- the A2-1304 6522 T1
//! IRQ-race bus model and `IDLE_PROC` re-arm contract against
//! independent Rust models.

use a2_ephyra_adapter::case::{ItrCase, ItrInput, itr_gen};
use a2_ephyra_adapter::idle_t1_rearm::{ITR_MUTATIONS, ItrMut, itr_pins, itr_tree, itr_witness_case, run_itr};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &ItrCase) {
    match run_itr(c, ItrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = itr_tree().expect("pinned tree resolves");
    for (name, ok) in itr_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = itr_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_itr(&case, ItrMut::Clean).unwrap();
    let b = run_itr(&case, ItrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = itr_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in ITR_MUTATIONS {
        let r = run_itr(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("itr_cases").seed(0xA2_1309).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, itr_gen(), |case: ItrCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "idle_t1_rearm property failed:\n{report}");
    let base = Config::default().seed(0xA2_1309).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("itr_shrink"),
        itr_gen(),
        |c: &ItrCase| c.in_support(),
        |c: &ItrCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("itr_mutate"),
        itr_gen(),
        |c: &ItrCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        ItrInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
        ItrInput { kind: 0, a: 3, b: 0, c: 0, d: 0 },
        ItrInput { kind: 0, a: 5, b: 0, c: 0, d: 0 },
        ItrInput { kind: 1, a: 5, b: 0, c: 0, d: 0 },
        ItrInput { kind: 1, a: 7, b: 0, c: 0, d: 0 },
        ItrInput { kind: 2, a: 4, b: 0, c: 0, d: 0 },
        ItrInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
        ItrInput { kind: 2, a: 7, b: 0, c: 0, d: 0 },
    ] {
        let case = ItrCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
