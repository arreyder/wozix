//! A2-1830: ROCK slice `woz0_ps1_profile_contract` -- see
//! src/woz0_ps1_profile.rs.
use a2_ephyra_adapter::case::{PscCase, PscInput, psc_gen};
use a2_ephyra_adapter::woz0_ps1_profile::{
    PSC_MUTATIONS, PscMut, PscMutantAudit, psc_audit_line, psc_clean_shape, psc_mutation_audit,
    psc_pins, psc_tree, psc_witness_case, run_psc, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PscCase) {
    match run_psc(c, PscMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> PscInput { PscInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = psc_tree().expect("pinned tree resolves");
    for (name, ok) in psc_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = psc_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "core[cr=true digit0=false export=true dq=true sq=true cut=true trim=true trunc_k=true trunc_v=true] apply[overwrite=false path=true] card[ps1=true stage=true msh=true]");
    let tree = psc_tree().expect("tree");
    let profile = std::fs::read_to_string(tree.join("etc/profile")).unwrap();
    assert!(profile.contains("PS1=\"a2e0$ \""));
    let wrap = std::fs::read_to_string(tree.join("apps/maux/mshwrap.c")).unwrap();
    assert!(wrap.contains("(void)setenv(k, v, 0);"));
    assert_eq!(wrap.matches("(void)setenv(k, v, 0);").count(), 2);
}

#[test]
fn parse_and_apply_truth_table() {
    for (kind, p0, m) in [(0u8, 0u32, PscMut::QuoteDq), (0, 8, PscMut::QuoteSq),
                          (0, 6, PscMut::IdentDigit), (0, 9, PscMut::CommentCut),
                          (1, 0, PscMut::SetenvOverwrite),
                          (1, 1, PscMut::SetenvOverwrite), (2, 0, PscMut::TruncK),
                          (2, 1, PscMut::TruncV), (3, 0, PscMut::QuoteSq),
                          (4, 0, PscMut::ExportOk), (4, 4, PscMut::SpaceCr),
                          (5, 0, PscMut::ProfilePath), (5, 0, PscMut::MshTouch),
                          (6, 0, PscMut::ProfilePs1), (6, 0, PscMut::ImageStage),
                          (5, 1, PscMut::TrailTrim)] {
        let r = run_psc(&PscCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&psc_witness_case());
    let case = psc_witness_case();
    assert!(case.in_support());
    let a = run_psc(&case, PscMut::Clean).unwrap();
    let b = run_psc(&case, PscMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&psc_witness_case());
    let audit = psc_mutation_audit();
    assert_eq!(audit.len(), PSC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", psc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-psc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PscMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("psc_cases").seed(0xA2_1830).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, psc_gen(), |case: PscCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "woz0_ps1_profile property failed:\n{report}");
    let base = Config::default().seed(0xA2_1830).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("psc_shrink"), psc_gen(), |c: &PscCase| c.in_support(), |c: &PscCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("psc_mutate"), psc_gen(), |c: &PscCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        PscCase { inputs: vec![inp(0, 0)] }, PscCase { inputs: vec![inp(0, 6)] },
        PscCase { inputs: vec![inp(1, 0)] }, PscCase { inputs: vec![inp(1, 1)] },
        PscCase { inputs: vec![inp(2, 0)] }, PscCase { inputs: vec![inp(2, 1)] },
        PscCase { inputs: vec![inp(3, 1)] }, PscCase { inputs: vec![inp(4, 0)] },
        PscCase { inputs: vec![inp(4, 4)] }, PscCase { inputs: vec![inp(5, 0)] },
        PscCase { inputs: vec![inp(6, 0)] }, PscCase { inputs: vec![inp(6, 1)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
