//! A2-1363: ROCK-71 `cogsctl_framing` -- the A2-1360 A2CoGS
//! `cogsctl` wire framing, reply parsers and secret reader against
//! independent Rust models, on the sha256-pinned `cogsctl_core.h`
//! and the brace-verbatim `round_trip`/`read_frame`/`flush_card`
//! framing functions from `cogsctl.c`.

use a2_ephyra_adapter::case::{CcfCase, CcfInput, ccf_gen};
use a2_ephyra_adapter::cogsctl_framing::{
    CCF_MUTATIONS, CcfMut, ccf_pins, ccf_tree, ccf_witness_case, run_ccf,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CcfCase) {
    match run_ccf(c, CcfMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = ccf_tree().expect("pinned tree resolves");
    for (name, ok) in ccf_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = ccf_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_ccf(&case, CcfMut::Clean).unwrap();
    let b = run_ccf(&case, CcfMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn all_mutations_kill_on_witness() {
    let case = ccf_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CCF_MUTATIONS {
        let r = run_ccf(&case, m).expect("run mutant");
        eprintln!("ccf mutation {} killed={} sig={:?}", m.tag(), !r.passed, r.failure_signature);
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("ccf_cases").seed(0xA2_1363).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, ccf_gen(), |case: CcfCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogsctl_framing property failed:\n{report}");
    let base = Config::default().seed(0xA2_1363).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("ccf_shrink"),
        ccf_gen(),
        |c: &CcfCase| c.in_support(),
        |c: &CcfCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("ccf_mutate"),
        ccf_gen(),
        |c: &CcfCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        CcfInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
        CcfInput { kind: 1, a: 1, b: 0, c: 0, d: 0 },
        CcfInput { kind: 2, a: 3, b: 0, c: 0, d: 0 },
        CcfInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        CcfInput { kind: 4, a: 0, b: 0, c: 0, d: 0 },
        CcfInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
        CcfInput { kind: 6, a: 0, b: 0, c: 0, d: 0 },
        CcfInput { kind: 7, a: 2, b: 0, c: 0, d: 0 },
        CcfInput { kind: 8, a: 0, b: 0, c: 0, d: 0 },
        CcfInput { kind: 9, a: 0, b: 0, c: 0, d: 0 },
        CcfInput { kind: 10, a: 0, b: 0, c: 0, d: 0 },
        CcfInput { kind: 11, a: 0, b: 0, c: 0, d: 0 },
        CcfInput { kind: 11, a: 15, b: 0, c: 0, d: 0 },
        CcfInput { kind: 11, a: 18, b: 0, c: 0, d: 0 },
    ] {
        let case = CcfCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
