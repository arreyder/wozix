//! A2-1695: ROCK slice `headroom_wave15_jq_cron_w5100_contract` -- see
//! src/wave15_jq_cron.rs.

use a2_ephyra_adapter::case::{W15Case, W15Input, w15_gen};
use a2_ephyra_adapter::wave15_jq_cron::{W15_MUTATIONS, W15Mut, W15MutantAudit, w15_audit_line, w15_mutation_audit, w15_pins, w15_tree, w15_witness_case, run_w15, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &W15Case) {
    match run_w15(c, W15Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> W15Input { W15Input { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = w15_tree().expect("pinned tree resolves");
    for (name, ok) in w15_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&w15_witness_case());
    let case = w15_witness_case();
    assert!(case.in_support());
    let a = run_w15(&case, W15Mut::Clean).unwrap();
    let b = run_w15(&case, W15Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&w15_witness_case());
    let audit = w15_mutation_audit();
    assert_eq!(audit.len(), W15_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", w15_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("w15:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-w15-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<W15MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("w15_cases").seed(0xA2_1755).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, w15_gen(), |case: W15Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wave15_jq_cron_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1755).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("w15_shrink"), w15_gen(), |c: &W15Case| c.in_support(), |c: &W15Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("w15_mutate"), w15_gen(), |c: &W15Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        W15Case { inputs: vec![W15Input{kind:0,p0:0,p1:0,p2:0,p3:0}] },
        W15Case { inputs: vec![W15Input{kind:2,p0:1,p1:0,p2:0,p3:0}] },
        W15Case { inputs: vec![W15Input{kind:5,p0:0,p1:1,p2:0,p3:0}] },
        W15Case { inputs: vec![W15Input{kind:6,p0:1,p1:0,p2:0,p3:0}] },
        W15Case { inputs: vec![W15Input{kind:7,p0:0,p1:0,p2:0,p3:0}] },
        W15Case { inputs: vec![inp(11, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
