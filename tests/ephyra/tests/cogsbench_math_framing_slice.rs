//! A2-1364: ROCK Slice 66 `cogsbench_math_framing` -- the A2-1362
//! cogsbench pure-C core (CLI parser, frame header, TCP_PING decode,
//! min/avg/max, tick/KB-s math with the overflow clamps, `utoa` and
//! KEY=VALUE formatters) compiled from the pinned
//! `apps/maux/cogsbench_core.h` on host and checked against
//! independent Rust models.

use a2_ephyra_adapter::case::{CbmCase, CbmInput, cbm_gen};
use a2_ephyra_adapter::cogsbench_math_framing::{
    CBM_MUTATIONS, CbmMut, cbm_pins, cbm_tree, cbm_witness_case, run_cbm,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CbmCase) {
    match run_cbm(c, CbmMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = cbm_tree().expect("pinned tree resolves");
    for (name, ok) in cbm_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = cbm_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_cbm(&case, CbmMut::Clean).unwrap();
    let b = run_cbm(&case, CbmMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = cbm_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CBM_MUTATIONS {
        let r = run_cbm(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("cbm_cases")
        .seed(0xA2_1364)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, cbm_gen(), |case: CbmCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogsbench_math_framing property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1364)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("cbm_shrink"),
        cbm_gen(),
        |c: &CbmCase| c.in_support(),
        |c: &CbmCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("cbm_mutate"),
        cbm_gen(),
        |c: &CbmCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        CbmInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
        CbmInput { kind: 1, a: 0x30, b: 0x0102, c: 0, d: 0 },
        CbmInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        CbmInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        CbmInput { kind: 4, a: 1_048_576, b: 60, c: 0, d: 0 },
        CbmInput { kind: 5, a: 1, b: 0, c: 0, d: 0 },
        CbmInput { kind: 6, a: 42, b: 8, c: 0, d: 0 },
        CbmInput { kind: 7, a: 0, b: 4, c: 16, d: 0 },
        CbmInput { kind: 8, a: 3, b: 0, c: 16, d: 0 },
    ] {
        let case = CbmCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
