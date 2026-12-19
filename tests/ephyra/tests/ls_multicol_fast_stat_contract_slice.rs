//! A2-1853: ROCK slice `ls_multicol_fast_stat_contract` -- see src/ls_multicol_fast_stat.rs.
use a2_ephyra_adapter::case::{LmcCase, LmcInput, lmc_gen};
use a2_ephyra_adapter::ls_multicol_fast_stat::{
    LMC_MUTATIONS, LmcMut, LmcMutantAudit, lmc_audit_line, lmc_clean_shape, lmc_mutation_audit,
    lmc_pins, lmc_tree, lmc_witness_case, run_lmc, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &LmcCase) {
    match run_lmc(c, LmcMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> LmcInput { LmcInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = lmc_tree().expect("pinned tree resolves");
    for (name, ok) in lmc_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = lmc_clean_shape().expect("clean shape");
    assert_eq!(shape, "mode[multi=true width_call=true] width[fallback=true clamp=255 absurd=true] layout[max_cols=64 pad2=true] faststat[dir=true ptype=true] buf[size=512 flush_fill=true]");
}

#[test]
fn truth_table() {
        let r = run_lmc(&LmcCase { inputs: vec![inp(0, 0)] }, LmcMut::MultiGate).unwrap();
        assert!(!r.passed, "kind 0/0 survived MultiGate");
        let r = run_lmc(&LmcCase { inputs: vec![inp(0, 2)] }, LmcMut::LongGate).unwrap();
        assert!(!r.passed, "kind 0/2 survived LongGate");
        let r = run_lmc(&LmcCase { inputs: vec![inp(0, 0)] }, LmcMut::WidthCall).unwrap();
        assert!(!r.passed, "kind 0/0 survived WidthCall");
        let r = run_lmc(&LmcCase { inputs: vec![inp(1, 6)] }, LmcMut::WidthFallback).unwrap();
        assert!(!r.passed, "kind 1/6 survived WidthFallback");
        let r = run_lmc(&LmcCase { inputs: vec![inp(1, 4)] }, LmcMut::WidthClamp).unwrap();
        assert!(!r.passed, "kind 1/4 survived WidthClamp");
        let r = run_lmc(&LmcCase { inputs: vec![inp(1, 5)] }, LmcMut::WidthAbsurd).unwrap();
        assert!(!r.passed, "kind 1/5 survived WidthAbsurd");
        let r = run_lmc(&LmcCase { inputs: vec![inp(2, 0)] }, LmcMut::MaxCols).unwrap();
        assert!(!r.passed, "kind 2/0 survived MaxCols");
        let r = run_lmc(&LmcCase { inputs: vec![inp(2, 1)] }, LmcMut::Padding2).unwrap();
        assert!(!r.passed, "kind 2/1 survived Padding2");
        let r = run_lmc(&LmcCase { inputs: vec![inp(6, 0)] }, LmcMut::DirKind).unwrap();
        assert!(!r.passed, "kind 6/0 survived DirKind");
        let r = run_lmc(&LmcCase { inputs: vec![inp(6, 1)] }, LmcMut::PtypeExec).unwrap();
        assert!(!r.passed, "kind 6/1 survived PtypeExec");
        let r = run_lmc(&LmcCase { inputs: vec![inp(5, 1)] }, LmcMut::FlushAtFill).unwrap();
        assert!(!r.passed, "kind 5/1 survived FlushAtFill");
        let r = run_lmc(&LmcCase { inputs: vec![inp(5, 0)] }, LmcMut::BufSize).unwrap();
        assert!(!r.passed, "kind 5/0 survived BufSize");
}

#[test]
fn clean_witness_and_replay() {
    pass(&lmc_witness_case());
    let case = lmc_witness_case();
    assert!(case.in_support());
    let a = run_lmc(&case, LmcMut::Clean).unwrap();
    let b = run_lmc(&case, LmcMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&lmc_witness_case());
    let audit = lmc_mutation_audit();
    assert_eq!(audit.len(), LMC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", lmc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-lmc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<LmcMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("lmc_cases").seed(0xA2_1853).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, lmc_gen(), |case: LmcCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "ls_multicol_fast_stat_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1853).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("lmc_shrink"), lmc_gen(), |c: &LmcCase| c.in_support(), |c: &LmcCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("lmc_mutate"), lmc_gen(), |c: &LmcCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        LmcCase { inputs: vec![inp(0, 0)] },
        LmcCase { inputs: vec![inp(0, 2)] },
        LmcCase { inputs: vec![inp(1, 4)] },
        LmcCase { inputs: vec![inp(2, 0)] },
        LmcCase { inputs: vec![inp(4, 0)] },
        LmcCase { inputs: vec![inp(5, 1)] },
        LmcCase { inputs: vec![inp(6, 1)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
