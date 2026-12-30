//! A2-1648: ROCK slice `coproc_offload_hotspot_map_contract` -- see
//! src/coproc_hotspot.rs.

use a2_ephyra_adapter::case::{HsmCase, HsmInput, hsm_gen};
use a2_ephyra_adapter::coproc_hotspot::{HSM_MUTATIONS, HsmMut, HsmMutantAudit, hsm_audit_line, hsm_mutation_audit, hsm_pins, hsm_tree, hsm_witness_case, run_hsm, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &HsmCase) {
    match run_hsm(c, HsmMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32, p1: u32) -> HsmInput { HsmInput { kind, p0, p1 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = hsm_tree().expect("pinned tree resolves");
    for (name, ok) in hsm_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&hsm_witness_case());
    let case = hsm_witness_case();
    assert!(case.in_support());
    let a = run_hsm(&case, HsmMut::Clean).unwrap();
    let b = run_hsm(&case, HsmMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&hsm_witness_case());
    let audit = hsm_mutation_audit();
    assert_eq!(audit.len(), HSM_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", hsm_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("hsm:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-hsm-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<HsmMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("hsm_cases").seed(0xA2_1648).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, hsm_gen(), |case: HsmCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "coproc_offload_hotspot_map_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1648).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("hsm_shrink"), hsm_gen(), |c: &HsmCase| c.in_support(), |c: &HsmCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("hsm_mutate"), hsm_gen(), |c: &HsmCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        HsmCase { inputs: vec![inp(0, 0, 0), inp(0, 8, 0), inp(0, 14, 0)] },
        HsmCase { inputs: vec![inp(1, 0, 0), inp(1, 0, 1), inp(1, 0, 4), inp(1, 1, 4)] },
        HsmCase { inputs: vec![inp(2, 0, 0), inp(3, 0, 0), inp(3, 1, 0)] },
        HsmCase { inputs: vec![inp(4, 0, 0), inp(4, 2, 0), inp(4, 3, 0), inp(4, 4, 0)] },
        HsmCase { inputs: vec![inp(5, 0, 0), inp(5, 1, 0), inp(5, 2, 0), inp(5, 3, 0), inp(5, 4, 0), inp(5, 5, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
