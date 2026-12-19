//! A2-1695: ROCK slice `headroom_tinyfmt_net_wave11_contract` -- see
//! src/tinyfmt_net_wave11.rs.

use a2_ephyra_adapter::case::{HnwCase, HnwInput, hnw_gen};
use a2_ephyra_adapter::tinyfmt_net_wave11::{HNW_MUTATIONS, HnwMut, HnwMutantAudit, hnw_audit_line, hnw_mutation_audit, hnw_pins, hnw_tree, hnw_witness_case, run_hnw, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &HnwCase) {
    match run_hnw(c, HnwMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> HnwInput { HnwInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = hnw_tree().expect("pinned tree resolves");
    for (name, ok) in hnw_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&hnw_witness_case());
    let case = hnw_witness_case();
    assert!(case.in_support());
    let a = run_hnw(&case, HnwMut::Clean).unwrap();
    let b = run_hnw(&case, HnwMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&hnw_witness_case());
    let audit = hnw_mutation_audit();
    assert_eq!(audit.len(), HNW_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", hnw_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("hnw:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-hnw-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<HnwMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("hnw_cases").seed(0xA2_1747).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, hnw_gen(), |case: HnwCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "tinyfmt_net_wave11_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1747).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("hnw_shrink"), hnw_gen(), |c: &HnwCase| c.in_support(), |c: &HnwCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("hnw_mutate"), hnw_gen(), |c: &HnwCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        HnwCase { inputs: vec![HnwInput{kind:0,p0:0,p1:1,p2:2,p3:0}] },
        HnwCase { inputs: vec![HnwInput{kind:0,p0:1,p1:2,p2:1,p3:0}] },
        HnwCase { inputs: vec![HnwInput{kind:2,p0:1,p1:1,p2:0,p3:0}] },
        HnwCase { inputs: vec![HnwInput{kind:3,p0:0,p1:0,p2:0,p3:0}] },
        HnwCase { inputs: vec![HnwInput{kind:4,p0:0,p1:0,p2:0,p3:0}] },
        HnwCase { inputs: vec![HnwInput{kind:5,p0:2,p1:0,p2:0,p3:0}] },
        HnwCase { inputs: vec![HnwInput{kind:7,p0:0,p1:0,p2:0,p3:0}] },
        HnwCase { inputs: vec![inp(11, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
