//! A2-1673: ROCK slice `wpu_shake_uov_contract` -- see
//! src/wpu_shake_uov.rs.

use a2_ephyra_adapter::case::{WsuCase, WsuInput, wsu_gen};
use a2_ephyra_adapter::wpu_shake_uov::{WSU_MUTATIONS, WsuMut, WsuMutantAudit, wsu_audit_line, wsu_mutation_audit, wsu_pins, wsu_tree, wsu_witness_case, run_wsu, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WsuCase) {
    match run_wsu(c, WsuMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WsuInput { WsuInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wsu_tree().expect("pinned tree resolves");
    for (name, ok) in wsu_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&wsu_witness_case());
    let case = wsu_witness_case();
    assert!(case.in_support());
    let a = run_wsu(&case, WsuMut::Clean).unwrap();
    let b = run_wsu(&case, WsuMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wsu_witness_case());
    let audit = wsu_mutation_audit();
    assert_eq!(audit.len(), WSU_MUTATIONS.len());
    assert!(audit.len() >= 10);
    for a in &audit {
        eprintln!("{}", wsu_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("wsu:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wsu-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WsuMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wsu_cases").seed(0xA2_1673).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wsu_gen(), |case: WsuCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_shake_uov_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1673).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wsu_shrink"), wsu_gen(), |c: &WsuCase| c.in_support(), |c: &WsuCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wsu_mutate"), wsu_gen(), |c: &WsuCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WsuCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 4), inp(0, 5)] },
        WsuCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5), inp(1, 6), inp(1, 7)] },
        WsuCase { inputs: vec![WsuInput{kind:2,p0:0,p1:6,p2:0,p3:0}, WsuInput{kind:2,p0:0,p1:3,p2:1,p3:0}] },
        WsuCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 4), inp(3, 7)] },
        WsuCase { inputs: vec![WsuInput{kind:4,p0:3,p1:0,p2:0,p3:0}, WsuInput{kind:4,p0:4,p1:0,p2:0,p3:0}, WsuInput{kind:4,p0:5,p1:1,p2:0,p3:0}] },
        WsuCase { inputs: vec![inp(5, 0), inp(5, 1), inp(5, 2), inp(5, 3), inp(5, 4), inp(5, 5)] },
        WsuCase { inputs: vec![WsuInput{kind:6,p0:1,p1:0,p2:3,p3:0}, WsuInput{kind:6,p0:1,p1:1,p2:0,p3:0}] },
        WsuCase { inputs: vec![WsuInput{kind:7,p0:1,p1:0,p2:0,p3:0}, WsuInput{kind:7,p0:0,p1:1,p2:1,p3:0}] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
