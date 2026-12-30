//! A2-1695: ROCK slice `msh_bigscript_4k_buffer_contract` -- see
//! src/msh_bigscript.rs.

use a2_ephyra_adapter::case::{Bs4Case, Bs4Input, bs4_gen};
use a2_ephyra_adapter::msh_bigscript::{BS4_MUTATIONS, Bs4Mut, Bs4MutantAudit, bs4_audit_line, bs4_mutation_audit, bs4_pins, bs4_tree, bs4_witness_case, run_bs4, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &Bs4Case) {
    match run_bs4(c, Bs4Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> Bs4Input { Bs4Input { kind, p0, p1: 0, p2: 0, p3: 0 } }
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = bs4_tree().expect("pinned tree resolves");
    for (name, ok) in bs4_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&bs4_witness_case());
    let case = bs4_witness_case();
    assert!(case.in_support());
    let a = run_bs4(&case, Bs4Mut::Clean).unwrap();
    let b = run_bs4(&case, Bs4Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&bs4_witness_case());
    let audit = bs4_mutation_audit();
    assert_eq!(audit.len(), BS4_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", bs4_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("bs4:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-bs4-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<Bs4MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("bs4_cases").seed(0xA2_1761).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, bs4_gen(), |case: Bs4Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "msh_bigscript_refusal_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1761).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("bs4_shrink"), bs4_gen(), |c: &Bs4Case| c.in_support(), |c: &Bs4Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("bs4_mutate"), bs4_gen(), |c: &Bs4Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        Bs4Case { inputs: vec![Bs4Input{kind:0,p0:2,p1:0,p2:0,p3:0}] },
        Bs4Case { inputs: vec![Bs4Input{kind:0,p0:4,p1:1,p2:1,p3:0}] },
        Bs4Case { inputs: vec![Bs4Input{kind:1,p0:1,p1:0,p2:0,p3:0}] },
        Bs4Case { inputs: vec![Bs4Input{kind:2,p0:2,p1:0,p2:0,p3:0}] },
        Bs4Case { inputs: vec![Bs4Input{kind:3,p0:2,p1:0,p2:0,p3:0}] },
        Bs4Case { inputs: vec![Bs4Input{kind:4,p0:0,p1:0,p2:0,p3:0}] },
        Bs4Case { inputs: vec![inp(5, 0)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
