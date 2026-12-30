//! A2-1576: ROCK Slice 117 `pdos_neg_cache_contract`
//! -- pin `f4d0b261`: pdos.c RC_NEG negative cache, invalidation on
//! mutating calls, len/slot limits, Bank-59 $BBB0/32B margin guard.
//! Ten mutants, all killed behaviourally (0 build-error/struct).

use a2_ephyra_adapter::case::{PncCase, PncInput, pnc_gen};
use a2_ephyra_adapter::pdos_neg_cache::{PNC_MUTATIONS, PncMut, PncMutantAudit, pnc_audit_line, pnc_mutation_audit, pnc_pins, pnc_tree, pnc_witness_case, run_pnc, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PncCase) {
    match run_pnc(c, PncMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> PncInput {
    PncInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = pnc_tree().expect("pinned tree resolves");
    for (name, ok) in pnc_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&pnc_witness_case());
    let case = pnc_witness_case();
    assert!(case.in_support());
    let a = run_pnc(&case, PncMut::Clean).unwrap();
    let b = run_pnc(&case, PncMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&pnc_witness_case());
    let audit = pnc_mutation_audit();
    assert_eq!(audit.len(), PNC_MUTATIONS.len());
    assert!(audit.len() >= 10);
    for a in &audit {
        eprintln!("{}", pnc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("pnc:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-pnc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PncMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("pnc_cases").seed(0xA2_1576).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, pnc_gen(), |case: PncCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "pdos_neg_cache property failed:\n{report}");
    let base = Config::default().seed(0xA2_1576).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("pnc_shrink"), pnc_gen(), |c: &PncCase| c.in_support(), |c: &PncCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("pnc_mutate"), pnc_gen(), |c: &PncCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        PncCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        PncCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        PncCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        PncCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
