//! A2-1695: ROCK slice `tinyfmt_wave10_headroom_contract` -- see
//! src/tinyfmt_wave10.rs.

use a2_ephyra_adapter::case::{TwnCase, TwnInput, twn_gen};
use a2_ephyra_adapter::tinyfmt_wave10::{TWN_MUTATIONS, TwnMut, TwnMutantAudit, twn_audit_line, twn_mutation_audit, twn_pins, twn_tree, twn_witness_case, run_twn, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &TwnCase) {
    match run_twn(c, TwnMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> TwnInput { TwnInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = twn_tree().expect("pinned tree resolves");
    for (name, ok) in twn_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&twn_witness_case());
    let case = twn_witness_case();
    assert!(case.in_support());
    let a = run_twn(&case, TwnMut::Clean).unwrap();
    let b = run_twn(&case, TwnMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&twn_witness_case());
    let audit = twn_mutation_audit();
    assert_eq!(audit.len(), TWN_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", twn_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("twn:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-twn-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<TwnMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("twn_cases").seed(0xA2_1738).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, twn_gen(), |case: TwnCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "tinyfmt_wave10_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1738).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("twn_shrink"), twn_gen(), |c: &TwnCase| c.in_support(), |c: &TwnCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("twn_mutate"), twn_gen(), |c: &TwnCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        TwnCase { inputs: vec![TwnInput{kind:0,p0:1,p1:2,p2:0,p3:0}] },
        TwnCase { inputs: vec![TwnInput{kind:1,p0:1,p1:2,p2:0,p3:0}] },
        TwnCase { inputs: vec![TwnInput{kind:2,p0:1,p1:1,p2:0,p3:0}] },
        TwnCase { inputs: vec![TwnInput{kind:3,p0:0,p1:1,p2:0,p3:0}, TwnInput{kind:3,p0:0,p1:0,p2:0,p3:0}] },
        TwnCase { inputs: vec![TwnInput{kind:4,p0:1,p1:0,p2:0,p3:0}, TwnInput{kind:4,p0:1,p1:1,p2:0,p3:0}] },
        TwnCase { inputs: vec![TwnInput{kind:5,p0:1,p1:2,p2:0,p3:0}] },
        TwnCase { inputs: vec![inp(6, 0), inp(6, 4)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
