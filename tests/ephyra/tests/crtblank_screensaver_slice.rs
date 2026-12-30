//! A2-1479: ROCK Slice 89 `crtblank_screensaver` -- pin the A2-1468
//! (`a1af1576`) `/bin/crtblank`. The pinned `crtblank_core.h` runs
//! in a host C driver against the independent Rust model: seconds
//! and argv parsing with timeout bounds, the bounded mover over
//! 80x24/40x24/degenerate geometries, clear/glyph/move/clock byte
//! sequences with small-buffer refusals, and the tick idle
//! deadline. The `maux_poll` wait and clear+home restore anchors
//! in `crtblank.c` are checked on every build copy. Eight
//! mutations, all killed.

use a2_ephyra_adapter::case::{CrtCase, CrtInput, crt_gen};
use a2_ephyra_adapter::crtblank_screensaver::{
    CRT_MUTATIONS, CrtMut, crt_pins, crt_tree, crt_witness_case, run_crt,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CrtCase) {
    match run_crt(c, CrtMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32) -> CrtInput {
    CrtInput { kind, p0, p1, p2, p3, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = crt_tree().expect("pinned tree resolves");
    for (name, ok) in crt_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = crt_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_crt(&case, CrtMut::Clean).unwrap();
    let b = run_crt(&case, CrtMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = crt_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CRT_MUTATIONS {
        let r = run_crt(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("crt_cases")
        .seed(0xA2_1479)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, crt_gen(), |case: CrtCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "crtblank_screensaver property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1479)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("crt_shrink"),
        crt_gen(),
        |c: &CrtCase| c.in_support(),
        |c: &CrtCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("crt_mutate"),
        crt_gen(),
        |c: &CrtCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, 6, 0, 0, 0),
        inp(0, 7, 0, 0, 0),
        inp(0, 9, 0, 0, 0),
        inp(1, 0, 0, 0, 0),
        inp(1, 4, 0, 0, 0),
        inp(1, 11, 0, 0, 0),
        inp(1, 8, 0, 0, 0),
        inp(2, 2, 80, 24, 1920),
        inp(2, 8, 40, 24, 33),
        inp(2, 100, 80, 24, 25),
        inp(3, 0, 0, 0, 24),
        inp(3, 0, 0, 0, 7),
        inp(3, 1, 0, 0, 24),
        inp(3, 2, 1, 1, 24),
        inp(3, 2, 0, 0, 24),
        inp(3, 3, 86399, 0, 24),
        inp(3, 3, 45296, 0, 5),
        inp(4, 0, 300, 0, 0),
        inp(4, 1000, 300, 0, 0),
    ];
    for c in cases {
        let case = CrtCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
