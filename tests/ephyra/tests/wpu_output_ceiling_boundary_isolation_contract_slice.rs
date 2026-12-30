//! A2-1830: ROCK slice `wpu_output_ceiling_boundary_isolation_contract` -- see
//! src/wpu_output_ceiling_isolation.rs.
use a2_ephyra_adapter::case::{WobCase, WobInput, wob_gen};
use a2_ephyra_adapter::wpu_output_ceiling_boundary::{
    WOB_MUTATIONS, WobMut, WobMutantAudit, wob_audit_line, wob_clean_shape, wob_mutation_audit,
    wob_pins, wob_tree, wob_witness_case, run_wob, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WobCase) {
    match run_wob(c, WobMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WobInput { WobInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wob_tree().expect("pinned tree resolves");
    for (name, ok) in wob_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = wob_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "bounds[begin=true exec=true] load[dup=true total=true trunc=true] publish[evict=true cursor=true count0=true] clean[actual=true arena=true reset=true trap=true]");
    let tree = wob_tree().expect("tree");
    let bridge = std::fs::read_to_string(tree.join(
        "firmware/wpu-runtime/src/wpu_rp2350_bridge.c")).unwrap();
    assert!(bridge.contains("WPU_BR_T_LOAD_BEGIN"));
    assert!(bridge.contains("WPU_BR_T_LOAD_BEGIN"));
    assert!(bridge.contains("WPU_BR_T_LOAD_BEGIN"));
}

#[test]
fn ceiling_and_lifecycle_truth_table() {
    for (kind, p0, m) in [(0u8, 1u32, WobMut::BeginBoth), (0, 2, WobMut::BeginBoth),
                          (1, 1, WobMut::ExecBoth), (1, 0, WobMut::ArenaZero),
                          (2, 1, WobMut::TrapFault), (3, 0, WobMut::DupBegin),
                          (3, 1, WobMut::TotalCheck), (5, 0, WobMut::TruncAbort),
                          (4, 0, WobMut::EvictSelect), (4, 1, WobMut::CursorPublish),
                          (4, 1, WobMut::CountReset), (5, 1, WobMut::ActualBound),
                          (6, 0, WobMut::ResetSlots)] {
        let r = run_wob(&WobCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&wob_witness_case());
    let case = wob_witness_case();
    assert!(case.in_support());
    let a = run_wob(&case, WobMut::Clean).unwrap();
    let b = run_wob(&case, WobMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wob_witness_case());
    let audit = wob_mutation_audit();
    assert_eq!(audit.len(), WOB_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wob_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wob-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WobMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wob_cases").seed(0xA2_1843).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wob_gen(), |case: WobCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_output_ceiling property failed:\n{report}");
    let base = Config::default().seed(0xA2_1843).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wob_shrink"), wob_gen(), |c: &WobCase| c.in_support(), |c: &WobCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wob_mutate"), wob_gen(), |c: &WobCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WobCase { inputs: vec![inp(0, 0)] }, WobCase { inputs: vec![inp(0, 2)] },
        WobCase { inputs: vec![inp(1, 1)] }, WobCase { inputs: vec![inp(2, 1)] },
        WobCase { inputs: vec![inp(3, 0)] }, WobCase { inputs: vec![inp(4, 0)] },
        WobCase { inputs: vec![inp(4, 1)] }, WobCase { inputs: vec![inp(5, 0)] },
        WobCase { inputs: vec![inp(6, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
