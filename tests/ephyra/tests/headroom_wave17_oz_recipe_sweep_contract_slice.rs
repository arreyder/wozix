//! A2-1695: ROCK slice `headroom_wave17_oz_recipe_sweep_contract` -- see
//! src/wave17_oz_sweep.rs.

use a2_ephyra_adapter::case::{W17Case, W17Input, w17_gen};
use a2_ephyra_adapter::wave17_oz_sweep::{W17_MUTATIONS, W17Mut, W17MutantAudit, w17_audit_line, w17_mutation_audit, w17_pins, w17_tree, w17_witness_case, run_w17, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &W17Case) {
    match run_w17(c, W17Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> W17Input { W17Input { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = w17_tree().expect("pinned tree resolves");
    for (name, ok) in w17_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&w17_witness_case());
    let case = w17_witness_case();
    assert!(case.in_support());
    let a = run_w17(&case, W17Mut::Clean).unwrap();
    let b = run_w17(&case, W17Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&w17_witness_case());
    let audit = w17_mutation_audit();
    assert_eq!(audit.len(), W17_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", w17_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("w17:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-w17-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<W17MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("w17_cases").seed(0xA2_1761).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, w17_gen(), |case: W17Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wave17_oz_sweep_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1761).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("w17_shrink"), w17_gen(), |c: &W17Case| c.in_support(), |c: &W17Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("w17_mutate"), w17_gen(), |c: &W17Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        W17Case { inputs: vec![W17Input{kind:0,p0:0,p1:0,p2:0,p3:0}] },
        W17Case { inputs: vec![W17Input{kind:1,p0:0,p1:0,p2:0,p3:0}] },
        W17Case { inputs: vec![W17Input{kind:2,p0:5,p1:0,p2:0,p3:0}] },
        W17Case { inputs: vec![inp(3, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
