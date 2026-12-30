//! A2-1695: ROCK slice `fpga_multilane_reducer_contract` -- see
//! src/fpga_multilane.rs.

use a2_ephyra_adapter::case::{MlrCase, MlrInput, mlr_gen};
use a2_ephyra_adapter::fpga_multilane::{MLR_MUTATIONS, MlrMut, MlrMutantAudit, mlr_audit_line, mlr_mutation_audit, mlr_pins, mlr_tree, mlr_witness_case, run_mlr, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MlrCase) {
    match run_mlr(c, MlrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> MlrInput { MlrInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mlr_tree().expect("pinned tree resolves");
    for (name, ok) in mlr_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&mlr_witness_case());
    let case = mlr_witness_case();
    assert!(case.in_support());
    let a = run_mlr(&case, MlrMut::Clean).unwrap();
    let b = run_mlr(&case, MlrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mlr_witness_case());
    let audit = mlr_mutation_audit();
    assert_eq!(audit.len(), MLR_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", mlr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("mlr:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mlr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MlrMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mlr_cases").seed(0xA2_1695).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mlr_gen(), |case: MlrCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "fpga_multilane_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1695).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mlr_shrink"), mlr_gen(), |c: &MlrCase| c.in_support(), |c: &MlrCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mlr_mutate"), mlr_gen(), |c: &MlrCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        MlrCase { inputs: vec![inp(0, 0), inp(0, 4), inp(0, 7)] },
        MlrCase { inputs: vec![inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        MlrCase { inputs: vec![MlrInput{kind:2,p0:4,p1:2,p2:0,p3:0}] },
        MlrCase { inputs: vec![inp(3, 0), inp(3, 2)] },
        MlrCase { inputs: vec![MlrInput{kind:4,p0:7,p1:0,p2:0,p3:0}, MlrInput{kind:4,p0:1,p1:0,p2:0,p3:0}, MlrInput{kind:4,p0:7,p1:1,p2:0,p3:0}] },
        MlrCase { inputs: vec![inp(5, 0), inp(5, 3)] },
        MlrCase { inputs: vec![inp(6, 0), inp(6, 2)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
