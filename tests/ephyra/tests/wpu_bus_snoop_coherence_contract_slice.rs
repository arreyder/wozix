//! A2-1678: ROCK slice `wpu_bus_snoop_coherence_contract` -- see
//! src/wpu_bus_coherence.rs.

use a2_ephyra_adapter::case::{WbcCase, WbcInput, wbc_gen};
use a2_ephyra_adapter::wpu_bus_coherence::{WBC_MUTATIONS, WbcMut, WbcMutantAudit, wbc_audit_line, wbc_mutation_audit, wbc_pins, wbc_tree, wbc_witness_case, run_wbc, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WbcCase) {
    match run_wbc(c, WbcMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WbcInput { WbcInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wbc_tree().expect("pinned tree resolves");
    for (name, ok) in wbc_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&wbc_witness_case());
    let case = wbc_witness_case();
    assert!(case.in_support());
    let a = run_wbc(&case, WbcMut::Clean).unwrap();
    let b = run_wbc(&case, WbcMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wbc_witness_case());
    let audit = wbc_mutation_audit();
    assert_eq!(audit.len(), WBC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wbc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("wbc:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wbc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WbcMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wbc_cases").seed(0xA2_1678).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wbc_gen(), |case: WbcCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_bus_snoop_coherence_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1678).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wbc_shrink"), wbc_gen(), |c: &WbcCase| c.in_support(), |c: &WbcCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wbc_mutate"), wbc_gen(), |c: &WbcCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WbcCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3)] },
        WbcCase { inputs: vec![WbcInput{kind:1,p0:3,p1:0,p2:3,p3:0}, WbcInput{kind:1,p0:4,p1:0,p2:3,p3:0}, WbcInput{kind:1,p0:6,p1:0,p2:71,p3:0}, WbcInput{kind:1,p0:1,p1:0,p2:3,p3:0}] },
        WbcCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        WbcCase { inputs: vec![WbcInput{kind:3,p0:3,p1:0,p2:0,p3:0}, WbcInput{kind:3,p0:3,p1:0,p2:1,p3:0}, WbcInput{kind:3,p0:3,p1:0,p2:0,p3:1}] },
        WbcCase { inputs: vec![inp(4, 3), inp(4, 4), inp(4, 5)] },
        WbcCase { inputs: vec![inp(5, 0), inp(5, 3), inp(5, 5)] },
        WbcCase { inputs: vec![inp(6, 0), inp(6, 3), inp(6, 4), inp(6, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
