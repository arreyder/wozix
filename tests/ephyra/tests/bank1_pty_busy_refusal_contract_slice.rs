//! A2-1681: ROCK slice `bank1_pty_busy_refusal_contract` -- see
//! src/bank1_pty_busy.rs.

use a2_ephyra_adapter::case::{BprCase, BprInput, bpr_gen};
use a2_ephyra_adapter::bank1_pty_busy::{BPR_MUTATIONS, BprMut, BprMutantAudit, bpr_audit_line, bpr_mutation_audit, bpr_pins, bpr_tree, bpr_witness_case, run_bpr, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &BprCase) {
    match run_bpr(c, BprMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> BprInput { BprInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = bpr_tree().expect("pinned tree resolves");
    for (name, ok) in bpr_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&bpr_witness_case());
    let case = bpr_witness_case();
    assert!(case.in_support());
    let a = run_bpr(&case, BprMut::Clean).unwrap();
    let b = run_bpr(&case, BprMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&bpr_witness_case());
    let audit = bpr_mutation_audit();
    assert_eq!(audit.len(), BPR_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", bpr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("bpr:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-bpr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<BprMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("bpr_cases").seed(0xA2_1681).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, bpr_gen(), |case: BprCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "bank1_pty_busy_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1681).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("bpr_shrink"), bpr_gen(), |c: &BprCase| c.in_support(), |c: &BprCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("bpr_mutate"), bpr_gen(), |c: &BprCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        BprCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3)] },
        BprCase { inputs: vec![inp(1, 0), inp(1, 1), inp(2, 0), inp(2, 1)] },
        BprCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4)] },
        BprCase { inputs: vec![BprInput{kind:4,p0:1,p1:0,p2:0,p3:0}, BprInput{kind:4,p0:15,p1:1,p2:0,p3:0}, BprInput{kind:4,p0:0,p1:0,p2:0,p3:0}] },
        BprCase { inputs: vec![inp(5, 0), inp(5, 4)] },
        BprCase { inputs: vec![inp(6, 0), inp(6, 3), inp(6, 4), inp(6, 5), inp(6, 6)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
