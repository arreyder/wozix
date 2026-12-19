//! A2-1359: ROCK Slice 65/71 `spflash_kernel_root` -- the A2-1355
//! kernel-stamped statfs `(slot, unit)` decode/stamp/precedence
//! invariants exercised HOST-side against the pinned a2-1355
//! sources (host-compiled header + verbatim stamp/branch
//! extraction), with mutations on temp copies only.

use a2_ephyra_adapter::case::{SkrCase, SkrInput, skr_gen};
use a2_ephyra_adapter::spflash_kernel_root::{
    SKR_MUTATIONS, SkrMut, run_skr, skr_pins, skr_tree, skr_witness_case,
};
use ephyra::{check, check_mutator, check_shrinker, Config};
use std::time::Duration;

fn pass(c: &SkrCase) {
    match run_skr(c, SkrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = skr_tree().expect("pinned tree resolves");
    for (name, ok) in skr_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = skr_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_skr(&case, SkrMut::Clean).unwrap();
    let b = run_skr(&case, SkrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = skr_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in SKR_MUTATIONS {
        let r = run_skr(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 3, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("skr_cases").seed(0xA2_1359).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, skr_gen(), |case: SkrCase| {
        if case.in_support() { pass(&case); }
    });
    assert!(report.passed(), "spflash_kernel_root property failed:\n{report}");
    let base = Config::default().seed(0xA2_1359).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("skr_shrink"),
        skr_gen(),
        |c: &SkrCase| c.in_support(),
        |c: &SkrCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("skr_mutate"),
        skr_gen(),
        |c: &SkrCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        SkrInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
        SkrInput { kind: 0, a: 4, b: 0, c: 0, d: 0 },
        SkrInput { kind: 1, a: 2, b: 2, c: 0, d: 0 },
        SkrInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
        SkrInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        SkrInput { kind: 2, a: 2, b: 0, c: 0, d: 0 },
        SkrInput { kind: 3, a: 4, b: 5, c: 0, d: 0 },
        SkrInput { kind: 3, a: 1, b: 0, c: 0, d: 0 },
        SkrInput { kind: 4, a: 2, b: 2, c: 0, d: 0 },
        SkrInput { kind: 4, a: 4, b: 4, c: 0, d: 0 },
        SkrInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
        SkrInput { kind: 5, a: 12, b: 0, c: 0, d: 0 },
    ] {
        let case = SkrCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
