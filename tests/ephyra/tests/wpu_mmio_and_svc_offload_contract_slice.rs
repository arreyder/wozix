//! A2-1655: ROCK slice `wpu_mmio_and_svc_offload_contract` -- see
//! src/wpu_services.rs.

use a2_ephyra_adapter::case::{WsvCase, WsvInput, wsv_gen};
use a2_ephyra_adapter::wpu_services::{WSV_MUTATIONS, WsvMut, WsvMutantAudit, wsv_audit_line, wsv_mutation_audit, wsv_pins, wsv_tree, wsv_witness_case, run_wsv, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WsvCase) {
    match run_wsv(c, WsvMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WsvInput { WsvInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wsv_tree().expect("pinned tree resolves");
    for (name, ok) in wsv_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&wsv_witness_case());
    let case = wsv_witness_case();
    assert!(case.in_support());
    let a = run_wsv(&case, WsvMut::Clean).unwrap();
    let b = run_wsv(&case, WsvMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wsv_witness_case());
    let audit = wsv_mutation_audit();
    assert_eq!(audit.len(), WSV_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wsv_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("wsp:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wsp-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WsvMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wsp_cases").seed(0xA2_1655).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wsv_gen(), |case: WsvCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_mmio_and_svc_offload_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1655).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wsp_shrink"), wsv_gen(), |c: &WsvCase| c.in_support(), |c: &WsvCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wsp_mutate"), wsv_gen(), |c: &WsvCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WsvCase { inputs: vec![inp(0, 1), inp(0, 3), inp(0, 5), inp(0, 7), inp(0, 9), inp(0, 11)] },
        WsvCase { inputs: vec![inp(1, 2), inp(1, 3)] },
        WsvCase { inputs: vec![WsvInput{kind:2,p0:0,p1:0,p2:0,p3:0}, WsvInput{kind:2,p0:1,p1:1,p2:0,p3:0}, WsvInput{kind:2,p0:3,p1:1,p2:0,p3:0}, WsvInput{kind:2,p0:4,p1:2,p2:1,p3:0}] },
        WsvCase { inputs: vec![WsvInput{kind:3,p0:2,p1:1,p2:0,p3:0}, WsvInput{kind:3,p0:3,p1:0,p2:1,p3:0}] },
        WsvCase { inputs: vec![WsvInput{kind:4,p0:2,p1:0,p2:0,p3:0}, WsvInput{kind:4,p0:4,p1:0,p2:2,p3:0}] },
        WsvCase { inputs: vec![inp(5, 1), inp(5, 2), inp(5, 4)] },
        WsvCase { inputs: vec![inp(6, 0), inp(6, 1), inp(6, 2)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
