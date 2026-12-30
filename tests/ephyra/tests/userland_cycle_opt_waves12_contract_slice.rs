//! A2-1695: ROCK slice `userland_cycle_opt_waves12_contract` -- see
//! src/cycle_waves.rs.

use a2_ephyra_adapter::case::{CwoCase, CwoInput, cwo_gen};
use a2_ephyra_adapter::cycle_waves::{CWO_MUTATIONS, CwoMut, CwoMutantAudit, cwo_audit_line, cwo_mutation_audit, cwo_pins, cwo_tree, cwo_witness_case, run_cwo, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CwoCase) {
    match run_cwo(c, CwoMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> CwoInput { CwoInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = cwo_tree().expect("pinned tree resolves");
    for (name, ok) in cwo_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&cwo_witness_case());
    let case = cwo_witness_case();
    assert!(case.in_support());
    let a = run_cwo(&case, CwoMut::Clean).unwrap();
    let b = run_cwo(&case, CwoMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&cwo_witness_case());
    let audit = cwo_mutation_audit();
    assert_eq!(audit.len(), CWO_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", cwo_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("cwo:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-cwo-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<CwoMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("cwo_cases").seed(0xA2_1734).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, cwo_gen(), |case: CwoCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "cycle_waves_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1734).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("cwo_shrink"), cwo_gen(), |c: &CwoCase| c.in_support(), |c: &CwoCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("cwo_mutate"), cwo_gen(), |c: &CwoCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        CwoCase { inputs: vec![inp(0, 0), inp(0, 2), inp(0, 3)] },
        CwoCase { inputs: vec![inp(1, 0), inp(1, 4), inp(1, 7)] },
        CwoCase { inputs: vec![inp(2, 0), inp(2, 3)] },
        CwoCase { inputs: vec![CwoInput{kind:3,p0:1,p1:1,p2:0,p3:0}] },
        CwoCase { inputs: vec![inp(4, 2), inp(4, 3)] },
        CwoCase { inputs: vec![inp(5, 0), inp(5, 3)] },
        CwoCase { inputs: vec![inp(6, 0), inp(6, 4)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
