//! A2-1599: ROCK Slice 121 `wpu_pack_and_slots_contract`
//! -- pin `bf47bdf1`: wpu-pack .wmod packer/bad fixtures, shared
//! sum/xor/crc32 refmods, BRIDGE_SLOTS=3 duplicate-replace/eviction,
//! wpu-bench constants. Twelve mutants, all killed behaviourally.

use a2_ephyra_adapter::case::{WpsCase, WpsInput, wps_gen};
use a2_ephyra_adapter::wpu_pack_and_slots::{WPS_MUTATIONS, WpsMut, WpsMutantAudit, wps_audit_line, wps_mutation_audit, wps_pins, wps_tree, wps_witness_case, run_wps, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WpsCase) {
    match run_wps(c, WpsMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WpsInput {
    WpsInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wps_tree().expect("pinned tree resolves");
    for (name, ok) in wps_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&wps_witness_case());
    let case = wps_witness_case();
    assert!(case.in_support());
    let a = run_wps(&case, WpsMut::Clean).unwrap();
    let b = run_wps(&case, WpsMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wps_witness_case());
    let audit = wps_mutation_audit();
    assert_eq!(audit.len(), WPS_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wps_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("wps:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wps-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WpsMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wps_cases").seed(0xA2_1599).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wps_gen(), |case: WpsCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_pack_and_slots property failed:\n{report}");
    let base = Config::default().seed(0xA2_1599).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wps_shrink"), wps_gen(), |c: &WpsCase| c.in_support(), |c: &WpsCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wps_mutate"), wps_gen(), |c: &WpsCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WpsCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        WpsCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        WpsCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        WpsCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
