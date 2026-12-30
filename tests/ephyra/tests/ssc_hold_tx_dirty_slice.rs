//! A2-1316: ROCK Slice 54 `ssc_hold_tx_dirty` -- the A2-1303
//! 0037 SER_TXDIRTY hold-gating contract against independent
//! Rust models.

use a2_ephyra_adapter::case::{ShtCase, ShtInput, sht_gen};
use a2_ephyra_adapter::ssc_hold_tx_dirty::{SHT_MUTATIONS, ShtMut, run_sht, sht_pins, sht_tree, sht_witness_case};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &ShtCase) {
    match run_sht(c, ShtMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = sht_tree().expect("pinned tree resolves");
    for (name, ok) in sht_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = sht_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_sht(&case, ShtMut::Clean).unwrap();
    let b = run_sht(&case, ShtMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = sht_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in SHT_MUTATIONS {
        let r = run_sht(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("sht_cases").seed(0xA2_1316).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, sht_gen(), |case: ShtCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "ssc_hold_tx_dirty property failed:\n{report}");
    let base = Config::default().seed(0xA2_1316).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("sht_shrink"),
        sht_gen(),
        |c: &ShtCase| c.in_support(),
        |c: &ShtCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("sht_mutate"),
        sht_gen(),
        |c: &ShtCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        ShtInput { kind: 0, a: 5, b: 0, c: 0, d: 0 },
        ShtInput { kind: 0, a: 6, b: 0, c: 0, d: 0 },
        ShtInput { kind: 1, a: 5, b: 0, c: 0, d: 0 },
        ShtInput { kind: 1, a: 7, b: 0, c: 0, d: 0 },
        ShtInput { kind: 2, a: 4, b: 0, c: 0, d: 0 },
        ShtInput { kind: 2, a: 7, b: 0, c: 0, d: 0 },
    ] {
        let case = ShtCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
