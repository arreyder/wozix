//! A2-1305: ROCK Slice 52 `a2bench_boot` -- the A2-1301 @ 4b112232
//! `a2bench` remote-boot (`BC_BOOT`, `sp_call`, `$0801` handoff) and SSC
//! 6551 console contracts against extracted real code (host) and real
//! 65C02 bytes (`a2emu65`).

use a2_ephyra_adapter::a2bench_boot::{
    BB_MUTATIONS, BbMut, bb_build_dir, bb_pins, bb_tree, bb_witness_case, run_bb,
};
use a2_ephyra_adapter::case::{BbCase, BbInput, bb_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &BbCase) {
    match run_bb(c, BbMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = bb_tree().expect("pinned tree resolves");
    let build = bb_build_dir(&tree).expect("a2bench.res resolves");
    for (name, ok) in bb_pins(&tree, &build) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = bb_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_bb(&case, BbMut::Clean).unwrap();
    let b = run_bb(&case, BbMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = bb_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in BB_MUTATIONS {
        let r = run_bb(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("bb_cases").seed(0xA2_1305).tests(16).budget(Duration::from_secs(240)).no_regressions();
    let report = check(&cfg, bb_gen(), |case: BbCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "a2bench_boot property failed:\n{report}");
    let base = Config::default().seed(0xA2_1305).tests(40).budget(Duration::from_secs(240)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("bb_shrink"),
        bb_gen(),
        |c: &BbCase| c.in_support(),
        |c: &BbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("bb_mutate"),
        bb_gen(),
        |c: &BbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        BbInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
        BbInput { kind: 0, a: 8, b: 0, c: 0, d: 2 },
        BbInput { kind: 0, a: 0, b: 0, c: 0, d: 0 },
        BbInput { kind: 0, a: 9, b: 0, c: 0, d: 0 },
        BbInput { kind: 0, a: 3, b: 3, c: 0, d: 0 },
        BbInput { kind: 0, a: 3, b: 0, c: 1, d: 0 },
        BbInput { kind: 1, a: 0, b: 1, c: 0, d: 0 },
        BbInput { kind: 1, a: 8, b: 1, c: 0, d: 0 },
        BbInput { kind: 2, a: 7, b: 0, c: 0, d: 0 },
        BbInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        BbInput { kind: 4, a: 2, b: 0, c: 0, d: 0x5A },
        BbInput { kind: 4, a: 1, b: 1, c: 0, d: 0x33 },
        BbInput { kind: 4, a: 5, b: 0, c: 1, d: 0x44 },
    ] {
        let case = BbCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
