//! A2-1620: ROCK slice `maux_resolve_clients_contract` -- see src/maux_resolve_clients.rs.

use a2_ephyra_adapter::case::{MRSCase, MRSInput, mrs_gen};
use a2_ephyra_adapter::maux_resolve_clients::{MRS_MUTATIONS, MrsMut, MrsMutantAudit, mrs_audit_line, mrs_mutation_audit, mrs_pins, mrs_tree, mrs_witness_case, run_mrs, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MRSCase) {
    match run_mrs(c, MrsMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> MRSInput {
    MRSInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mrs_tree().expect("pinned tree resolves");
    for (name, ok) in mrs_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&mrs_witness_case());
    let case = mrs_witness_case();
    assert!(case.in_support());
    let a = run_mrs(&case, MrsMut::Clean).unwrap();
    let b = run_mrs(&case, MrsMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mrs_witness_case());
    let audit = mrs_mutation_audit();
    assert_eq!(audit.len(), MRS_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", mrs_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("mrs:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mrs-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MrsMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mrs_cases").seed(0xA2_1620).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mrs_gen(), |case: MRSCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "maux_resolve_clients_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1620).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mrs_shrink"), mrs_gen(), |c: &MRSCase| c.in_support(), |c: &MRSCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mrs_mutate"), mrs_gen(), |c: &MRSCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        MRSCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        MRSCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        MRSCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        MRSCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
