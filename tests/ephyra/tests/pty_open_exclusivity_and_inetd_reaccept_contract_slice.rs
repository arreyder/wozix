//! A2-1548: ROCK Slice 109 `pty_open_exclusivity_and_inetd_reaccept_contract`
//! -- pin A2-1533 (`6aaba13d`): `b1_pty_open` one-end-per-direction
//! exclusivity so a second `pty_open_any` cannot collide with
//! console pair 0, busy pairs fail closed with `EBUSY`, and the
//! inetd disconnect teardown (master close + bounded
//! `child_terminate` + bounded `relisten`) re-accepts on the
//! released pair. Ten mutants, all killed behaviourally with an
//! audit log (0 build-error, 0 struct-only kills).

use a2_ephyra_adapter::case::{PerCase, PerInput, per_gen};
use a2_ephyra_adapter::pty_exclusivity_reaccept::{
    PER_MUTATIONS, PerMut, PerMutantAudit, per_audit_line, per_mutation_audit, per_pins,
    per_tree, per_witness_case, run_per, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PerCase) {
    match run_per(c, PerMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> PerInput {
    PerInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = per_tree().expect("pinned tree resolves");
    for (name, ok) in per_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&per_witness_case());
    let case = per_witness_case();
    assert!(case.in_support());
    let a = run_per(&case, PerMut::Clean).unwrap();
    let b = run_per(&case, PerMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    // Clean witness first (SKILL rule), then the audit; every kill
    // must be behavioural (0 sig=build-error, 0 sig=struct-only).
    pass(&per_witness_case());
    let audit = per_mutation_audit();
    assert_eq!(audit.len(), PER_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", per_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
        assert!(
            !a.killed_by.starts_with("build-error:"),
            "{}: killed by build error, not behaviour: {}",
            a.mutant, a.killed_by
        );
        assert!(
            !a.killed_by.starts_with("per:struct:"),
            "{}: killed by struct pin only, not behaviour: {}",
            a.mutant, a.killed_by
        );
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["exclusivity", "teardown_release", "fail_closed_relisten", "checker_regression", "reaccept_proof"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-per-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PerMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 5, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("per_cases")
        .seed(0xA2_1548)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, per_gen(), |case: PerCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "pty_open_exclusivity_and_inetd_reaccept_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1548)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("per_shrink"),
        per_gen(),
        |c: &PerCase| c.in_support(),
        |c: &PerCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("per_mutate"),
        per_gen(),
        |c: &PerCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // allocator+teardown sequence: release-reuse, slave-held advance, all-busy, master-held advance, relisten
        PerCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4)] },
        // checker exclusivity + multi-pair probes
        PerCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        // host/sim reaccept + inetd teardown probes
        PerCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
