//! A2-1955: ROCK slice `msh_cmd_pos_reserved` -- see src/msh_cmd_pos_reserved.rs.
use a2_ephyra_adapter::case::{McpCase, McpInput, mcp_gen, mcp_shrink_candidates};
use a2_ephyra_adapter::msh_cmd_pos_reserved::{
    MCP_MUTATIONS, McpMut, McpMutantAudit, mcp_audit_line, mcp_clean_shape, mcp_mutation_audit,
    mcp_witness_case, run_mcp, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &McpCase) {
    match run_mcp(c, McpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, a: u32, c: u32) -> McpInput {
    McpInput { kind, a, b: 0, c }
}

#[test]
fn clean_shape_truth_table() {
    let shape = mcp_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "witness[inputs=25 hits=16 openers=15 unbalanced=0]"
    );
}

#[test]
fn truth_table() {
    let kills = [
        (inp(0, 0, 0), McpMut::ArgMatch),
        (inp(6, 0, 0), McpMut::PrefixMatch),
        (inp(0, 0, 1), McpMut::CaseFold),
        (inp(7, 0, 0), McpMut::NoSepAfter),
        (inp(8, 0, 0), McpMut::NoSepBefore),
        (inp(10, 0, 0), McpMut::SepResetMissing),
        (inp(2, 3, 0), McpMut::WsNotSkipped),
        (inp(9, 0, 0), McpMut::InNotPositional),
        (inp(4, 0, 0), McpMut::NoQuoteSkip),
        (inp(5, 0, 0), McpMut::NoCommentSkip),
        (inp(11, 1, 0), McpMut::OpenerKindCollapse),
        (inp(2, 1, 0), McpMut::CloserLength),
    ];
    for (case, m) in kills {
        let c = McpCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_mcp(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {}", m.tag(), case.kind);
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&mcp_witness_case());
    let case = mcp_witness_case();
    assert!(case.in_support());
    let a = run_mcp(&case, McpMut::Clean).unwrap();
    let b = run_mcp(&case, McpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mcp_witness_case());
    let audit = mcp_mutation_audit();
    assert_eq!(audit.len(), MCP_MUTATIONS.len());
    assert!(audit.len() >= 8);
    for a in &audit {
        eprintln!("{}", mcp_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mcp-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<McpMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mcp_cases").seed(0xA2_1955).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mcp_gen(), |case: McpCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "msh_cmd_pos_reserved property failed:\n{report}");
    let base = Config::default().seed(0xA2_1955).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mcp_shrink"), mcp_gen(), |c: &McpCase| c.in_support(), |c: &McpCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mcp_mutate"), mcp_gen(), |c: &McpCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = McpCase { inputs: vec![inp(0, 0, 1), inp(2, 3, 0)] };
    let cands = mcp_shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, 0, 0),
        inp(0, 0, 1),
        inp(1, 2, 0),
        inp(2, 0, 0),
        inp(2, 1, 0),
        inp(2, 3, 0),
        inp(3, 0, 0),
        inp(3, 1, 0),
        inp(4, 0, 0),
        inp(5, 0, 0),
        inp(6, 0, 0),
        inp(7, 0, 0),
        inp(8, 0, 0),
        inp(9, 0, 0),
        inp(10, 0, 0),
        inp(11, 1, 0),
    ];
    for case in cases {
        let c = McpCase { inputs: vec![case] };
        assert!(c.in_support());
        pass(&c);
    }
}
