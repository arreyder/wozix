//! A2-1866: ROCK slice `lsx_recursive_slice_contract` -- see src/lsx_recursive_slice.rs.
use a2_ephyra_adapter::case::{LxrCase, LxrInput, lxr_gen};
use a2_ephyra_adapter::lsx_recursive_slice::{
    LXR_MUTATIONS, LxrMut, LxrMutantAudit, lxr_audit_line, lxr_clean_shape, lxr_mutation_audit,
    lxr_pins, lxr_tree, lxr_witness_case, run_lxr, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &LxrCase) {
    match run_lxr(c, LxrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> LxrInput { LxrInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = lxr_tree().expect("pinned tree resolves");
    for (name, ok) in lxr_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = lxr_clean_shape().expect("clean shape");
    assert_eq!(shape, "slice[next_base=true cells_base=true child_base=true sort_slice=true] depth[guard=true ok_fn=true max=4] misc[header=true path_pool=true]");
}

#[test]
fn truth_table() {
        let r = run_lxr(&LxrCase { inputs: vec![inp(0, 1)] }, LxrMut::NextBase).unwrap();
        assert!(!r.passed, "kind 0/1 survived NextBase");
        let r = run_lxr(&LxrCase { inputs: vec![inp(1, 0)] }, LxrMut::CellsBase).unwrap();
        assert!(!r.passed, "kind 1/0 survived CellsBase");
        let r = run_lxr(&LxrCase { inputs: vec![inp(2, 2)] }, LxrMut::DepthGuard).unwrap();
        assert!(!r.passed, "kind 2/2 survived DepthGuard");
        let r = run_lxr(&LxrCase { inputs: vec![inp(2, 2)] }, LxrMut::DepthOkBound).unwrap();
        assert!(!r.passed, "kind 2/2 survived DepthOkBound");
        let r = run_lxr(&LxrCase { inputs: vec![inp(2, 2)] }, LxrMut::MaxDepth).unwrap();
        assert!(!r.passed, "kind 2/2 survived MaxDepth");
        let r = run_lxr(&LxrCase { inputs: vec![inp(4, 0)] }, LxrMut::HeaderDepth).unwrap();
        assert!(!r.passed, "kind 4/0 survived HeaderDepth");
        let r = run_lxr(&LxrCase { inputs: vec![inp(0, 1)] }, LxrMut::ChildBaseNext).unwrap();
        assert!(!r.passed, "kind 0/1 survived ChildBaseNext");
        let r = run_lxr(&LxrCase { inputs: vec![inp(5, 0)] }, LxrMut::SortSlice).unwrap();
        assert!(!r.passed, "kind 5/0 survived SortSlice");
        let r = run_lxr(&LxrCase { inputs: vec![inp(6, 0)] }, LxrMut::PathPoolSlot).unwrap();
        assert!(!r.passed, "kind 6/0 survived PathPoolSlot");
        let r = run_lxr(&LxrCase { inputs: vec![inp(0, 1)] }, LxrMut::ChildDepth).unwrap();
        assert!(!r.passed, "kind 0/1 survived ChildDepth");
        let r = run_lxr(&LxrCase { inputs: vec![inp(3, 1)] }, LxrMut::TruncPerLevel).unwrap();
        assert!(!r.passed, "kind 3/1 survived TruncPerLevel");
        let r = run_lxr(&LxrCase { inputs: vec![inp(0, 1)] }, LxrMut::BaseParam).unwrap();
        assert!(!r.passed, "kind 0/1 survived BaseParam");
}

#[test]
fn clean_witness_and_replay() {
    pass(&lxr_witness_case());
    let case = lxr_witness_case();
    assert!(case.in_support());
    let a = run_lxr(&case, LxrMut::Clean).unwrap();
    let b = run_lxr(&case, LxrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&lxr_witness_case());
    let audit = lxr_mutation_audit();
    assert_eq!(audit.len(), LXR_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", lxr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-lxr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<LxrMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("lxr_cases").seed(0xA2_1867).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, lxr_gen(), |case: LxrCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "lsx_recursive_slice_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1867).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("lxr_shrink"), lxr_gen(), |c: &LxrCase| c.in_support(), |c: &LxrCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("lxr_mutate"), lxr_gen(), |c: &LxrCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        LxrCase { inputs: vec![inp(0, 0)] },
        LxrCase { inputs: vec![inp(1, 0)] },
        LxrCase { inputs: vec![inp(2, 1)] },
        LxrCase { inputs: vec![inp(2, 2)] },
        LxrCase { inputs: vec![inp(3, 1)] },
        LxrCase { inputs: vec![inp(4, 0)] },
        LxrCase { inputs: vec![inp(6, 1)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
