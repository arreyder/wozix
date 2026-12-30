//! A2-1517: ROCK Slice 98 `cogs_xport_lifetime_harness_contract` --
//! pin the A2-1499 (`2dac8dea`) regression-harness invariants the
//! ROCK-96 behavioural slice did not pin: the host test's fake static
//! transport, sibling-frame open, 768-byte stack clobber and
//! poll/close-after-pop checks, and `test-cogs-async.py`'s sanitized
//! runner (clang preference, ASan use-after-return flag + runtime
//! detection, sanitized host-test run). Thirteen faithful mutants,
//! all killed with a per-mutant audit log.

use a2_ephyra_adapter::case::{HnCase, HnInput, hn_gen};
use a2_ephyra_adapter::cogs_xport_lifetime_harness::{
    HN_MUTATIONS, HnMut, HnMutantAudit, hn_mutation_audit, hn_pins, hn_tree,
    hn_witness_case, run_hn, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &HnCase) {
    match run_hn(c, HnMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> HnInput {
    HnInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = hn_tree().expect("pinned tree resolves");
    for (name, ok) in hn_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = hn_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_hn(&case, HnMut::Clean).unwrap();
    let b = run_hn(&case, HnMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    let audit = hn_mutation_audit();
    assert_eq!(audit.len(), HN_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["host_fx_xport", "host_lifetime_case", "asan_runner", "production_bind"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-hn-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<HnMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("hn_cases")
        .seed(0xA2_1517)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, hn_gen(), |case: HnCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_xport_lifetime_harness_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1517)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("hn_shrink"),
        hn_gen(),
        |c: &HnCase| c.in_support(),
        |c: &HnCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("hn_mutate"),
        hn_gen(),
        |c: &HnCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // host_test fx transport + lifetime case probes (kind 0, p0 0..5)
        HnCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        // ASan runner probes (kind 1, p0 0..4)
        HnCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        // production bind invariants (kind 2, p0 0..4)
        HnCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
