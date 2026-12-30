//! A2-1306: ROCK Slice 50 `bye_unit_handoff` -- the A2-1294
//! `bye -u N` CLI, `PRC_BYE_UNIT` gate, and `$03E0` handoff
//! contract against independent Rust models.

use a2_ephyra_adapter::bye_unit_handoff::{BUH_MUTATIONS, BuhMut, buh_pins, buh_tree, buh_witness_case, run_buh};
use a2_ephyra_adapter::case::{BuhCase, BuhInput, buh_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &BuhCase) {
    match run_buh(c, BuhMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = buh_tree().expect("pinned tree resolves");
    for (name, ok) in buh_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = buh_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_buh(&case, BuhMut::Clean).unwrap();
    let b = run_buh(&case, BuhMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = buh_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in BUH_MUTATIONS {
        let r = run_buh(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("buh_cases").seed(0xA2_1306).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, buh_gen(), |case: BuhCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "bye_unit_handoff property failed:\n{report}");
    let base = Config::default().seed(0xA2_1306).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("buh_shrink"),
        buh_gen(),
        |c: &BuhCase| c.in_support(),
        |c: &BuhCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("buh_mutate"),
        buh_gen(),
        |c: &BuhCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        BuhInput { kind: 0, a: 2, b: 0, c: 0, d: 0 },
        BuhInput { kind: 0, a: 3, b: 0, c: 0, d: 0 },
        BuhInput { kind: 0, a: 5, b: 0, c: 0, d: 0 },
        BuhInput { kind: 0, a: 8, b: 0, c: 0, d: 0 },
        BuhInput { kind: 0, a: 10, b: 0, c: 0, d: 0 },
        BuhInput { kind: 0, a: 11, b: 0, c: 0, d: 0 },
        BuhInput { kind: 0, a: 17, b: 0, c: 0, d: 0 },
        BuhInput { kind: 1, a: 4, b: 0, c: 0, d: 0 },
        BuhInput { kind: 1, a: 6, b: 0, c: 0, d: 0 },
        BuhInput { kind: 2, a: 4, b: 0, c: 0, d: 0 },
        BuhInput { kind: 2, a: 5, b: 0, c: 0, d: 0 },
        BuhInput { kind: 3, a: 7, b: 1, c: 0, d: 0 },
        BuhInput { kind: 3, a: 5, b: 0, c: 0, d: 0 },
    ] {
        let case = BuhCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
