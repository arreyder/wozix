//! A2-1695: ROCK slice `pty_pair0_isolation_contract` -- see
//! src/pty_pair0.rs.

use a2_ephyra_adapter::case::{Pi0Case, Pi0Input, pi0_gen};
use a2_ephyra_adapter::pty_pair0::{PI0_MUTATIONS, Pi0Mut, Pi0MutantAudit, pi0_audit_line, pi0_mutation_audit, pi0_pins, pi0_tree, pi0_witness_case, run_pi0, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &Pi0Case) {
    match run_pi0(c, Pi0Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> Pi0Input { Pi0Input { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = pi0_tree().expect("pinned tree resolves");
    for (name, ok) in pi0_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&pi0_witness_case());
    let case = pi0_witness_case();
    assert!(case.in_support());
    let a = run_pi0(&case, Pi0Mut::Clean).unwrap();
    let b = run_pi0(&case, Pi0Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&pi0_witness_case());
    let audit = pi0_mutation_audit();
    assert_eq!(audit.len(), PI0_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", pi0_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("pi0:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-pi0-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<Pi0MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("pi0_cases").seed(0xA2_1747).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, pi0_gen(), |case: Pi0Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "pty_pair0_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1747).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("pi0_shrink"), pi0_gen(), |c: &Pi0Case| c.in_support(), |c: &Pi0Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("pi0_mutate"), pi0_gen(), |c: &Pi0Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        Pi0Case { inputs: vec![Pi0Input{kind:0,p0:0,p1:1,p2:0,p3:0}] },
        Pi0Case { inputs: vec![Pi0Input{kind:0,p0:1,p1:0,p2:1,p3:0}] },
        Pi0Case { inputs: vec![Pi0Input{kind:1,p0:1,p1:0,p2:0,p3:0}] },
        Pi0Case { inputs: vec![Pi0Input{kind:1,p0:2,p1:1,p2:0,p3:0}] },
        Pi0Case { inputs: vec![Pi0Input{kind:2,p0:1,p1:0,p2:0,p3:0}] },
        Pi0Case { inputs: vec![inp(3, 0), inp(3, 2)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
