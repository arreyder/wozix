//! A2-3891: ROCK `pd_stat_contract` (gh#35 Slice 2)
//! -- pin `17144f21`: PD_STAT (0xDE) 22-byte LE wire reply, SDK
//! native_fill offsets, scoped POSIX errno, credential access.
//! Ten mutants, all killed behaviourally (0 build-error/struct).

use a2_ephyra_adapter::case::{PdsCase, PdsInput, pds_gen};
use a2_ephyra_adapter::pd_stat::{PDS_MUTATIONS, PdsMut, PdsMutantAudit, pds_audit_line, pds_mutation_audit, pds_pins, pds_tree, pds_witness_case, run_pds, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PdsCase) {
    match run_pds(c, PdsMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> PdsInput {
    PdsInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = pds_tree().expect("pinned tree resolves");
    for (name, ok) in pds_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&pds_witness_case());
    let case = pds_witness_case();
    assert!(case.in_support());
    let a = run_pds(&case, PdsMut::Clean).unwrap();
    let b = run_pds(&case, PdsMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&pds_witness_case());
    let audit = pds_mutation_audit();
    assert_eq!(audit.len(), PDS_MUTATIONS.len());
    assert!(audit.len() >= 9);
    for a in &audit {
        eprintln!("{}", pds_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("pds:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-pds-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PdsMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("pds_cases").seed(0xA2_3891).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, pds_gen(), |case: PdsCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "pd_stat property failed:\n{report}");
    let base = Config::default().seed(0xA2_3891).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("pds_shrink"), pds_gen(), |c: &PdsCase| c.in_support(), |c: &PdsCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("pds_mutate"), pds_gen(), |c: &PdsCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        PdsCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        PdsCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        PdsCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        PdsCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
        PdsCase { inputs: (0..=5u32).map(|p0| PdsInput { kind: 1, p0, p1: 1, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }).collect() },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
