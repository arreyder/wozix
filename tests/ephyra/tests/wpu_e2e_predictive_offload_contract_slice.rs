//! A2-1669: ROCK slice `wpu_e2e_predictive_offload_contract` -- see
//! src/wpu_e2e_bridge.rs.

use a2_ephyra_adapter::case::{E2eCase, E2eInput, e2e_gen};
use a2_ephyra_adapter::wpu_e2e_bridge::{E2E_MUTATIONS, E2eMut, E2eMutantAudit, e2e_audit_line, e2e_mutation_audit, e2e_pins, e2e_tree, e2e_witness_case, run_e2e, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &E2eCase) {
    match run_e2e(c, E2eMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> E2eInput { E2eInput { kind, p0, p1: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = e2e_tree().expect("pinned tree resolves");
    for (name, ok) in e2e_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&e2e_witness_case());
    let case = e2e_witness_case();
    assert!(case.in_support());
    let a = run_e2e(&case, E2eMut::Clean).unwrap();
    let b = run_e2e(&case, E2eMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&e2e_witness_case());
    let audit = e2e_mutation_audit();
    assert_eq!(audit.len(), E2E_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", e2e_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("e2e:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-e2e-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<E2eMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("e2e_cases").seed(0xA2_1669).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, e2e_gen(), |case: E2eCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_e2e_predictive_offload_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1669).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("e2e_shrink"), e2e_gen(), |c: &E2eCase| c.in_support(), |c: &E2eCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("e2e_mutate"), e2e_gen(), |c: &E2eCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        E2eCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 5), inp(0, 7), inp(0, 8)] },
        E2eCase { inputs: vec![inp(1, 0), inp(2, 0), inp(2, 1), inp(3, 0)] },
        E2eCase { inputs: vec![inp(4, 0), inp(4, 1), inp(4, 2), inp(4, 5), inp(4, 6)] },
        E2eCase { inputs: vec![inp(5, 0), inp(5, 1), inp(5, 2), inp(5, 3), inp(5, 4)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
