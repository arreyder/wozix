//! A2-1695: ROCK slice `direct_pty_console_busy_contract` -- see
//! src/direct_pty_console.rs.

use a2_ephyra_adapter::case::{DpcCase, DpcInput, dpc_gen};
use a2_ephyra_adapter::direct_pty_console::{DPC_MUTATIONS, DpcMut, DpcMutantAudit, dpc_audit_line, dpc_mutation_audit, dpc_pins, dpc_tree, dpc_witness_case, run_dpc, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &DpcCase) {
    match run_dpc(c, DpcMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> DpcInput { DpcInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = dpc_tree().expect("pinned tree resolves");
    for (name, ok) in dpc_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&dpc_witness_case());
    let case = dpc_witness_case();
    assert!(case.in_support());
    let a = run_dpc(&case, DpcMut::Clean).unwrap();
    let b = run_dpc(&case, DpcMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&dpc_witness_case());
    let audit = dpc_mutation_audit();
    assert_eq!(audit.len(), DPC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", dpc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("dpc:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-dpc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<DpcMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("dpc_cases").seed(0xA2_1738).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, dpc_gen(), |case: DpcCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "direct_pty_console_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1738).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("dpc_shrink"), dpc_gen(), |c: &DpcCase| c.in_support(), |c: &DpcCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("dpc_mutate"), dpc_gen(), |c: &DpcCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        DpcCase { inputs: vec![inp(0, 0), inp(0, 3)] },
        DpcCase { inputs: vec![inp(1, 0), inp(1, 1)] },
        DpcCase { inputs: vec![inp(2, 0), inp(2, 1)] },
        DpcCase { inputs: vec![inp(3, 0), inp(3, 2), inp(3, 3)] },
        DpcCase { inputs: vec![DpcInput{kind:4,p0:1,p1:0,p2:0,p3:0}, DpcInput{kind:4,p0:15,p1:1,p2:0,p3:0}] },
        DpcCase { inputs: vec![inp(5, 0), inp(5, 1), inp(5, 4)] },
        DpcCase { inputs: vec![inp(6, 0), inp(6, 3)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
