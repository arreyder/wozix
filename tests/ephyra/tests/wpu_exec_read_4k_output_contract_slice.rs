//! A2-1609: ROCK Slice 124 `wpu_exec_read_4k_output_contract`
//! -- pin `b624ae7b`: EXEC_READ 4KiB chunked output drain, unified
//! hook masks, wpuctl exec --out / load-too-large. Twelve mutants,
//! all killed behaviourally (0 build-error/struct-only).

use a2_ephyra_adapter::case::{WxrCase, WxrInput, wxr_gen};
use a2_ephyra_adapter::wpu_exec_read_4k_output::{WXR_MUTATIONS, WxrMut, WxrMutantAudit, wxr_audit_line, wxr_mutation_audit, wxr_pins, wxr_tree, wxr_witness_case, run_wxr, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WxrCase) {
    match run_wxr(c, WxrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WxrInput {
    WxrInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wxr_tree().expect("pinned tree resolves");
    for (name, ok) in wxr_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&wxr_witness_case());
    let case = wxr_witness_case();
    assert!(case.in_support());
    let a = run_wxr(&case, WxrMut::Clean).unwrap();
    let b = run_wxr(&case, WxrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wxr_witness_case());
    let audit = wxr_mutation_audit();
    assert_eq!(audit.len(), WXR_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wxr_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("wxr:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wxr-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WxrMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wxr_cases").seed(0xA2_1609).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wxr_gen(), |case: WxrCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_exec_read_4k_output property failed:\n{report}");
    let base = Config::default().seed(0xA2_1609).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wxr_shrink"), wxr_gen(), |c: &WxrCase| c.in_support(), |c: &WxrCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wxr_mutate"), wxr_gen(), |c: &WxrCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WxrCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        WxrCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        WxrCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        WxrCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
