//! A2-1420: ROCK Slice 78 `ls_shellsort_readdir` -- the A2-1388
//! Shellsort (`0033`) stable-tie-break parity and the Bank-59
//! `mx_readdir_names` fast path, pinned HOST-side from the
//! sha-verified A2-1388 tree via `resolve_pinned_tree`.

use a2_ephyra_adapter::case::{LsCase, LsInput, ls_gen};
use a2_ephyra_adapter::ls_shellsort_readdir::{
    LS_MUTATIONS, LsMut, ls_pins, ls_tree, ls_witness_case, run_ls,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &LsCase) {
    match run_ls(c, LsMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn mk(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> LsInput {
    LsInput { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = ls_tree().expect("pinned tree resolves");
    for (name, ok) in ls_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = ls_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_ls(&case, LsMut::Clean).unwrap();
    let b = run_ls(&case, LsMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = ls_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in LS_MUTATIONS {
        let r = run_ls(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 2, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("ls_cases")
        .seed(0xA2_1420)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, ls_gen(), |case: LsCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "ls_shellsort_readdir property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1420)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("ls_shrink"),
        ls_gen(),
        |c: &LsCase| c.in_support(),
        |c: &LsCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("ls_mutate"),
        ls_gen(),
        |c: &LsCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let cases = [
        // Sort: plain, -t ties, 200-entry tail, empty.
        mk(0, 4, 0, 0, 1, 0, 0, 0, 0),
        mk(0, 4, 3, 0, 1, 2, 0, 0, 0),
        mk(0, 5, 2, 1, 2, 3, 0, 0, 0),
        mk(0, 0, 0, 0, 0, 0, 0, 0, 0),
        // Readdir: dense, sparse, boundary names, early stop.
        mk(1, 1, 2, 0, 0, 0, 0, 0, 0),
        mk(1, 1, 2, 1, 0, 0, 0, 0, 0),
        mk(1, 0, 1, 0, 1, 2, 0, 0, 0),
        mk(1, 3, 2, 0, 0, 1, 0, 0, 0),
    ];
    for c in cases {
        let case = LsCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
