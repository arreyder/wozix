//! A2-1445: ROCK Slice 82 `bench_cmd_audit_contract` -- the A2-1432
//! (`f8767423`) `scripts/bench-cmd-audit.py` contract: the real pinned
//! runner driven under `python3 -I -B` against synthetic mock fixtures
//! (classification, per-verdict accounting, destructive skip,
//! inherited-only, transport/exit guards, report shape, deterministic
//! reruns), pinned HOST-side from the sha-pinned A2-1432 source
//! (git-object `pin_tree` fallback: no A2-1432 worktree).

use a2_ephyra_adapter::bench_cmd_audit_contract::{
    BC_MUTATIONS, BcMut, bc_pins, bc_tree, bc_witness_case, run_bc,
};
use a2_ephyra_adapter::case::{BcCase, BcInput, bc_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &BcCase) {
    match run_bc(c, BcMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8) -> BcInput {
    BcInput { kind }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = bc_tree().expect("pinned tree resolves");
    for (name, ok) in bc_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = bc_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_bc(&case, BcMut::Clean).unwrap();
    let b = run_bc(&case, BcMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = bc_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in BC_MUTATIONS {
        let r = run_bc(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("bc_cases")
        .seed(0xA2_1445)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, bc_gen(), |case: BcCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "bench_cmd_audit_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1445)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("bc_shrink"),
        bc_gen(),
        |c: &BcCase| c.in_support(),
        |c: &BcCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("bc_mutate"),
        bc_gen(),
        |c: &BcCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for kind in [0u8, 1, 2] {
        let case = BcCase { inputs: vec![mk(kind)] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
