//! A2-1491: ROCK Slice 92 `a2xterm_sgr_lc_overlay` -- pin the
//! A2-1488 (`47e8e463`) LC-overlay a2xterm SGR core and the
//! A2-1485 (`f4ae5bf9`) heap-limit wrap guard. The pinned
//! `a2xterm_core.h` runs in a host C driver (SGR feeds, malformed
//! CSI, packed nibbles) and `check-tool-stack.py` runs under
//! `python3 -I -B`, all vs the independent Rust model. LC/AllocColor
//! anchors are full-line checks on build copies. Eight mutations,
//! all killed.

use a2_ephyra_adapter::a2xterm_sgr_lc_overlay::{
    ASL_MUTATIONS, AslMut, asl_pins, asl_tree, asl_witness_case, run_asl,
};
use a2_ephyra_adapter::case::{AslCase, AslInput, asl_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AslCase) {
    match run_asl(c, AslMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p: [u32; 8]) -> AslInput {
    AslInput {
        kind,
        p0: p[0], p1: p[1], p2: p[2], p3: p[3],
        p4: p[4], p5: p[5], p6: p[6], p7: p[7],
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = asl_tree().expect("pinned tree resolves");
    for (name, ok) in asl_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = asl_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_asl(&case, AslMut::Clean).unwrap();
    let b = run_asl(&case, AslMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = asl_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in ASL_MUTATIONS {
        let r = run_asl(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("asl_cases")
        .seed(0xA2_1491)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, asl_gen(), |case: AslCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "a2xterm_sgr_lc_overlay property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1491)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("asl_shrink"),
        asl_gen(),
        |c: &AslCase| c.in_support(),
        |c: &AslCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("asl_mutate"),
        asl_gen(),
        |c: &AslCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, [1, 32, 0, 0, 0, 0, 0, 0]),
        inp(0, [1, 7, 0, 0, 0, 0, 0, 0]),
        inp(0, [3, 1, 32, 44, 0, 0, 0, 0]),
        inp(0, [2, 35, 46, 39, 49, 0, 0, 0]),
        inp(0, [1, 31, 0, 0, 0, 2, 0, 0]),
        inp(1, [0, 0, 0, 0, 0, 0, 0, 0]),
        inp(1, [3, 0, 0, 0, 0, 0, 0, 0]),
        inp(1, [8, 0, 0, 0, 0, 0, 0, 0]),
        inp(1, [9, 0, 0, 0, 0, 0, 0, 0]),
        inp(2, [0xB700, 0xBF00, 0, 0, 0, 0, 0, 0]),
        inp(2, [0xBC8C, 0xBF00, 0, 0, 0, 0, 0, 0]),
        inp(2, [0xBC8C, 0xBF00, 1, 0, 0, 0, 0, 0]),
        inp(2, [0xBC8C, 0xBF00, 2, 0, 0, 0, 0, 0]),
        inp(2, [0xB171, 0xBF00, 3, 0, 0, 0, 0, 0]),
    ];
    for c in cases {
        let case = AslCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
