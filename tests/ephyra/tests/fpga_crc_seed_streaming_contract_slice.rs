//! A2-1691: ROCK slice `fpga_crc_seed_streaming_contract` -- see
//! src/fpga_crc_seed.rs.

use a2_ephyra_adapter::case::{FcsCase, FcsInput, fcs_gen};
use a2_ephyra_adapter::fpga_crc_seed::{FCS_MUTATIONS, FcsMut, FcsMutantAudit, fcs_audit_line, fcs_mutation_audit, fcs_pins, fcs_tree, fcs_witness_case, run_fcs, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &FcsCase) {
    match run_fcs(c, FcsMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> FcsInput { FcsInput { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = fcs_tree().expect("pinned tree resolves");
    for (name, ok) in fcs_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&fcs_witness_case());
    let case = fcs_witness_case();
    assert!(case.in_support());
    let a = run_fcs(&case, FcsMut::Clean).unwrap();
    let b = run_fcs(&case, FcsMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&fcs_witness_case());
    let audit = fcs_mutation_audit();
    assert_eq!(audit.len(), FCS_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", fcs_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("fcs:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-fcs-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<FcsMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("fcs_cases").seed(0xA2_1691).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, fcs_gen(), |case: FcsCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "fpga_crc_seed_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1691).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("fcs_shrink"), fcs_gen(), |c: &FcsCase| c.in_support(), |c: &FcsCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("fcs_mutate"), fcs_gen(), |c: &FcsCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        FcsCase { inputs: vec![inp(0, 0), inp(0, 5), inp(0, 6)] },
        FcsCase { inputs: vec![FcsInput{kind:1,p0:0,p1:8,p2:0,p3:0}, FcsInput{kind:1,p0:1,p1:0,p2:0,p3:0}] },
        FcsCase { inputs: vec![FcsInput{kind:2,p0:1,p1:1,p2:0,p3:0}, FcsInput{kind:2,p0:0,p1:1,p2:0,p3:0}, FcsInput{kind:2,p0:1,p1:1,p2:1,p3:0}] },
        FcsCase { inputs: vec![inp(3, 0), inp(3, 1)] },
        FcsCase { inputs: vec![inp(4, 0), inp(4, 2)] },
        FcsCase { inputs: vec![inp(5, 0), inp(5, 1), inp(5, 3)] },
        FcsCase { inputs: vec![inp(6, 3), inp(6, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
