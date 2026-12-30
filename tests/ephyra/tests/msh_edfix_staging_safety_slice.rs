//! A2-1933: ROCK slice `msh_edfix_staging_safety` -- see src/msh_edfix_staging_safety.rs.
use a2_ephyra_adapter::case::{MesCase, MesInput, mes_gen, mes_shrink_candidates};
use a2_ephyra_adapter::msh_edfix_staging_safety::{
    MES_MUTATIONS, MesMut, MesMutantAudit, mes_audit_line, mes_clean_shape, mes_mutation_audit,
    mes_witness_case, run_mes, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MesCase) {
    match run_mes(c, MesMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, a: u32, b: u32) -> MesInput {
    MesInput { kind, a, b, c: 1 }
}

#[test]
fn clean_shape_truth_table() {
    let shape = mes_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "bounds[max_line=254 fbuf=256 single_tail=120] witness[writes=3450 max_write=256]"
    );
}

#[test]
fn truth_table() {
    let kills = [
        (inp(7, 254, 126), MesMut::UnchunkedStage),
        (inp(2, 254, 0), MesMut::U8Wrap),
        (inp(0, 1, 0), MesMut::ThreeWriteBs),
        (inp(1, 130, 10), MesMut::WrongCursorMidline),
        (inp(4, 200, 0), MesMut::NoTailShift),
        (inp(0, 1, 0), MesMut::EraseTwoCells),
        (inp(3, 254, 1), MesMut::SetNoClear),
        (inp(5, 200, 100), MesMut::DelNoNul),
        (inp(1, 130, 10), MesMut::MidlineUnbatched),
        (inp(1, 10, 0), MesMut::BsAtZero),
    ];
    for (case, m) in kills {
        let c = MesCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_mes(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {} a={} b={}", m.tag(), case.kind, case.a, case.b);
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&mes_witness_case());
    let case = mes_witness_case();
    assert!(case.in_support());
    let a = run_mes(&case, MesMut::Clean).unwrap();
    let b = run_mes(&case, MesMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&mes_witness_case());
    let audit = mes_mutation_audit();
    assert_eq!(audit.len(), MES_MUTATIONS.len());
    assert!(audit.len() >= 8);
    for a in &audit {
        eprintln!("{}", mes_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-mes-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MesMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mes_cases").seed(0xA2_1933).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, mes_gen(), |case: MesCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "msh_edfix_staging_safety property failed:\n{report}");
    let base = Config::default().seed(0xA2_1933).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("mes_shrink"), mes_gen(), |c: &MesCase| c.in_support(), |c: &MesCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("mes_mutate"), mes_gen(), |c: &MesCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = MesCase { inputs: vec![inp(0, 254, 0), inp(7, 254, 126)] };
    let cands = mes_shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, 1, 0),
        inp(0, 254, 0),
        inp(1, 130, 10),
        inp(1, 254, 100),
        inp(1, 10, 0),
        inp(2, 254, 0),
        inp(3, 254, 1),
        inp(4, 200, 0),
        inp(4, 254, 1),
        inp(5, 200, 100),
        inp(6, 254, 10),
        inp(7, 254, 126),
        inp(7, 254, 125),
        inp(7, 254, 54),
        inp(7, 254, 0),
    ];
    for case in cases {
        let c = MesCase { inputs: vec![case] };
        assert!(c.in_support());
        pass(&c);
    }
}
