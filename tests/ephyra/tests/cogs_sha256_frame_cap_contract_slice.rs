//! A2-1849: ROCK slice `cogs_sha256_frame_cap_contract` -- see src/cogs_sha256_frame_cap.rs.
use a2_ephyra_adapter::case::{CsfCase, CsfInput, csf_gen};
use a2_ephyra_adapter::cogs_sha256_frame_cap::{
    CSF_MUTATIONS, CsfMut, CsfMutantAudit, csf_audit_line, csf_clean_shape, csf_mutation_audit,
    csf_pins, csf_tree, csf_witness_case, run_csf, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &CsfCase) {
    match run_csf(c, CsfMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> CsfInput { CsfInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = csf_tree().expect("pinned tree resolves");
    for (name, ok) in csf_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = csf_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "cap[hash_max=2045 tx_max=2048 aq_frame=1040 aq_derived=true submit_bound=true] offer[disabled=true too_large=true busy=true null_ok=true] trace[gate=true cogs=true sw=true] zerocopy=true");
    let tree = csf_tree().expect("tree");
    let cogsh = std::fs::read_to_string(tree.join("sdk/maux/include/cogs.h")).unwrap();
    assert!(cogsh.contains("#define COGS_HASH_MAX       2045u"));
    assert!(cogsh.contains("#define COGS_TX_PAYLOAD_MAX 2048u"));
}

#[test]
fn polarity_and_visibility_truth_table() {
    for (kind, p0, m) in [(0, 4, CsfMut::HashMax), (0, 1, CsfMut::AqMaxDerived), (0, 1, CsfMut::FrameMax), (1, 0, CsfMut::OfferDisabled), (1, 2, CsfMut::OfferTooLarge), (1, 3, CsfMut::BusySwap), (1, 6, CsfMut::ReasonNull), (2, 1, CsfMut::TraceGate), (3, 0, CsfMut::TraceCogsLine), (3, 1, CsfMut::TraceSwLine), (4, 0, CsfMut::TxMax), (5, 0, CsfMut::ZeroCopy), (5, 1, CsfMut::SubmitBound)] {
        let r = run_csf(&CsfCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&csf_witness_case());
    let case = csf_witness_case();
    assert!(case.in_support());
    let a = run_csf(&case, CsfMut::Clean).unwrap();
    let b = run_csf(&case, CsfMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&csf_witness_case());
    let audit = csf_mutation_audit();
    assert_eq!(audit.len(), CSF_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", csf_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-csf-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<CsfMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("csf_cases").seed(0xA2_1850).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, csf_gen(), |case: CsfCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "fpga_rw_polarity property failed:\n{report}");
    let base = Config::default().seed(0xA2_1850).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("csf_shrink"), csf_gen(), |c: &CsfCase| c.in_support(), |c: &CsfCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("csf_mutate"), csf_gen(), |c: &CsfCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [CsfCase { inputs: vec![inp(0, 3)] }, CsfCase { inputs: vec![inp(0, 4)] }, CsfCase { inputs: vec![inp(1, 0)] }, CsfCase { inputs: vec![inp(1, 6)] }, CsfCase { inputs: vec![inp(2, 1)] }, CsfCase { inputs: vec![inp(3, 0)] }, CsfCase { inputs: vec![inp(3, 1)] }, CsfCase { inputs: vec![inp(4, 0)] }];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
