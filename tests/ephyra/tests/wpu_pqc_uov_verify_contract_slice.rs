//! A2-1669: ROCK slice `wpu_pqc_uov_verify_contract` -- see
//! src/uov_verify_client.rs.

use a2_ephyra_adapter::case::{UvCase, UvInput, uv_gen};
use a2_ephyra_adapter::uov_verify_client::{UV_MUTATIONS, UvMut, UvMutantAudit, uv_audit_line, uv_mutation_audit, uv_pins, uv_tree, uv_witness_case, run_uv, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &UvCase) {
    match run_uv(c, UvMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> UvInput { UvInput { kind, p0, p1: 0, p2: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = uv_tree().expect("pinned tree resolves");
    for (name, ok) in uv_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&uv_witness_case());
    let case = uv_witness_case();
    assert!(case.in_support());
    let a = run_uv(&case, UvMut::Clean).unwrap();
    let b = run_uv(&case, UvMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&uv_witness_case());
    let audit = uv_mutation_audit();
    assert_eq!(audit.len(), UV_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", uv_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("uov:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-uv-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<UvMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("uv_cases").seed(0xA2_1669).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, uv_gen(), |case: UvCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_pqc_uov_verify_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1669).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("uv_shrink"), uv_gen(), |c: &UvCase| c.in_support(), |c: &UvCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("uv_mutate"), uv_gen(), |c: &UvCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        UvCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 6), inp(0, 11), inp(0, 15)] },
        UvCase { inputs: vec![inp(0, 7), inp(0, 9), inp(0, 10), inp(0, 12), inp(0, 13), inp(0, 14)] },
        UvCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 5), inp(1, 10), inp(1, 17), inp(1, 18)] },
        UvCase { inputs: vec![inp(2, 0), inp(2, 1)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
