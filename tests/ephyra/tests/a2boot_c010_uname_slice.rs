//! A2-1331: ROCK-62 `a2boot_c010_uname` -- the P0 `$C010` pre-clear /
//! countdown keyboard window and the `/etc/wozix-release` + `uname`
//! field contract against independent Rust models.

use a2_ephyra_adapter::a2boot_c010_uname::{
    acu_pins, acu_tree, acu_witness_case, run_acu, AcuMut, ACU_MUTATIONS,
};
use a2_ephyra_adapter::case::{acu_gen, AcuCase, AcuInput};
use ephyra::{check, check_mutator, check_shrinker, Config};
use std::time::Duration;

fn pass(c: &AcuCase) {
    match run_acu(c, AcuMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = acu_tree().expect("pinned tree resolves");
    for (name, ok) in acu_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn witness_replay_is_byte_identical() {
    let case = acu_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_acu(&case, AcuMut::Clean).unwrap();
    let b = run_acu(&case, AcuMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = acu_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in ACU_MUTATIONS {
        let r = run_acu(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("acu_cases").seed(0xA2_1331).tests(24).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, acu_gen(), |case: AcuCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "a2boot_c010_uname property failed:\n{report}");
    let base = Config::default().seed(0xA2_1331).tests(60).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("acu_shrink"),
        acu_gen(),
        |c: &AcuCase| c.in_support(),
        |c: &AcuCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("acu_mutate"),
        acu_gen(),
        |c: &AcuCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    for inp in [
        AcuInput { kind: 0, a: 4, b: 0, c: 0, d: 0 },
        AcuInput { kind: 0, a: 0, b: 4, c: 1, d: 0 },
        AcuInput { kind: 0, a: 0, b: 3, c: 2, d: 0 },
        AcuInput { kind: 1, a: 0, b: 0, c: 0, d: 2 },
        AcuInput { kind: 1, a: 1, b: 0, c: 0, d: 1 },
        AcuInput { kind: 1, a: 4, b: 0, c: 0, d: 1 },
    ] {
        let case = AcuCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
