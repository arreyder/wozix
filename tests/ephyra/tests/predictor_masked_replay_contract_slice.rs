//! A2-1853: ROCK slice `predictor_masked_replay_contract` -- see src/predictor_masked_replay.rs.
use a2_ephyra_adapter::case::{PmrCase, PmrInput, pmr_gen};
use a2_ephyra_adapter::predictor_masked_replay::{
    PMR_MUTATIONS, PmrMut, PmrMutantAudit, pmr_audit_line, pmr_clean_shape, pmr_mutation_audit,
    pmr_pins, pmr_tree, pmr_witness_case, run_pmr, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PmrCase) {
    match run_pmr(c, PmrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> PmrInput { PmrInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = pmr_tree().expect("pinned tree resolves");
    for (name, ok) in pmr_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = pmr_clean_shape().expect("clean shape");
    assert_eq!(shape, "mask[marker=true cpu_sync_forbidden=true fail_closed=true] cost[spec=10 queue=8] pred[prime=true theta06=true] dma_model_only=true");
}

#[test]
fn truth_table() {
        let r = run_pmr(&PmrCase { inputs: vec![inp(0, 0)] }, PmrMut::MaskMarker).unwrap();
        assert!(!r.passed, "kind 0/0 survived MaskMarker");
        let r = run_pmr(&PmrCase { inputs: vec![inp(0, 3)] }, PmrMut::MaskForbiddenSync).unwrap();
        assert!(!r.passed, "kind 0/3 survived MaskForbiddenSync");
        let r = run_pmr(&PmrCase { inputs: vec![inp(0, 6)] }, PmrMut::FailClosed).unwrap();
        assert!(!r.passed, "kind 0/6 survived FailClosed");
        let r = run_pmr(&PmrCase { inputs: vec![inp(1, 0)] }, PmrMut::SpecCost).unwrap();
        assert!(!r.passed, "kind 1/0 survived SpecCost");
        let r = run_pmr(&PmrCase { inputs: vec![inp(5, 1)] }, PmrMut::QueueDepth).unwrap();
        assert!(!r.passed, "kind 5/1 survived QueueDepth");
        let r = run_pmr(&PmrCase { inputs: vec![inp(3, 0)] }, PmrMut::PrimeMethod).unwrap();
        assert!(!r.passed, "kind 3/0 survived PrimeMethod");
        let r = run_pmr(&PmrCase { inputs: vec![inp(6, 0)] }, PmrMut::DmaCostModel).unwrap();
        assert!(!r.passed, "kind 6/0 survived DmaCostModel");
        let r = run_pmr(&PmrCase { inputs: vec![inp(6, 1)] }, PmrMut::Theta).unwrap();
        assert!(!r.passed, "kind 6/1 survived Theta");
        let r = run_pmr(&PmrCase { inputs: vec![inp(0, 1)] }, PmrMut::ObservableSlotSubmit).unwrap();
        assert!(!r.passed, "kind 0/1 survived ObservableSlotSubmit");
        let r = run_pmr(&PmrCase { inputs: vec![inp(0, 4)] }, PmrMut::ForbiddenCpuPc).unwrap();
        assert!(!r.passed, "kind 0/4 survived ForbiddenCpuPc");
        let r = run_pmr(&PmrCase { inputs: vec![inp(0, 2)] }, PmrMut::ObservableBusWrite).unwrap();
        assert!(!r.passed, "kind 0/2 survived ObservableBusWrite");
        let r = run_pmr(&PmrCase { inputs: vec![inp(0, 1)] }, PmrMut::MaskServiceHistory).unwrap();
        assert!(!r.passed, "kind 0/1 survived MaskServiceHistory");
}

#[test]
fn clean_witness_and_replay() {
    pass(&pmr_witness_case());
    let case = pmr_witness_case();
    assert!(case.in_support());
    let a = run_pmr(&case, PmrMut::Clean).unwrap();
    let b = run_pmr(&case, PmrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&pmr_witness_case());
    let audit = pmr_mutation_audit();
    assert_eq!(audit.len(), PMR_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", pmr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-pmr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PmrMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("pmr_cases").seed(0xA2_1854).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, pmr_gen(), |case: PmrCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "predictor_masked_replay_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1854).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("pmr_shrink"), pmr_gen(), |c: &PmrCase| c.in_support(), |c: &PmrCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("pmr_mutate"), pmr_gen(), |c: &PmrCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        PmrCase { inputs: vec![inp(0, 0)] },
        PmrCase { inputs: vec![inp(0, 3)] },
        PmrCase { inputs: vec![inp(1, 0)] },
        PmrCase { inputs: vec![inp(2, 0)] },
        PmrCase { inputs: vec![inp(3, 0)] },
        PmrCase { inputs: vec![inp(5, 1)] },
        PmrCase { inputs: vec![inp(6, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
