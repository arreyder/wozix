//! A2-1603: ROCK Slice 122 `wpu_multiframe_exec_contract`
//! -- pin `87320a73`: multi-frame WSP EXEC staging state machine,
//! INPUT_LEN host call/cap, wpuctl 248/249 boundary. Twelve mutants,
//! all killed behaviourally (0 build-error/struct-only).

use a2_ephyra_adapter::case::{WmxCase, WmxInput, wmx_gen};
use a2_ephyra_adapter::wpu_multiframe_exec::{WMX_MUTATIONS, WmxMut, WmxMutantAudit, wmx_audit_line, wmx_mutation_audit, wmx_pins, wmx_tree, wmx_witness_case, run_wmx, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WmxCase) {
    match run_wmx(c, WmxMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WmxInput {
    WmxInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wmx_tree().expect("pinned tree resolves");
    for (name, ok) in wmx_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&wmx_witness_case());
    let case = wmx_witness_case();
    assert!(case.in_support());
    let a = run_wmx(&case, WmxMut::Clean).unwrap();
    let b = run_wmx(&case, WmxMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wmx_witness_case());
    let audit = wmx_mutation_audit();
    assert_eq!(audit.len(), WMX_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wmx_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("wmx:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wmx-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WmxMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wmx_cases").seed(0xA2_1603).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wmx_gen(), |case: WmxCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_multiframe_exec property failed:\n{report}");
    let base = Config::default().seed(0xA2_1603).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wmx_shrink"), wmx_gen(), |c: &WmxCase| c.in_support(), |c: &WmxCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wmx_mutate"), wmx_gen(), |c: &WmxCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WmxCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        WmxCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        WmxCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        WmxCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
