//! A2-1695: ROCK slice `msh_prefix_env_export_contract` -- see
//! src/msh_prefix_env.rs.

use a2_ephyra_adapter::case::{MpeCase, MpeInput, mpe_gen};
use a2_ephyra_adapter::msh_prefix_env::{MPE_MUTATIONS, MpeMut, MpeMutantAudit, mpe_audit_line, mpe_mutation_audit, mpe_pins, mpe_tree, mpe_witness_case, run_mpe, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MpeCase) {
    match run_mpe(c, MpeMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> MpeInput { MpeInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mpe_tree().expect("pinned tree resolves");
    for (name, ok) in mpe_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&mpe_witness_case());
    let case = mpe_witness_case();
    assert!(case.in_support());
    let a = run_mpe(&case, MpeMut::Clean).unwrap();
    let b = run_mpe(&case, MpeMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mpe_witness_case());
    let audit = mpe_mutation_audit();
    assert_eq!(audit.len(), MPE_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", mpe_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("mpe:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mpe-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MpeMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mpe_cases").seed(0xA2_1758).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mpe_gen(), |case: MpeCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "msh_prefix_env_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1758).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mpe_shrink"), mpe_gen(), |c: &MpeCase| c.in_support(), |c: &MpeCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mpe_mutate"), mpe_gen(), |c: &MpeCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        MpeCase { inputs: vec![MpeInput{kind:0,p0:0,p1:1,p2:0,p3:0}] },
        MpeCase { inputs: vec![MpeInput{kind:0,p0:1,p1:2,p2:0,p3:0}] },
        MpeCase { inputs: vec![MpeInput{kind:1,p0:0,p1:1,p2:0,p3:0}] },
        MpeCase { inputs: vec![MpeInput{kind:1,p0:1,p1:3,p2:1,p3:0}] },
        MpeCase { inputs: vec![MpeInput{kind:2,p0:1,p1:0,p2:0,p3:0}] },
        MpeCase { inputs: vec![inp(3, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
