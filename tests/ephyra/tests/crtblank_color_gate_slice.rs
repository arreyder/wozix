//! A2-1487: ROCK Slice 91 `crtblank_color_gate` -- pin the
//! `775a9090` fold of A2-1468 crtblank and A2-1470 color_gate.h.
//! One C driver includes both pinned headers: the crtblank saver
//! state machine (idle deadline, tick-slept poll wake on key or
//! signal, frame cadence, drew-gated restore, awake message, exit
//! rule) runs against scripted tick/key/signal events, plus the
//! color gate resolve/parse tables and the escape sequences, all
//! vs the independent Rust model. Eight mutations, all killed.

use a2_ephyra_adapter::case::{CbgCase, CbgInput, cbg_gen};
use a2_ephyra_adapter::crtblank_color_gate::{
    CBG_MUTATIONS, CbgMut, cbg_pins, cbg_tree, cbg_witness_case, run_cbg,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CbgCase) {
    match run_cbg(c, CbgMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p: [u32; 8]) -> CbgInput {
    CbgInput {
        kind,
        p0: p[0], p1: p[1], p2: p[2], p3: p[3],
        p4: p[4], p5: p[5], p6: p[6], p7: p[7],
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = cbg_tree().expect("pinned tree resolves");
    for (name, ok) in cbg_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = cbg_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_cbg(&case, CbgMut::Clean).unwrap();
    let b = run_cbg(&case, CbgMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = cbg_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CBG_MUTATIONS {
        let r = run_cbg(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("cbg_cases")
        .seed(0xA2_1487)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, cbg_gen(), |case: CbgCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "crtblank_color_gate property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1487)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("cbg_shrink"),
        cbg_gen(),
        |c: &CbgCase| c.in_support(),
        |c: &CbgCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("cbg_mutate"),
        cbg_gen(),
        |c: &CbgCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, [0, 0, 80, 24, 1, 1, 0, 0]),
        inp(0, [3, 1, 80, 24, 300, 2, 0, 0]),
        inp(0, [0, 1, 40, 24, 300, 3, 0, 0]),
        inp(0, [2, 1, 80, 24, 300, 6, 0, 0]),
        inp(0, [1, 0, 80, 24, 1, 8, 0, 0]),
        inp(1, [0, 1, 1, 0, 0, 0, 0, 0]),
        inp(1, [0, 1, 1, 1, 0, 0, 0, 0]),
        inp(1, [0, 1, 9, 0, 0, 0, 0, 0]),
        inp(1, [0, 1, 8, 0, 0, 0, 0, 0]),
        inp(1, [2, 1, 1, 0, 0, 0, 0, 0]),
        inp(2, [9, 0, 0, 0, 0, 0, 0, 0]),
        inp(2, [3, 0, 0, 0, 0, 0, 0, 0]),
        inp(3, [1, 0, 0, 24, 0, 0, 0, 0]),
        inp(3, [3, 86399, 0, 24, 0, 0, 0, 0]),
        inp(3, [0, 0, 0, 7, 0, 0, 0, 0]),
    ];
    for c in cases {
        let case = CbgCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
