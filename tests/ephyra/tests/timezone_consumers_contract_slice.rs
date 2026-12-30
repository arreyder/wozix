//! A2-1648: ROCK slice `timezone_parser_and_consumers_contract` -- see
//! src/timezone_consumers.rs.

use a2_ephyra_adapter::case::{TzCase, TzInput, tzn_gen};
use a2_ephyra_adapter::timezone_consumers::{TZN_MUTATIONS, TznMut, TznMutantAudit, tzn_audit_line, tzn_mutation_audit, tzn_pins, tzn_tree, tzn_witness_case, run_tzn, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &TzCase) {
    match run_tzn(c, TznMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32, p1: u32) -> TzInput { TzInput { kind, p0, p1 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = tzn_tree().expect("pinned tree resolves");
    for (name, ok) in tzn_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&tzn_witness_case());
    let case = tzn_witness_case();
    assert!(case.in_support());
    let a = run_tzn(&case, TznMut::Clean).unwrap();
    let b = run_tzn(&case, TznMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&tzn_witness_case());
    let audit = tzn_mutation_audit();
    assert_eq!(audit.len(), TZN_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", tzn_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("tzn:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-tzn-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<TznMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("tzn_cases").seed(0xA2_1648).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, tzn_gen(), |case: TzCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "timezone_parser_and_consumers_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1648).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("tzn_shrink"), tzn_gen(), |c: &TzCase| c.in_support(), |c: &TzCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("tzn_mutate"), tzn_gen(), |c: &TzCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        TzCase { inputs: vec![inp(0, 2, 5), inp(0, 2, 9), inp(0, 2, 12), inp(0, 6, 5), inp(0, 17, 13)] },
        TzCase { inputs: vec![inp(0, 0, 1), inp(0, 2, 10), inp(3, 8, 0), inp(3, 14, 0)] },
        TzCase { inputs: vec![inp(2, 0, 0), inp(2, 0, 1), inp(2, 0, 3), inp(2, 0, 18)] },
        TzCase { inputs: vec![inp(4, 0, 9), inp(4, 2, 9), inp(4, 6, 9), inp(4, 7, 9)] },
        TzCase { inputs: vec![inp(5, 0, 0), inp(5, 1, 0), inp(5, 2, 0), inp(5, 3, 0), inp(5, 4, 0), inp(5, 5, 0), inp(5, 6, 0), inp(5, 7, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
