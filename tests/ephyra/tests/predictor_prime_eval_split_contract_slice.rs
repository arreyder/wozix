//! A2-1880: ROCK slice `predictor_prime_eval_split_contract` -- see src/predictor_prime_eval_split.rs.
use a2_ephyra_adapter::case::{PesCase, PesInput, pes_gen};
use a2_ephyra_adapter::predictor_prime_eval_split::{
    PES_MUTATIONS, PesMut, PesMutantAudit, pes_audit_line, pes_clean_shape, pes_mutation_audit,
    pes_pins, pes_tree, pes_witness_case, run_pes, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PesCase) {
    match run_pes(c, PesMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> PesInput { PesInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = pes_tree().expect("pinned tree resolves");
    for (name, ok) in pes_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = pes_clean_shape().expect("clean shape");
    assert_eq!(shape, "split[primefile_train=true train_only=true build_heldout=true] pinned[doc=true pin_q8=true threshold=205] misc[role=true evictions=true]");
}

#[test]
fn truth_table() {
        let r = run_pes(&PesCase { inputs: vec![inp(0, 0)] }, PesMut::PrimefileTrain).unwrap();
        assert!(!r.passed, "kind 0/0 survived PrimefileTrain");
        let r = run_pes(&PesCase { inputs: vec![inp(2, 0)] }, PesMut::PinnedProtection).unwrap();
        assert!(!r.passed, "kind 2/0 survived PinnedProtection");
        let r = run_pes(&PesCase { inputs: vec![inp(4, 1)] }, PesMut::PinQ8Threshold).unwrap();
        assert!(!r.passed, "kind 4/1 survived PinQ8Threshold");
        let r = run_pes(&PesCase { inputs: vec![inp(3, 1)] }, PesMut::BuildHeldout).unwrap();
        assert!(!r.passed, "kind 3/1 survived BuildHeldout");
        let r = run_pes(&PesCase { inputs: vec![inp(3, 0)] }, PesMut::RoleAbstraction).unwrap();
        assert!(!r.passed, "kind 3/0 survived RoleAbstraction");
        let r = run_pes(&PesCase { inputs: vec![inp(0, 0)] }, PesMut::TrainOnlyDoc).unwrap();
        assert!(!r.passed, "kind 0/0 survived TrainOnlyDoc");
        let r = run_pes(&PesCase { inputs: vec![inp(4, 0)] }, PesMut::EvictionPolicies).unwrap();
        assert!(!r.passed, "kind 4/0 survived EvictionPolicies");
        let r = run_pes(&PesCase { inputs: vec![inp(1, 1)] }, PesMut::PrimeOnEval).unwrap();
        assert!(!r.passed, "kind 1/1 survived PrimeOnEval");
        let r = run_pes(&PesCase { inputs: vec![inp(4, 1)] }, PesMut::PinShareValue).unwrap();
        assert!(!r.passed, "kind 4/1 survived PinShareValue");
        let r = run_pes(&PesCase { inputs: vec![inp(6, 0)] }, PesMut::HeldoutFamilies).unwrap();
        assert!(!r.passed, "kind 6/0 survived HeldoutFamilies");
        let r = run_pes(&PesCase { inputs: vec![inp(0, 0)] }, PesMut::SplitNames).unwrap();
        assert!(!r.passed, "kind 0/0 survived SplitNames");
        let r = run_pes(&PesCase { inputs: vec![inp(3, 0)] }, PesMut::RoleComment).unwrap();
        assert!(!r.passed, "kind 3/0 survived RoleComment");
}

#[test]
fn clean_witness_and_replay() {
    pass(&pes_witness_case());
    let case = pes_witness_case();
    assert!(case.in_support());
    let a = run_pes(&case, PesMut::Clean).unwrap();
    let b = run_pes(&case, PesMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&pes_witness_case());
    let audit = pes_mutation_audit();
    assert_eq!(audit.len(), PES_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", pes_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-pes-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PesMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("pes_cases").seed(0xA2_1881).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, pes_gen(), |case: PesCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "predictor_prime_eval_split_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1881).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("pes_shrink"), pes_gen(), |c: &PesCase| c.in_support(), |c: &PesCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("pes_mutate"), pes_gen(), |c: &PesCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        PesCase { inputs: vec![inp(0, 0)] },
        PesCase { inputs: vec![inp(1, 1)] },
        PesCase { inputs: vec![inp(2, 0)] },
        PesCase { inputs: vec![inp(2, 1)] },
        PesCase { inputs: vec![inp(3, 0)] },
        PesCase { inputs: vec![inp(4, 1)] },
        PesCase { inputs: vec![inp(5, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
