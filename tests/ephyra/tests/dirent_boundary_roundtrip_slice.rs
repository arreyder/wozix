//! A2-1933: ROCK slice `dirent_boundary_roundtrip` -- see src/dirent_boundary_roundtrip.rs.
use a2_ephyra_adapter::case::{DbrCase, DbrInput, dbr_gen, dbr_shrink_candidates};
use a2_ephyra_adapter::dirent_boundary_roundtrip::{
    DBR_MUTATIONS, DbrMut, DbrMutantAudit, dbr_audit_line, dbr_clean_shape, dbr_mutation_audit,
    dbr_witness_case, run_dbr, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &DbrCase) {
    match run_dbr(c, DbrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, n: u32, holes: u32) -> DbrInput {
    DbrInput { kind, n, holes, seed: 0 }
}

#[test]
fn clean_shape_truth_table() {
    let shape = dbr_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "geometry[entlen=56 epb=9] fixtures[boundary=7 multi=26 exact17=17 all30=30] emitted=17 fcount=17 zeroed=0"
    );
}

#[test]
fn truth_table() {
    let kills = [
        (inp(0, 7, 0), DbrMut::Name15Cap),
        (inp(0, 7, 0), DbrMut::OffByOneLen),
        (inp(0, 7, 0), DbrMut::DropLastSlot),
        (inp(7, 12, 3), DbrMut::HoleNotSkipped),
        (inp(1, 12, 0), DbrMut::CaseFold),
        (inp(0, 7, 0), DbrMut::StrideNarrow),
        (inp(0, 7, 0), DbrMut::ContIgnored),
        (inp(0, 7, 0), DbrMut::InoLost),
        (inp(0, 7, 0), DbrMut::TrailingGarbage),
        (inp(2, 26, 0), DbrMut::BlockSkipFirst),
        (inp(2, 26, 0), DbrMut::BoundarySwap),
        (inp(3, 18, 3), DbrMut::CountHoles),
    ];
    for (case, m) in kills {
        let c = DbrCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_dbr(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {}", m.tag(), case.kind);
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&dbr_witness_case());
    let case = dbr_witness_case();
    assert!(case.in_support());
    let a = run_dbr(&case, DbrMut::Clean).unwrap();
    let b = run_dbr(&case, DbrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&dbr_witness_case());
    let audit = dbr_mutation_audit();
    assert_eq!(audit.len(), DBR_MUTATIONS.len());
    assert!(audit.len() >= 8);
    for a in &audit {
        eprintln!("{}", dbr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-dbr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<DbrMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("dbr_cases").seed(0xA2_1933).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, dbr_gen(), |case: DbrCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "dirent_boundary_roundtrip property failed:\n{report}");
    let base = Config::default().seed(0xA2_1933).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("dbr_shrink"), dbr_gen(), |c: &DbrCase| c.in_support(), |c: &DbrCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("dbr_mutate"), dbr_gen(), |c: &DbrCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = DbrCase { inputs: vec![inp(0, 30, 2), inp(3, 18, 3)] };
    let cands = dbr_shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, 7, 0),
        inp(1, 12, 0),
        inp(2, 26, 0),
        inp(3, 18, 3),
        inp(4, 17, 0),
        inp(5, 8, 0),
        inp(6, 30, 0),
        inp(7, 12, 3),
        inp(8, 9, 0),
        inp(9, 6, 0),
    ];
    for case in cases {
        let c = DbrCase { inputs: vec![case] };
        assert!(c.in_support());
        pass(&c);
    }
}
