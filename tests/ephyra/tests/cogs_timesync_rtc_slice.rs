//! A2-1367: ROCK Slice 67 `cogs_timesync_rtc` -- the A2-1361 A2CoGS
//! clock pure-C core (little-endian read, `[op][len][payload]` framing,
//! `TIME`/`LOCALTIME`/`PREFS` decoding and the `TIME`-first fallback)
//! compiled from the pinned `apps/maux/cogs_time.h` on host and checked
//! against independent Rust models.

use a2_ephyra_adapter::case::{CtCase, CtInput, ct_gen};
use a2_ephyra_adapter::cogs_timesync_rtc::{
    CT_MUTATIONS, CtMut, ct_pins, ct_tree, ct_witness_case, run_ct,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CtCase) {
    match run_ct(c, CtMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = ct_tree().expect("pinned tree resolves");
    for (name, ok) in ct_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = ct_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_ct(&case, CtMut::Clean).unwrap();
    let b = run_ct(&case, CtMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = ct_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in CT_MUTATIONS {
        let r = run_ct(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("ct_cases")
        .seed(0xA2_1367)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, ct_gen(), |case: CtCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_timesync_rtc property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1367)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("ct_shrink"),
        ct_gen(),
        |c: &CtCase| c.in_support(),
        |c: &CtCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("ct_mutate"),
        ct_gen(),
        |c: &CtCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_ops_cover_each_kind() {
    let epoch = 2_082_844_800u64;
    let local = {
        let mut b = vec![0x01u8, 0x00];
        b.extend(epoch.to_le_bytes()[..4].to_vec());
        b
    };
    for inp in [
        CtInput { kind: 0, pos: 0, tz: 0, tflag: 0, lflag: 0, bytes: vec![1, 2, 3, 4], local: vec![] },
        CtInput { kind: 1, pos: 0, tz: 0, tflag: 0, lflag: 0, bytes: vec![0x85, 0, 0], local: vec![] },
        CtInput { kind: 2, pos: 0, tz: 0, tflag: 0, lflag: 0, bytes: vec![1, 0, 0, 0], local: vec![] },
        CtInput { kind: 3, pos: 0, tz: 0, tflag: 0, lflag: 0, bytes: vec![0, 0, 0, 0, 0], local: vec![] },
        CtInput { kind: 4, pos: 0, tz: 0, tflag: 0, lflag: 0, bytes: local.clone(), local: vec![] },
        CtInput { kind: 5, pos: 0, tz: 0, tflag: 1, lflag: 0, bytes: vec![1, 0, 0, 0], local: vec![] },
    ] {
        let case = CtCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
