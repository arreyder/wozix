//! A2-1695: ROCK slice `drive4_master_fold_contract` -- see
//! src/drive4_fold.rs.

use a2_ephyra_adapter::case::{D4fCase, D4fInput, d4f_gen};
use a2_ephyra_adapter::drive4_fold::{D4F_MUTATIONS, D4fMut, D4fMutantAudit, d4f_audit_line, d4f_mutation_audit, d4f_pins, d4f_tree, d4f_witness_case, run_d4f, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &D4fCase) {
    match run_d4f(c, D4fMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> D4fInput { D4fInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = d4f_tree().expect("pinned tree resolves");
    for (name, ok) in d4f_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&d4f_witness_case());
    let case = d4f_witness_case();
    assert!(case.in_support());
    let a = run_d4f(&case, D4fMut::Clean).unwrap();
    let b = run_d4f(&case, D4fMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&d4f_witness_case());
    let audit = d4f_mutation_audit();
    assert_eq!(audit.len(), D4F_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", d4f_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("d4f:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-d4f-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<D4fMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("d4f_cases").seed(0xA2_1697).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, d4f_gen(), |case: D4fCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "drive4_fold_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1697).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("d4f_shrink"), d4f_gen(), |c: &D4fCase| c.in_support(), |c: &D4fCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("d4f_mutate"), d4f_gen(), |c: &D4fCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        D4fCase { inputs: vec![inp(0, 0), inp(0, 4), inp(0, 5)] },
        D4fCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2)] },
        D4fCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2)] },
        D4fCase { inputs: vec![D4fInput{kind:3,p0:0,p1:0,p2:0,p3:0}, D4fInput{kind:3,p0:3,p1:0,p2:0,p3:0}, D4fInput{kind:3,p0:4,p1:0,p2:0,p3:0}] },
        D4fCase { inputs: vec![inp(4, 0), inp(4, 1)] },
        D4fCase { inputs: vec![inp(5, 0), inp(5, 6), inp(5, 7)] },
        D4fCase { inputs: vec![inp(6, 0), inp(6, 3)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
