//! A2-1609: ROCK Slice 125 `a2mux_phase5_lc_reload_and_margin_contract`
//! -- pin `6d03dd51`: MAUX_LC cold split + maux_lc_reload in do_session
//! child, >=4096B $BE00 margin guard, ^A ? help + -h/--help. Twelve
//! mutants, all killed behaviourally (0 build-error/struct-only).

use a2_ephyra_adapter::case::{Am5Case, Am5Input, am5_gen};
use a2_ephyra_adapter::a2mux_phase5_lc_reload_and_margin::{AM5_MUTATIONS, Am5Mut, Am5MutantAudit, am5_audit_line, am5_mutation_audit, am5_pins, am5_tree, am5_witness_case, run_am5, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &Am5Case) {
    match run_am5(c, Am5Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> Am5Input {
    Am5Input { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = am5_tree().expect("pinned tree resolves");
    for (name, ok) in am5_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&am5_witness_case());
    let case = am5_witness_case();
    assert!(case.in_support());
    let a = run_am5(&case, Am5Mut::Clean).unwrap();
    let b = run_am5(&case, Am5Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&am5_witness_case());
    let audit = am5_mutation_audit();
    assert_eq!(audit.len(), AM5_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", am5_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("am5:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-am5-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<Am5MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("am5_cases").seed(0xA2_1609).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, am5_gen(), |case: Am5Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "a2mux_phase5_lc_reload_and_margin property failed:\n{report}");
    let base = Config::default().seed(0xA2_1609).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("am5_shrink"), am5_gen(), |c: &Am5Case| c.in_support(), |c: &Am5Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("am5_mutate"), am5_gen(), |c: &Am5Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        Am5Case { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        Am5Case { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        Am5Case { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        Am5Case { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
