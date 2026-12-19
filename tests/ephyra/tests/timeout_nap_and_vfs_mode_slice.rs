//! A2-1967: ROCK slice `timeout_nap_and_vfs_mode` -- see src/timeout_nap_and_vfs_mode.rs.
use a2_ephyra_adapter::case::{TnvCase, TnvInput, tnv_gen, tnv_shrink_candidates};
use a2_ephyra_adapter::timeout_nap_and_vfs_mode::{
    TNV_MUTATIONS, TnvMut, TnvMutantAudit, run_tnv, tnv_audit_line, tnv_clean_shape,
    tnv_mutation_audit, tnv_witness_case, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &TnvCase) {
    match run_tnv(c, TnvMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, a: u32) -> TnvInput {
    TnvInput { kind, a, b: 0, c: 0 }
}

#[test]
fn clean_shape_truth_table() {
    let shape = tnv_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "witness[inputs=17 long_child_polls=311 kill_late=2 tickless_rc=125 vfs_ok=5 vfs_fail=3 napstep=4 hz=60]"
    );
}

#[test]
fn truth_table() {
    let kills = [
        (inp(0, 0), TnvMut::BusyPoll),
        (inp(3, 0), TnvMut::DeadlineOffByOne),
        (inp(1, 0), TnvMut::WrongRc),
        (inp(1, 0), TnvMut::Oversleep),
        (inp(2, 0), TnvMut::NoGraceKill),
        (inp(4, 0), TnvMut::NapOnTickless),
        (inp(6, 0), TnvMut::NoAbsolutize),
        (inp(7, 0), TnvMut::AlwaysFallback),
        (inp(8, 0), TnvMut::NoFallback),
        (inp(9, 0), TnvMut::TwoWayRepresentable),
        (inp(11, 0), TnvMut::ModeMaskWrong),
        (inp(11, 0), TnvMut::TypeClobber),
        (inp(11, 0), TnvMut::NoPersist),
        (inp(10, 0), TnvMut::EnoentOk),
    ];
    for (case, m) in kills {
        let c = TnvCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_tnv(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {}", m.tag(), case.kind);
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&tnv_witness_case());
    let case = tnv_witness_case();
    assert!(case.in_support());
    let a = run_tnv(&case, TnvMut::Clean).unwrap();
    let b = run_tnv(&case, TnvMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&tnv_witness_case());
    let audit = tnv_mutation_audit();
    assert_eq!(audit.len(), TNV_MUTATIONS.len());
    assert!(audit.len() >= 8);
    for a in &audit {
        eprintln!("{}", tnv_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-tnv-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<TnvMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("tnv_cases").seed(0xA2_1967).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, tnv_gen(), |case: TnvCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "timeout_nap_and_vfs_mode property failed:\n{report}");
    let base = Config::default().seed(0xA2_1967).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("tnv_shrink"), tnv_gen(), |c: &TnvCase| c.in_support(), |c: &TnvCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("tnv_mutate"), tnv_gen(), |c: &TnvCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = TnvCase { inputs: vec![inp(0, 1), inp(11, 1)] };
    let cands = tnv_shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn contract_corners() {
    // A child that finishes at the deadline tick is reaped, not killed.
    let c = TnvCase { inputs: vec![inp(3, 0)] };
    let r = run_tnv(&c, TnvMut::Clean).unwrap();
    assert!(r.passed);
    // The timeout kill lands within one nap step of the deadline.
    let c = TnvCase { inputs: vec![inp(1, 0)] };
    let line = format!("{:?}", run_tnv(&c, TnvMut::Clean).unwrap());
    assert!(line.contains("passed: true"));
    // A tickless machine is refused before any child exists.
    let c = TnvCase { inputs: vec![inp(5, 0)] };
    let r = run_tnv(&c, TnvMut::Clean).unwrap();
    assert!(r.passed);
}
