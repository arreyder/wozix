//! A2-1695: ROCK slice `headroom_wave13_tui_sscstat_contract` -- see
//! src/wave13_tui_sscstat.rs.

use a2_ephyra_adapter::case::{W13Case, W13Input, w13_gen};
use a2_ephyra_adapter::wave13_tui_sscstat::{W13_MUTATIONS, W13Mut, W13MutantAudit, w13_audit_line, w13_mutation_audit, w13_pins, w13_tree, w13_witness_case, run_w13, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &W13Case) {
    match run_w13(c, W13Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> W13Input { W13Input { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = w13_tree().expect("pinned tree resolves");
    for (name, ok) in w13_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&w13_witness_case());
    let case = w13_witness_case();
    assert!(case.in_support());
    let a = run_w13(&case, W13Mut::Clean).unwrap();
    let b = run_w13(&case, W13Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&w13_witness_case());
    let audit = w13_mutation_audit();
    assert_eq!(audit.len(), W13_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", w13_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("w13:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-w13-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<W13MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("w13_cases").seed(0xA2_1751).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, w13_gen(), |case: W13Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wave13_tui_sscstat_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1751).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("w13_shrink"), w13_gen(), |c: &W13Case| c.in_support(), |c: &W13Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("w13_mutate"), w13_gen(), |c: &W13Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        W13Case { inputs: vec![W13Input{kind:0,p0:2,p1:0,p2:0,p3:0}] },
        W13Case { inputs: vec![W13Input{kind:1,p0:1,p1:0,p2:0,p3:0}] },
        W13Case { inputs: vec![W13Input{kind:2,p0:0,p1:0,p2:0,p3:0}] },
        W13Case { inputs: vec![W13Input{kind:3,p0:1,p1:0,p2:1,p3:0}] },
        W13Case { inputs: vec![W13Input{kind:4,p0:0,p1:0,p2:0,p3:0}] },
        W13Case { inputs: vec![W13Input{kind:6,p0:0,p1:0,p2:0,p3:0}] },
        W13Case { inputs: vec![W13Input{kind:7,p0:0,p1:0,p2:0,p3:0}] },
        W13Case { inputs: vec![inp(10, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
