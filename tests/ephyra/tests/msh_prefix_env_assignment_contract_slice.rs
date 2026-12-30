//! A2-1866: ROCK slice `msh_prefix_env_assignment_contract` -- see src/msh_prefix_env_assignment.rs.
use a2_ephyra_adapter::case::{MpaCase, MpaInput, mpa_gen};
use a2_ephyra_adapter::msh_prefix_env_assignment::{
    MPA_MUTATIONS, MpaMut, MpaMutantAudit, mpa_audit_line, mpa_clean_shape, mpa_mutation_audit,
    mpa_pins, mpa_tree, mpa_witness_case, run_mpa, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MpaCase) {
    match run_mpa(c, MpaMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> MpaInput { MpaInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mpa_tree().expect("pinned tree resolves");
    for (name, ok) in mpa_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = mpa_clean_shape().expect("clean shape");
    assert_eq!(shape, "route[guard=true env=true expand_assigns=true expand_words=true pipe_guard=true] prov[cost60=true override_doc=true]");
}

#[test]
fn truth_table() {
        let r = run_mpa(&MpaCase { inputs: vec![inp(0, 0)] }, MpaMut::RouteGuard).unwrap();
        assert!(!r.passed, "kind 0/0 survived RouteGuard");
        let r = run_mpa(&MpaCase { inputs: vec![inp(0, 2)] }, MpaMut::BuiltinJudge).unwrap();
        assert!(!r.passed, "kind 0/2 survived BuiltinJudge");
        let r = run_mpa(&MpaCase { inputs: vec![inp(0, 3)] }, MpaMut::FuncJudge).unwrap();
        assert!(!r.passed, "kind 0/3 survived FuncJudge");
        let r = run_mpa(&MpaCase { inputs: vec![inp(1, 0)] }, MpaMut::EnvName).unwrap();
        assert!(!r.passed, "kind 1/0 survived EnvName");
        let r = run_mpa(&MpaCase { inputs: vec![inp(1, 0)] }, MpaMut::ExpandAssigns).unwrap();
        assert!(!r.passed, "kind 1/0 survived ExpandAssigns");
        let r = run_mpa(&MpaCase { inputs: vec![inp(3, 1)] }, MpaMut::PipeGuard).unwrap();
        assert!(!r.passed, "kind 3/1 survived PipeGuard");
        let r = run_mpa(&MpaCase { inputs: vec![inp(5, 0)] }, MpaMut::Cost60).unwrap();
        assert!(!r.passed, "kind 5/0 survived Cost60");
        let r = run_mpa(&MpaCase { inputs: vec![inp(2, 0)] }, MpaMut::OverrideDoc).unwrap();
        assert!(!r.passed, "kind 2/0 survived OverrideDoc");
        let r = run_mpa(&MpaCase { inputs: vec![inp(0, 4)] }, MpaMut::RouteWords).unwrap();
        assert!(!r.passed, "kind 0/4 survived RouteWords");
        let r = run_mpa(&MpaCase { inputs: vec![inp(0, 5)] }, MpaMut::RouteAssigns).unwrap();
        assert!(!r.passed, "kind 0/5 survived RouteAssigns");
        let r = run_mpa(&MpaCase { inputs: vec![inp(3, 0)] }, MpaMut::PipeStage).unwrap();
        assert!(!r.passed, "kind 3/0 survived PipeStage");
        let r = run_mpa(&MpaCase { inputs: vec![inp(1, 1)] }, MpaMut::ExpandWords).unwrap();
        assert!(!r.passed, "kind 1/1 survived ExpandWords");
}

#[test]
fn clean_witness_and_replay() {
    pass(&mpa_witness_case());
    let case = mpa_witness_case();
    assert!(case.in_support());
    let a = run_mpa(&case, MpaMut::Clean).unwrap();
    let b = run_mpa(&case, MpaMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mpa_witness_case());
    let audit = mpa_mutation_audit();
    assert_eq!(audit.len(), MPA_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", mpa_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mpa-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MpaMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mpa_cases").seed(0xA2_1866).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mpa_gen(), |case: MpaCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "msh_prefix_env_assignment_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1866).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mpa_shrink"), mpa_gen(), |c: &MpaCase| c.in_support(), |c: &MpaCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mpa_mutate"), mpa_gen(), |c: &MpaCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        MpaCase { inputs: vec![inp(0, 0)] },
        MpaCase { inputs: vec![inp(0, 2)] },
        MpaCase { inputs: vec![inp(1, 0)] },
        MpaCase { inputs: vec![inp(2, 0)] },
        MpaCase { inputs: vec![inp(3, 0)] },
        MpaCase { inputs: vec![inp(4, 0)] },
        MpaCase { inputs: vec![inp(5, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
