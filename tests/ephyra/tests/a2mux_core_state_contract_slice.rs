//! A2-1555: ROCK Slice 111 `a2mux_core_state_contract`
//! -- pin `df1554f0`: a2mux max-4 window table, ^A prefix machine, TERM=vt100, reseat/step wrap, bounded ring. Ten mutants, all killed behaviourally
//! with an audit log (0 build-error, 0 struct-only kills).

use a2_ephyra_adapter::case::{AmxCase, AmxInput, amx_gen};
use a2_ephyra_adapter::a2mux_core_state::{ AMX_MUTATIONS, AmxMut, AmxMutantAudit, amx_audit_line, amx_mutation_audit, amx_pins, amx_tree, amx_witness_case, run_amx, write_audit_json };
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AmxCase) {
    match run_amx(c, AmxMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> AmxInput {
    AmxInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = amx_tree().expect("pinned tree resolves");
    for (name, ok) in amx_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&amx_witness_case());
    let case = amx_witness_case();
    assert!(case.in_support());
    let a = run_amx(&case, AmxMut::Clean).unwrap();
    let b = run_amx(&case, AmxMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&amx_witness_case());
    let audit = amx_mutation_audit();
    assert_eq!(audit.len(), AMX_MUTATIONS.len());
    assert!(audit.len() >= 8);
    for a in &audit {
        eprintln!("{}", amx_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("amx:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-amx-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<AmxMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("amx_cases").seed(0xA2_1555).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, amx_gen(), |case: AmxCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "a2mux_core_state_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1555).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("amx_shrink"), amx_gen(), |c: &AmxCase| c.in_support(), |c: &AmxCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("amx_mutate"), amx_gen(), |c: &AmxCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        AmxCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        AmxCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        AmxCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
