//! A2-1570: ROCK Slice 115 `maux_rescue_image_contract`
//! -- pin `77365fba`: Drive-7 `maux-rescue.hdv` builder + HOST suite +
//! manifest (2 MiB, deterministic SOURCE_DATE_EPOCH posture, curated
//! recovery roster, non-destructive/isolated build). 16 mutants, all
//! killed behaviourally with an audit log (0 build-error, 0 struct-only
//! kills).

use a2_ephyra_adapter::case::{MriCase, MriInput, mri_gen};
use a2_ephyra_adapter::maux_rescue_image_contract::{MRI_MUTATIONS, MriMut, MriMutantAudit, mri_audit_line, mri_mutation_audit, mri_pins, mri_tree, mri_witness_case, run_mri, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MriCase) {
    match run_mri(c, MriMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> MriInput {
    MriInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mri_tree().expect("pinned tree resolves");
    for (name, ok) in mri_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&mri_witness_case());
    let case = mri_witness_case();
    assert!(case.in_support());
    let a = run_mri(&case, MriMut::Clean).unwrap();
    let b = run_mri(&case, MriMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mri_witness_case());
    let audit = mri_mutation_audit();
    assert_eq!(audit.len(), MRI_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", mri_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("mri:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mri-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MriMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mri_cases").seed(0xA2_1571).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mri_gen(), |case: MriCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "maux_rescue_image_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1571).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mri_shrink"), mri_gen(), |c: &MriCase| c.in_support(), |c: &MriCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mri_mutate"), mri_gen(), |c: &MriCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        MriCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5), inp(0, 6), inp(0, 7)] },
        MriCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        MriCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
