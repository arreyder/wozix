//! A2-1583: ROCK Slice 118 `a2mux_phase2_detach_reattach_contract`
//! -- pin `4959574b`: a2mux Phase 2 detach/reattach, session record,
//! handshake DFA, 1 KiB redraw tail. Twelve mutants, all killed
//! behaviourally (0 build-error/struct-only).

use a2_ephyra_adapter::case::{Am2Case, Am2Input, am2_gen};
use a2_ephyra_adapter::a2mux_phase2_detach_reattach::{AM2_MUTATIONS, Am2Mut, Am2MutantAudit, am2_audit_line, am2_mutation_audit, am2_pins, am2_tree, am2_witness_case, run_am2, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &Am2Case) {
    match run_am2(c, Am2Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> Am2Input {
    Am2Input { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = am2_tree().expect("pinned tree resolves");
    for (name, ok) in am2_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&am2_witness_case());
    let case = am2_witness_case();
    assert!(case.in_support());
    let a = run_am2(&case, Am2Mut::Clean).unwrap();
    let b = run_am2(&case, Am2Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&am2_witness_case());
    let audit = am2_mutation_audit();
    assert_eq!(audit.len(), AM2_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", am2_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("am2:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-am2-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<Am2MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("am2_cases").seed(0xA2_1583).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, am2_gen(), |case: Am2Case| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "a2mux_phase2_detach_reattach property failed:\n{report}");
    let base = Config::default().seed(0xA2_1583).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("am2_shrink"), am2_gen(), |c: &Am2Case| c.in_support(), |c: &Am2Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("am2_mutate"), am2_gen(), |c: &Am2Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        Am2Case { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        Am2Case { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        Am2Case { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        Am2Case { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
