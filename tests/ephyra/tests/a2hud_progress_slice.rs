//! A2-1369: ROCK-72 `a2hud_progress` -- the A2-1356 `a2bench`
//! status/spinner HUD and `a2flash` progress HUD contracts against
//! independent Rust models, on the sha256-pinned `a2bench.res` /
//! `a2flash.bin` executed under `a2emu65`.

use a2_ephyra_adapter::a2hud_progress::{
    AHP_MUTATIONS, AhpMut, ahp_pins, ahp_tree, ahp_witness_case, run_ahp,
};
use a2_ephyra_adapter::case::{AhpCase, AhpInput, ahp_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AhpCase) {
    match run_ahp(c, AhpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = ahp_tree().expect("pinned tree resolves");
    for (name, ok) in ahp_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = ahp_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_ahp(&case, AhpMut::Clean).unwrap();
    let b = run_ahp(&case, AhpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn all_mutations_kill_on_witness() {
    let case = ahp_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in AHP_MUTATIONS {
        let r = run_ahp(&case, m).expect("run mutant");
        eprintln!("ahp mutation {} killed={} sig={:?}", m.tag(), !r.passed, r.failure_signature);
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("ahp_cases").seed(0xA2_1369).tests(16).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, ahp_gen(), |case: AhpCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "a2hud_progress property failed:\n{report}");
    let base = Config::default().seed(0xA2_1369).tests(40).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("ahp_shrink"),
        ahp_gen(),
        |c: &AhpCase| c.in_support(),
        |c: &AhpCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("ahp_mutate"),
        ahp_gen(),
        |c: &AhpCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_inputs_cover_each_kind() {
    for inp in [
        AhpInput { kind: 0, a: 0x20, b: 0x001, c: 0, d: 0 },
        AhpInput { kind: 0, a: 0x28, b: 0x001, c: 0xABCD, d: 0x5A },
        AhpInput { kind: 0, a: 0x30, b: 0x004, c: 0, d: 0 },
        AhpInput { kind: 0, a: 0x21, b: 0x301, c: 0, d: 0 },
        AhpInput { kind: 0, a: 0x20, b: 0x000, c: 0, d: 0 },
        AhpInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
        AhpInput { kind: 1, a: 0x5678, b: 0x1234, c: 10000, d: 0xFFFF },
        AhpInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
        AhpInput { kind: 2, a: 250, b: 48, c: 0, d: 0 },
        AhpInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
        AhpInput { kind: 3, a: 4, b: 8192, c: 32768, d: 0 },
        AhpInput { kind: 3, a: 12, b: 0, c: 0, d: 0 },
        AhpInput { kind: 3, a: 9, b: 5, c: 5, d: 0 },
        AhpInput { kind: 3, a: 255, b: 65535, c: 1, d: 0 },
    ] {
        let case = AhpCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
