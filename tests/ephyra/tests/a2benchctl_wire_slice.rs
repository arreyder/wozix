//! A2-1310: ROCK Slice 56 `a2benchctl_wire` -- the A2-1295 @ c931e89
//! `tools/a2benchctl.py` framing/CRC, `boot --unit` and `sscmode` wire
//! contracts, against the real tool (a sha256-pinned temp copy with one
//! mutation at a time) driven by a scripted fake link.

use a2_ephyra_adapter::a2benchctl_wire::{
    ABW_MUTATIONS, AbwMut, abw_pins, abw_tree, abw_witness_case, run_abw,
};
use a2_ephyra_adapter::case::{AbwCase, AbwInput, abw_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AbwCase) {
    match run_abw(c, AbwMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = abw_tree().expect("pinned tree resolves");
    for (name, ok) in abw_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = abw_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_abw(&case, AbwMut::Clean).unwrap();
    let b = run_abw(&case, AbwMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = abw_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in ABW_MUTATIONS {
        let r = run_abw(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        let sig = r.failure_signature.expect("signature");
        if std::env::var_os("A2_ABW_DEBUG").is_some() {
            eprintln!("mutation {} -> {sig}", m.tag());
        }
        sigs.insert(sig);
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("abw_cases")
        .seed(0xA2_1310)
        .tests(16)
        .budget(Duration::from_secs(600))
        .no_regressions();
    let report = check(&cfg, abw_gen(), |case: AbwCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "a2benchctl_wire property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1310)
        .tests(40)
        .budget(Duration::from_secs(600))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("abw_shrink"),
        abw_gen(),
        |c: &AbwCase| c.in_support(),
        |c: &AbwCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("abw_mutate"),
        abw_gen(),
        |c: &AbwCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        AbwInput { kind: 0, a: 16, b: 255, c: 0, d: 0 },
        AbwInput { kind: 1, a: 2, b: 0x12, c: 5, d: 0x77 },
        AbwInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        AbwInput { kind: 2, a: 1, b: 0, c: 0, d: 0 },
        AbwInput { kind: 2, a: 4, b: 0, c: 0, d: 0 },
        AbwInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        AbwInput { kind: 3, a: 3, b: 0, c: 0, d: 0 },
        AbwInput { kind: 4, a: 1, b: 1, c: 0, d: 0 },
        AbwInput { kind: 4, a: 8, b: 1, c: 0, d: 0 },
        AbwInput { kind: 4, a: 5, b: 3, c: 0, d: 0 },
        AbwInput { kind: 5, a: 0, b: 0, c: 0, d: 0 },
        AbwInput { kind: 5, a: 1, b: 0, c: 0, d: 0 },
        AbwInput { kind: 6, a: 1, b: 0, c: 0, d: 0 },
        AbwInput { kind: 7, a: 0, b: 0, c: 0, d: 0 },
        AbwInput { kind: 8, a: 0, b: 0, c: 0, d: 0 },
        AbwInput { kind: 9, a: 0, b: 1, c: 0, d: 0 },
        AbwInput { kind: 9, a: 5, b: 1, c: 0, d: 0 },
    ] {
        let case = AbwCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
