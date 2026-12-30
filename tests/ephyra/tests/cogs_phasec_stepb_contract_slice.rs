//! A2-1439: ROCK Slice 81 `cogs_phasec_stepb_contract` -- the A2-1429
//! (`fa3b97f7`) unified Step B six-caller contract: the real pinned
//! `bench-cogs-phase-c.py` `summarize_step_b()` driven under `python3`,
//! the workstation-image tool list carrying all six callers, and the
//! append-style needles in `test-cogs-callers.py`, pinned HOST-side from
//! the sha-pinned A2-1429 sources (git-object `pin_tree` fallback).

use a2_ephyra_adapter::case::{PsCase, PsInput, ps_gen};
use a2_ephyra_adapter::cogs_phasec_stepb_contract::{
    PS_MUTATIONS, PsMut, ps_pins, ps_tree, ps_witness_case, run_ps,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PsCase) {
    match run_ps(c, PsMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8) -> PsInput {
    PsInput { kind }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = ps_tree().expect("pinned tree resolves");
    for (name, ok) in ps_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = ps_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_ps(&case, PsMut::Clean).unwrap();
    let b = run_ps(&case, PsMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = ps_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in PS_MUTATIONS {
        let r = run_ps(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 3, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("ps_cases")
        .seed(0xA2_1439)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, ps_gen(), |case: PsCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_phasec_stepb_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1439)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("ps_shrink"),
        ps_gen(),
        |c: &PsCase| c.in_support(),
        |c: &PsCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("ps_mutate"),
        ps_gen(),
        |c: &PsCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for kind in [0u8, 1, 2] {
        let case = PsCase { inputs: vec![mk(kind)] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
