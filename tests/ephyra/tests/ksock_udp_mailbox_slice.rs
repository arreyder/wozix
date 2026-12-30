//! A2-1327: ROCK Slice 57 `ksock_udp_mailbox` -- the a2-1321
//! ksock/w5100 255-byte UDP mailbox and poll() contract against
//! independent Rust models.

use a2_ephyra_adapter::case::{KumCase, KumInput, kum_gen};
use a2_ephyra_adapter::ksock_udp_mailbox::{KUM_MUTATIONS, KumMut, kum_pins, kum_tree, kum_witness_case, run_kum};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &KumCase) {
    match run_kum(c, KumMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = kum_tree().expect("pinned tree resolves");
    for (name, ok) in kum_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = kum_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_kum(&case, KumMut::Clean).unwrap();
    let b = run_kum(&case, KumMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = kum_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in KUM_MUTATIONS {
        let r = run_kum(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 6, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("kum_cases").seed(0xA2_1327).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, kum_gen(), |case: KumCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "ksock_udp_mailbox property failed:\n{report}");
    let base = Config::default().seed(0xA2_1327).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("kum_shrink"),
        kum_gen(),
        |c: &KumCase| c.in_support(),
        |c: &KumCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("kum_mutate"),
        kum_gen(),
        |c: &KumCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        KumInput { kind: 0, a: 5, b: 0, c: 0, d: 0 },
        KumInput { kind: 0, a: 7, b: 0, c: 0, d: 0 },
        KumInput { kind: 1, a: 4, b: 0, c: 0, d: 0 },
        KumInput { kind: 1, a: 7, b: 0, c: 0, d: 0 },
        KumInput { kind: 2, a: 6, b: 0, c: 0, d: 0 },
        KumInput { kind: 2, a: 5, b: 0, c: 0, d: 0 },
    ] {
        let case = KumCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
