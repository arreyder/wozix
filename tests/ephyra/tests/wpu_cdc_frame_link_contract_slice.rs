//! A2-1880: ROCK slice `wpu_cdc_frame_link_contract` -- see src/wpu_cdc_frame_link.rs.
use a2_ephyra_adapter::case::{CdcCase, CdcInput, cdc_gen};
use a2_ephyra_adapter::wpu_cdc_frame_link::{
    CDC_MUTATIONS, CdcMut, CdcMutantAudit, cdc_audit_line, cdc_clean_shape, cdc_mutation_audit,
    cdc_pins, cdc_tree, cdc_witness_case, run_cdc, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CdcCase) {
    match run_cdc(c, CdcMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> CdcInput { CdcInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = cdc_tree().expect("pinned tree resolves");
    for (name, ok) in cdc_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = cdc_clean_shape().expect("clean shape");
    assert_eq!(shape, "link[crc=true find=true garbage=true oversize=true crc_check=true total=true timeout=true magic=true adapter=true]");
}

#[test]
fn truth_table() {
        let r = run_cdc(&CdcCase { inputs: vec![inp(0, 0)] }, CdcMut::Crc16).unwrap();
        assert!(!r.passed, "kind 0/0 survived Crc16");
        let r = run_cdc(&CdcCase { inputs: vec![inp(1, 1)] }, CdcMut::FindMagic).unwrap();
        assert!(!r.passed, "kind 1/1 survived FindMagic");
        let r = run_cdc(&CdcCase { inputs: vec![inp(1, 1)] }, CdcMut::GarbageDrop).unwrap();
        assert!(!r.passed, "kind 1/1 survived GarbageDrop");
        let r = run_cdc(&CdcCase { inputs: vec![inp(2, 1)] }, CdcMut::OversizeDrop).unwrap();
        assert!(!r.passed, "kind 2/1 survived OversizeDrop");
        let r = run_cdc(&CdcCase { inputs: vec![inp(2, 1)] }, CdcMut::OversizeBound).unwrap();
        assert!(!r.passed, "kind 2/1 survived OversizeBound");
        let r = run_cdc(&CdcCase { inputs: vec![inp(0, 2)] }, CdcMut::CrcCheck).unwrap();
        assert!(!r.passed, "kind 0/2 survived CrcCheck");
        let r = run_cdc(&CdcCase { inputs: vec![inp(2, 2)] }, CdcMut::TotalSize).unwrap();
        assert!(!r.passed, "kind 2/2 survived TotalSize");
        let r = run_cdc(&CdcCase { inputs: vec![inp(4, 0)] }, CdcMut::TimeoutClose).unwrap();
        assert!(!r.passed, "kind 4/0 survived TimeoutClose");
        let r = run_cdc(&CdcCase { inputs: vec![inp(0, 0)] }, CdcMut::MagicBytes).unwrap();
        assert!(!r.passed, "kind 0/0 survived MagicBytes");
        let r = run_cdc(&CdcCase { inputs: vec![inp(5, 0)] }, CdcMut::AdapterFeed).unwrap();
        assert!(!r.passed, "kind 5/0 survived AdapterFeed");
        let r = run_cdc(&CdcCase { inputs: vec![inp(0, 2)] }, CdcMut::CrcLsbFirst).unwrap();
        assert!(!r.passed, "kind 0/2 survived CrcLsbFirst");
        let r = run_cdc(&CdcCase { inputs: vec![inp(1, 0)] }, CdcMut::FindFromOne).unwrap();
        assert!(!r.passed, "kind 1/0 survived FindFromOne");
}

#[test]
fn clean_witness_and_replay() {
    pass(&cdc_witness_case());
    let case = cdc_witness_case();
    assert!(case.in_support());
    let a = run_cdc(&case, CdcMut::Clean).unwrap();
    let b = run_cdc(&case, CdcMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&cdc_witness_case());
    let audit = cdc_mutation_audit();
    assert_eq!(audit.len(), CDC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", cdc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-cdc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<CdcMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("cdc_cases").seed(0xA2_1880).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, cdc_gen(), |case: CdcCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_cdc_frame_link_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1880).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("cdc_shrink"), cdc_gen(), |c: &CdcCase| c.in_support(), |c: &CdcCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("cdc_mutate"), cdc_gen(), |c: &CdcCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        CdcCase { inputs: vec![inp(0, 0)] },
        CdcCase { inputs: vec![inp(0, 2)] },
        CdcCase { inputs: vec![inp(1, 1)] },
        CdcCase { inputs: vec![inp(2, 1)] },
        CdcCase { inputs: vec![inp(3, 0)] },
        CdcCase { inputs: vec![inp(4, 0)] },
        CdcCase { inputs: vec![inp(5, 1)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
