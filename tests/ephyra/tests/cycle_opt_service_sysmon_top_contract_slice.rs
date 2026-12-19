//! A2-1695: ROCK slice `cycle_opt_service_sysmon_top_contract` -- see
//! src/cycle_service_top.rs.

use a2_ephyra_adapter::case::{CstCase, CstInput, cst_gen};
use a2_ephyra_adapter::cycle_service_top::{CST_MUTATIONS, CstMut, CstMutantAudit, cst_audit_line, cst_mutation_audit, cst_pins, cst_tree, cst_witness_case, run_cst, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CstCase) {
    match run_cst(c, CstMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> CstInput { CstInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = cst_tree().expect("pinned tree resolves");
    for (name, ok) in cst_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&cst_witness_case());
    let case = cst_witness_case();
    assert!(case.in_support());
    let a = run_cst(&case, CstMut::Clean).unwrap();
    let b = run_cst(&case, CstMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&cst_witness_case());
    let audit = cst_mutation_audit();
    assert_eq!(audit.len(), CST_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", cst_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("cst:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-cst-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<CstMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("cst_cases").seed(0xA2_1738).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, cst_gen(), |case: CstCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "cycle_service_top_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1738).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("cst_shrink"), cst_gen(), |c: &CstCase| c.in_support(), |c: &CstCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("cst_mutate"), cst_gen(), |c: &CstCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        CstCase { inputs: vec![CstInput{kind:0,p0:3,p1:1,p2:1,p3:0}] },
        CstCase { inputs: vec![CstInput{kind:1,p0:5,p1:0,p2:0,p3:0}] },
        CstCase { inputs: vec![CstInput{kind:1,p0:6,p1:0,p2:0,p3:0}] },
        CstCase { inputs: vec![CstInput{kind:2,p0:2,p1:0,p2:0,p3:0}] },
        CstCase { inputs: vec![CstInput{kind:3,p0:2,p1:0,p2:0,p3:0}] },
        CstCase { inputs: vec![CstInput{kind:4,p0:2,p1:0,p2:0,p3:0}] },
        CstCase { inputs: vec![CstInput{kind:5,p0:0,p1:0,p2:0,p3:0}] },
        CstCase { inputs: vec![CstInput{kind:6,p0:2,p1:0,p2:0,p3:0}] },
        CstCase { inputs: vec![inp(7, 0), inp(7, 1), inp(7, 2)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
