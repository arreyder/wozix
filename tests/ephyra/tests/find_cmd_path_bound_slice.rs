//! A2-1943: ROCK slice `find_cmd_path_bound` -- see src/find_cmd_path_bound.rs.
use a2_ephyra_adapter::case::{FcpCase, FcpInput, fcp_gen, fcp_shrink_candidates};
use a2_ephyra_adapter::find_cmd_path_bound::{
    FCP_MUTATIONS, FcpMut, FcpMutantAudit, fcp_audit_line, fcp_clean_shape, fcp_mutation_audit,
    fcp_witness_case, run_fcp, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &FcpCase) {
    match run_fcp(c, FcpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, a: u32, b: u32, c: u32) -> FcpInput {
    FcpInput { kind, a, b, c }
}

#[test]
fn clean_shape_truth_table() {
    let shape = fcp_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "bounds[buf=65 dir_cap=48] witness[found=7 max_staged=65]"
    );
}

#[test]
fn truth_table() {
    let kills = [
        (inp(2, 17, 47, 1), FcpMut::UnboundedCompose),
        (inp(2, 17, 47, 1), FcpMut::OffByOneNul),
        (inp(2, 17, 47, 1), FcpMut::TruncateInsteadOfSkip),
        (inp(8, 255, 64, 0), FcpMut::U8Wrap),
        (inp(7, 12, 60, 1), FcpMut::DirCapIgnored),
        (inp(4, 12, 10, 1), FcpMut::NoSlash),
        (inp(5, 12, 10, 1), FcpMut::SlashWhenEmpty),
        (inp(3, 12, 10, 0), FcpMut::FirstEntryOnly),
        (inp(0, 17, 8, 1), FcpMut::CaseFold),
        (inp(1, 17, 46, 1), FcpMut::FitOff),
        (inp(9, 0, 10, 0), FcpMut::EmptyName),
    ];
    for (case, m) in kills {
        let c = FcpCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_fcp(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {}", m.tag(), case.kind);
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&fcp_witness_case());
    let case = fcp_witness_case();
    assert!(case.in_support());
    let a = run_fcp(&case, FcpMut::Clean).unwrap();
    let b = run_fcp(&case, FcpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&fcp_witness_case());
    let audit = fcp_mutation_audit();
    assert_eq!(audit.len(), FCP_MUTATIONS.len());
    assert!(audit.len() >= 8);
    for a in &audit {
        eprintln!("{}", fcp_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-fcp-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<FcpMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("fcp_cases").seed(0xA2_1943).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, fcp_gen(), |case: FcpCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "find_cmd_path_bound property failed:\n{report}");
    let base = Config::default().seed(0xA2_1943).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("fcp_shrink"), fcp_gen(), |c: &FcpCase| c.in_support(), |c: &FcpCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("fcp_mutate"), fcp_gen(), |c: &FcpCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = FcpCase { inputs: vec![inp(2, 255, 47, 1), inp(8, 255, 64, 0)] };
    let cands = fcp_shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, 17, 8, 1),
        inp(0, 17, 8, 0),
        inp(1, 17, 46, 1),
        inp(1, 0, 63, 0),
        inp(2, 17, 47, 1),
        inp(3, 12, 10, 0),
        inp(4, 12, 10, 1),
        inp(5, 12, 10, 1),
        inp(6, 12, 10, 1),
        inp(7, 12, 60, 1),
        inp(8, 255, 64, 0),
        inp(9, 0, 10, 0),
    ];
    for case in cases {
        let c = FcpCase { inputs: vec![case] };
        assert!(c.in_support());
        pass(&c);
    }
}
