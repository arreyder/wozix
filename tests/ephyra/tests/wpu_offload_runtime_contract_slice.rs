//! A2-1570: ROCK Slice 114 `wpu_offload_runtime_contract`
//! -- pin `b0043f46`: `wpu_mod_v1` offload runtime (`firmware/wpu-runtime/`
//! + architecture doc): header/ABI constants, verifier invariants
//! (structural/CRC/ceilings/opcode/jump/import/cap/stack-depth), and
//! bounded VM invariants (fuel, bounds, traps, empty-RET). 24 mutants,
//! all killed behaviourally with an audit log (0 build-error, 0
//! struct-only kills).

use a2_ephyra_adapter::case::{WrtCase, WrtInput, wrt_gen};
use a2_ephyra_adapter::wpu_offload_runtime_contract::{WRT_MUTATIONS, WrtMut, WrtMutantAudit, wrt_audit_line, wrt_mutation_audit, wrt_pins, wrt_tree, wrt_witness_case, run_wrt, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WrtCase) {
    match run_wrt(c, WrtMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WrtInput {
    WrtInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wrt_tree().expect("pinned tree resolves");
    for (name, ok) in wrt_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&wrt_witness_case());
    let case = wrt_witness_case();
    assert!(case.in_support());
    let a = run_wrt(&case, WrtMut::Clean).unwrap();
    let b = run_wrt(&case, WrtMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wrt_witness_case());
    let audit = wrt_mutation_audit();
    assert_eq!(audit.len(), WRT_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wrt_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("wrt:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wrt-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WrtMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wrt_cases").seed(0xA2_1570).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wrt_gen(), |case: WrtCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_offload_runtime_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1570).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wrt_shrink"), wrt_gen(), |c: &WrtCase| c.in_support(), |c: &WrtCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wrt_mutate"), wrt_gen(), |c: &WrtCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WrtCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        WrtCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5), inp(1, 6), inp(1, 7), inp(1, 8), inp(1, 9)] },
        WrtCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5), inp(2, 6), inp(2, 7), inp(2, 8), inp(2, 9)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
