//! A2-1691: ROCK slice `wpu_wpupred_multibank_contract` -- see
//! src/wpupred_multibank.rs.

use a2_ephyra_adapter::case::{WpmCase, WpmInput, wpm_gen};
use a2_ephyra_adapter::wpupred_multibank::{WPM_MUTATIONS, WpmMut, WpmMutantAudit, wpm_audit_line, wpm_mutation_audit, wpm_pins, wpm_tree, wpm_witness_case, run_wpm, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WpmCase) {
    match run_wpm(c, WpmMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WpmInput { WpmInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wpm_tree().expect("pinned tree resolves");
    for (name, ok) in wpm_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&wpm_witness_case());
    let case = wpm_witness_case();
    assert!(case.in_support());
    let a = run_wpm(&case, WpmMut::Clean).unwrap();
    let b = run_wpm(&case, WpmMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wpm_witness_case());
    let audit = wpm_mutation_audit();
    assert_eq!(audit.len(), WPM_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wpm_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("wpm:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wpm-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WpmMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wpm_cases").seed(0xA2_1691).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wpm_gen(), |case: WpmCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpupred_multibank_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1691).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wpm_shrink"), wpm_gen(), |c: &WpmCase| c.in_support(), |c: &WpmCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wpm_mutate"), wpm_gen(), |c: &WpmCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WpmCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 3)] },
        WpmCase { inputs: vec![WpmInput{kind:1,p0:1,p1:0,p2:0,p3:0}, WpmInput{kind:1,p0:1,p1:1,p2:0,p3:0}, WpmInput{kind:1,p0:0,p1:0,p2:0,p3:0}] },
        WpmCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 3), inp(2, 4)] },
        WpmCase { inputs: vec![WpmInput{kind:3,p0:0,p1:0,p2:0,p3:0}, WpmInput{kind:3,p0:0,p1:1,p2:0,p3:0}] },
        WpmCase { inputs: vec![inp(4, 0), inp(4, 3), inp(4, 5)] },
        WpmCase { inputs: vec![WpmInput{kind:5,p0:7,p1:3,p2:0,p3:3}, WpmInput{kind:5,p0:2,p1:2,p2:2,p3:2}] },
        WpmCase { inputs: vec![inp(6, 0), inp(6, 1), inp(6, 3), inp(6, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
