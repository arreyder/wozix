//! A2-1695: ROCK slice `wpu_multiwindow_prefetch_contract` -- see
//! src/multiwindow_prefetch.rs.

use a2_ephyra_adapter::case::{MwpCase, MwpInput, mwp_gen};
use a2_ephyra_adapter::multiwindow_prefetch::{MWP_MUTATIONS, MwpMut, MwpMutantAudit, mwp_audit_line, mwp_mutation_audit, mwp_pins, mwp_tree, mwp_witness_case, run_mwp, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MwpCase) {
    match run_mwp(c, MwpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> MwpInput { MwpInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mwp_tree().expect("pinned tree resolves");
    for (name, ok) in mwp_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&mwp_witness_case());
    let case = mwp_witness_case();
    assert!(case.in_support());
    let a = run_mwp(&case, MwpMut::Clean).unwrap();
    let b = run_mwp(&case, MwpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mwp_witness_case());
    let audit = mwp_mutation_audit();
    assert_eq!(audit.len(), MWP_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", mwp_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("mwp:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mwp-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MwpMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mwp_cases").seed(0xA2_1695).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mwp_gen(), |case: MwpCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "multiwindow_prefetch_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1695).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mwp_shrink"), mwp_gen(), |c: &MwpCase| c.in_support(), |c: &MwpCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mwp_mutate"), mwp_gen(), |c: &MwpCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        MwpCase { inputs: vec![MwpInput{kind:0,p0:0,p1:1,p2:0,p3:0}, inp(0, 1)] },
        MwpCase { inputs: vec![inp(1, 0), inp(1, 2), inp(1, 5)] },
        MwpCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 3), inp(2, 4)] },
        MwpCase { inputs: vec![MwpInput{kind:3,p0:0,p1:1,p2:0,p3:0}, MwpInput{kind:3,p0:1,p1:1,p2:1,p3:0}] },
        MwpCase { inputs: vec![inp(4, 0), inp(4, 2), inp(4, 3)] },
        MwpCase { inputs: vec![MwpInput{kind:5,p0:1,p1:3,p2:0,p3:0}] },
        MwpCase { inputs: vec![inp(6, 2), inp(6, 4)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
