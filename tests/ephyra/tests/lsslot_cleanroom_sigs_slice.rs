//! A2-1483: ROCK Slice 90 `lsslot_cleanroom_sigs` -- pin the
//! A2-1477 (`e53124c1`) clean-room slot signature registry. The
//! pinned `slot_sig.h`/`lsslot_core.h`/`top_core.h` run in a host
//! C driver against the independent Rust model: Tech Note #8 and
//! ProDOS-blockmem classification, softSP tag edges, A2CoGS sample
//! validation, lsslot label precedence and probe gates, CRC-16 /
//! A2Pico2 page recognition, DS1216E BCD validation, and the
//! `top -c` compact slot names. Eight mutations, all killed.

use a2_ephyra_adapter::case::{LscCase, LscInput, lsc_gen};
use a2_ephyra_adapter::lsslot_cleanroom_sigs::{
    LSC_MUTATIONS, LscMut, lsc_pins, lsc_tree, lsc_witness_case, run_lsc,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &LscCase) {
    match run_lsc(c, LscMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p: [u32; 8]) -> LscInput {
    LscInput {
        kind,
        p0: p[0], p1: p[1], p2: p[2], p3: p[3],
        p4: p[4], p5: p[5], p6: p[6], p7: p[7],
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = lsc_tree().expect("pinned tree resolves");
    for (name, ok) in lsc_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = lsc_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_lsc(&case, LscMut::Clean).unwrap();
    let b = run_lsc(&case, LscMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = lsc_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in LSC_MUTATIONS {
        let r = run_lsc(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("lsc_cases")
        .seed(0xA2_1483)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, lsc_gen(), |case: LscCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "lsslot_cleanroom_sigs property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1483)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("lsc_shrink"),
        lsc_gen(),
        |c: &LscCase| c.in_support(),
        |c: &LscCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("lsc_mutate"),
        lsc_gen(),
        |c: &LscCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, [0, 0, 0x38, 0x18, 0x01, 0x31, 0, 0]),
        inp(0, [0x20, 0, 0x03, 0x00, 0, 0, 0, 0]),
        inp(0, [0x20, 0, 0x03, 0x03, 0, 0, 0, 0]),
        inp(0, [0x20, 0, 0x03, 0x3C, 0, 0, 0, 0]),
        inp(0, [0, 0, 0, 0, 0, 0, 0, 0]),
        inp(1, [1, 0, 0, 0, 0, 0, 0, 0]),
        inp(1, [2, 0, 0, 0, 0, 0, 0, 0]),
        inp(2, [0, 0, 0, 0, 0, 0, 0, 0]),
        inp(2, [6, 0, 0, 0, 0, 0, 0, 0]),
        inp(3, [0, 1, 1, 0, 0, 0, 0, 0]),
        inp(3, [0, 0, 0, 0, 0, 1, 0, 0]),
        inp(3, [1, 0, 0, 1, 0, 0, 0, 0]),
        inp(4, [2, 0, 0, 0, 0, 0, 0, 0]),
        inp(5, [0, 0, 0, 0, 0, 0, 0, 0]),
        inp(5, [9, 0, 0, 0, 0, 0, 0, 0]),
        inp(6, [2, 0, 0, 0, 0, 0, 0, 0]),
        inp(7, [0, 0, 0, 0, 1, 0, 0, 0]),
        inp(7, [1, 1, 0, 0, 0, 0, 0, 0]),
    ];
    for c in cases {
        let case = LscCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
