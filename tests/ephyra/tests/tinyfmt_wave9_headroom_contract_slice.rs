//! A2-1695: ROCK slice `tinyfmt_wave9_headroom_contract` -- see
//! src/tinyfmt_wave9.rs.

use a2_ephyra_adapter::case::{Tw9Case, Tw9Input, tw9_gen};
use a2_ephyra_adapter::tinyfmt_wave9::{TW9_MUTATIONS, Tw9Mut, Tw9MutantAudit, tw9_audit_line, tw9_mutation_audit, tw9_pins, tw9_tree, tw9_witness_case, run_tw9, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &Tw9Case) {
    match run_tw9(c, Tw9Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> Tw9Input { Tw9Input { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = tw9_tree().expect("pinned tree resolves");
    for (name, ok) in tw9_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&tw9_witness_case());
    let case = tw9_witness_case();
    assert!(case.in_support());
    let a = run_tw9(&case, Tw9Mut::Clean).unwrap();
    let b = run_tw9(&case, Tw9Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&tw9_witness_case());
    let audit = tw9_mutation_audit();
    assert_eq!(audit.len(), TW9_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", tw9_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("tw9:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-tw9-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<Tw9MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("tw9_cases").seed(0xA2_1734).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, tw9_gen(), |case: Tw9Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "tinyfmt_wave9_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1734).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("tw9_shrink"), tw9_gen(), |c: &Tw9Case| c.in_support(), |c: &Tw9Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("tw9_mutate"), tw9_gen(), |c: &Tw9Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        Tw9Case { inputs: vec![Tw9Input{kind:0,p0:3,p1:0,p2:0,p3:0}] },
        Tw9Case { inputs: vec![Tw9Input{kind:1,p0:1,p1:2,p2:0,p3:0}] },
        Tw9Case { inputs: vec![Tw9Input{kind:2,p0:1,p1:2,p2:0,p3:0}] },
        Tw9Case { inputs: vec![Tw9Input{kind:3,p0:1,p1:2,p2:1,p3:0}, Tw9Input{kind:3,p0:1,p1:2,p2:0,p3:0}] },
        Tw9Case { inputs: vec![Tw9Input{kind:4,p0:2,p1:2,p2:0,p3:0}, Tw9Input{kind:4,p0:2,p1:2,p2:1,p3:0}] },
        Tw9Case { inputs: vec![Tw9Input{kind:5,p0:0,p1:1,p2:0,p3:0}] },
        Tw9Case { inputs: vec![inp(6, 0), inp(6, 2)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
