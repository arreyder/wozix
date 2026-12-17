//! A2-1408: ROCK Slice 77 `cogs_hash_pkg_manifest` -- the A2-1406
//! HASH-offer policy (`COGS_HASH_AQ_MAX` binding cap,
//! `cogs_aq_hash_once` identical-digest-or-fallback), pkg optional
//! sha256 manifest parsing/verification, and the HOST-only default of
//! `scripts/test-lan-utils.sh` (`--emu` gate), pinned HOST-side from
//! the sha-pinned A2-1406 sources.

use a2_ephyra_adapter::case::{HpCase, HpInput, hp_gen};
use a2_ephyra_adapter::cogs_hash_pkg_manifest::{
    HP_MUTATIONS, HpMut, hp_pins, hp_tree, hp_witness_case, run_hp,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &HpCase) {
    match run_hp(c, HpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> HpInput {
    HpInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = hp_tree().expect("pinned tree resolves");
    for (name, ok) in hp_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = hp_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_hp(&case, HpMut::Clean).unwrap();
    let b = run_hp(&case, HpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = hp_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in HP_MUTATIONS {
        let r = run_hp(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 3, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("hp_cases")
        .seed(0xA2_1408)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, hp_gen(), |case: HpCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_hash_pkg_manifest property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1408)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("hp_shrink"),
        hp_gen(),
        |c: &HpCase| c.in_support(),
        |c: &HpCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("hp_mutate"),
        hp_gen(),
        |c: &HpCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let cases = [
        // HASH decision: card ok, over AQ cap, absent, timeout.
        mk(0, 1, 1, 0, 0, 0, 0, 0, 0),
        mk(0, 4, 1, 0, 0, 0, 0, 0, 0),
        mk(0, 2, 1, 1, 0, 0, 0, 0, 0),
        mk(0, 2, 1, 4, 0, 0, 0, 0, 0),
        // Build/digest/worthwhile boundaries.
        mk(1, 2, 2, 2, 1, 0, 0, 0, 0),
        mk(1, 4, 3, 2, 1, 0, 0, 0, 0),
        // Pkg manifest: legacy, current match/mismatch, fits edge.
        mk(2, 1, 0, 0, 2, 0, 0, 0, 0),
        mk(2, 2, 3, 0, 2, 0, 0, 0, 0),
        mk(2, 2, 3, 0, 2, 1, 0, 0, 0),
        mk(2, 2, 3, 0, 3, 0, 0, 0, 0),
        // Emu gate.
        mk(3, 0, 0, 0, 0, 0, 0, 0, 0),
        mk(3, 1, 0, 0, 0, 0, 0, 0, 0),
        mk(3, 4, 0, 0, 0, 0, 0, 0, 0),
    ];
    for c in cases {
        let case = HpCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
