//! A2-1300: ROCK Slice 51 `spflash_core` -- the A2-1296/A2-1298/A2-1299
//! `apps/maux/spflash_core.h` wire framing, chunked reassembly and
//! fail-closed root-write guard against independent Rust models.

use a2_ephyra_adapter::case::{SpfCase, SpfInput, spf_gen};
use a2_ephyra_adapter::spflash_core::{SPF_MUTATIONS, SpfMut, run_spf, spf_pins, spf_tree, spf_witness_case};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &SpfCase) {
    match run_spf(c, SpfMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = spf_tree().expect("pinned tree resolves");
    for (name, ok) in spf_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = spf_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_spf(&case, SpfMut::Clean).unwrap();
    let b = run_spf(&case, SpfMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = spf_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in SPF_MUTATIONS {
        let r = run_spf(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("spf_cases").seed(0xA2_1300).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, spf_gen(), |case: SpfCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "spflash_core property failed:\n{report}");
    let base = Config::default().seed(0xA2_1300).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("spf_shrink"),
        spf_gen(),
        |c: &SpfCase| c.in_support(),
        |c: &SpfCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("spf_mutate"),
        spf_gen(),
        |c: &SpfCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        SpfInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
        SpfInput { kind: 0, a: 20, b: 255, c: 0, d: 0 },
        SpfInput { kind: 1, a: 0, b: 0, c: 0, d: 2 },
        SpfInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        SpfInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        SpfInput { kind: 4, a: 3, b: 2, c: 3, d: 4 },
        SpfInput { kind: 5, a: 2, b: 2, c: 0, d: 0 },
        SpfInput { kind: 5, a: 0, b: 3, c: 0, d: 0 },
        SpfInput { kind: 6, a: 2, b: 0, c: 0, d: 0 },
        SpfInput { kind: 6, a: 3, b: 0, c: 0, d: 0 },
    ] {
        let case = SpfCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
