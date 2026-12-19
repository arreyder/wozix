//! A2-1675: ROCK slice `a2fpga_reducer_rtl_contract` -- see
//! src/a2fpga_reducer_rtl.rs.

use a2_ephyra_adapter::case::{AfrCase, AfrInput, afr_gen};
use a2_ephyra_adapter::a2fpga_reducer_rtl::{AFR_MUTATIONS, AfrMut, AfrMutantAudit, afr_audit_line, afr_mutation_audit, afr_pins, afr_tree, afr_witness_case, run_afr, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AfrCase) {
    match run_afr(c, AfrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> AfrInput { AfrInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = afr_tree().expect("pinned tree resolves");
    for (name, ok) in afr_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&afr_witness_case());
    let case = afr_witness_case();
    assert!(case.in_support());
    let a = run_afr(&case, AfrMut::Clean).unwrap();
    let b = run_afr(&case, AfrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&afr_witness_case());
    let audit = afr_mutation_audit();
    assert_eq!(audit.len(), AFR_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", afr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("afr:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-afr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<AfrMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("afr_cases").seed(0xA2_1675).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, afr_gen(), |case: AfrCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "a2fpga_reducer_rtl_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1675).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("afr_shrink"), afr_gen(), |c: &AfrCase| c.in_support(), |c: &AfrCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("afr_mutate"), afr_gen(), |c: &AfrCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        AfrCase { inputs: vec![AfrInput{kind:0,p0:1,p1:1,p2:1,p3:0}, AfrInput{kind:0,p0:1,p1:1,p2:3,p3:0}] },
        AfrCase { inputs: vec![inp(1, 5), AfrInput{kind:1,p0:5,p1:5,p2:0,p3:0}] },
        AfrCase { inputs: vec![AfrInput{kind:2,p0:3,p1:1,p2:1,p3:0}, AfrInput{kind:2,p0:7,p1:1,p2:0,p3:0}] },
        AfrCase { inputs: vec![AfrInput{kind:3,p0:1,p1:2,p2:0,p3:0}, AfrInput{kind:3,p0:1,p1:3,p2:0,p3:0}] },
        AfrCase { inputs: vec![AfrInput{kind:4,p0:2,p1:0,p2:0,p3:0}, AfrInput{kind:4,p0:5,p1:0,p2:0,p3:0}] },
        AfrCase { inputs: vec![inp(5, 0), inp(5, 3), inp(5, 4), inp(5, 5), inp(5, 6)] },
        AfrCase { inputs: vec![inp(6, 0), inp(6, 1), inp(6, 2), inp(6, 4), inp(6, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
