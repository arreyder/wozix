//! A2-1830: ROCK slice `wpu_output_ceiling_isolation_contract` -- see
//! src/wpu_output_ceiling_isolation.rs.
use a2_ephyra_adapter::case::{WocCase, WocInput, woc_gen};
use a2_ephyra_adapter::wpu_output_ceiling_isolation::{
    WOC_MUTATIONS, WocMut, WocMutantAudit, woc_audit_line, woc_clean_shape, woc_mutation_audit,
    woc_pins, woc_tree, woc_witness_case, run_woc, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WocCase) {
    match run_woc(c, WocMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WocInput { WocInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = woc_tree().expect("pinned tree resolves");
    for (name, ok) in woc_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = woc_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "exec[cap=true in=true out=true] load[verify=true chunk=true publish=true cursor=true reserve=true] cleanup[abort_clean=true unload=true reset=true clear=true] prov[hdr=true ceil_test=true atomic_test=true]");
    let tree = woc_tree().expect("tree");
    let bridge = std::fs::read_to_string(tree.join(
        "firmware/wpu-runtime/src/wpu_rp2350_bridge.c")).unwrap();
    assert!(bridge.contains("err = wpu_verify(b->load_image, b->load_total);"));
    assert!(bridge.contains("memcpy(b->load_image + off, pl + 2, len - 2u);"));
    assert!(bridge.contains("(size_t)out_len > hdr.mem_ceiling"));
}

#[test]
fn ceiling_and_lifecycle_truth_table() {
    for (kind, p0, m) in [(0u8, 4u32, WocMut::CapCheck), (0, 1, WocMut::InCheck),
                          (0, 2, WocMut::OutCheck), (1, 0, WocMut::OutCheck),
                          (2, 0, WocMut::VerifyStaged), (2, 0, WocMut::ChunkStaged),
                          (2, 1, WocMut::AbortClears), (2, 0, WocMut::BeginClears),
                          (3, 0, WocMut::PublishNow), (3, 0, WocMut::CursorAdvance),
                          (4, 0, WocMut::UnloadCancel), (5, 0, WocMut::ResetAbort),
                          (5, 1, WocMut::ClearExecStaged), (6, 0, WocMut::HeaderImage),
                          (6, 0, WocMut::CeilingScenario)] {
        let r = run_woc(&WocCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&woc_witness_case());
    let case = woc_witness_case();
    assert!(case.in_support());
    let a = run_woc(&case, WocMut::Clean).unwrap();
    let b = run_woc(&case, WocMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&woc_witness_case());
    let audit = woc_mutation_audit();
    assert_eq!(audit.len(), WOC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", woc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-woc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WocMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("woc_cases").seed(0xA2_1831).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, woc_gen(), |case: WocCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_output_ceiling property failed:\n{report}");
    let base = Config::default().seed(0xA2_1831).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("woc_shrink"), woc_gen(), |c: &WocCase| c.in_support(), |c: &WocCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("woc_mutate"), woc_gen(), |c: &WocCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WocCase { inputs: vec![inp(0, 0)] }, WocCase { inputs: vec![inp(0, 2)] },
        WocCase { inputs: vec![inp(0, 4)] }, WocCase { inputs: vec![inp(1, 0)] },
        WocCase { inputs: vec![inp(2, 0)] }, WocCase { inputs: vec![inp(2, 1)] },
        WocCase { inputs: vec![inp(3, 0)] }, WocCase { inputs: vec![inp(3, 1)] },
        WocCase { inputs: vec![inp(4, 0)] }, WocCase { inputs: vec![inp(4, 2)] },
        WocCase { inputs: vec![inp(5, 0)] }, WocCase { inputs: vec![inp(6, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
