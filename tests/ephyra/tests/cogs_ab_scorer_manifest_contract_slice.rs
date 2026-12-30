//! A2-1838: ROCK slice `cogs_ab_scorer_manifest_contract` --
//! see src/fpga_rw_polarity_observability.rs.
use a2_ephyra_adapter::case::{AbmCase, AbmInput, abm_gen};
use a2_ephyra_adapter::cogs_ab_scorer_manifest::{
    ABM_MUTATIONS, AbmMut, AbmMutantAudit, abm_audit_line, abm_clean_shape, abm_mutation_audit,
    abm_pins, abm_tree, abm_witness_case, run_abm, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AbmCase) {
    match run_abm(c, AbmMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> AbmInput { AbmInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = abm_tree().expect("pinned tree resolves");
    for (name, ok) in abm_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = abm_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "manifest[base_rand=true refuse_off_only=true] structure[dup=true begin=true end=true blocks=true] digest[path=true cmp=true hex64=true] refusal[rc=true re=true] prov[fb_re=true probe=true card=true]");
    let tree = abm_tree().expect("tree");
    let trace = std::fs::read_to_string(tree.join(
        "scripts/bench-cogs-offload-ab.py")).unwrap();
    assert!(trace.contains("BASE_CASES"));
    assert!(trace.contains("BASE_CASES"));
}

#[test]
fn polarity_and_visibility_truth_table() {
    for (kind, p0, m) in [(0u8, 0u32, AbmMut::BaseRand), (0, 1, AbmMut::RefuseOffOnly),
                          (1, 0, AbmMut::DupReject), (1, 2, AbmMut::BeginMarker),
                          (1, 1, AbmMut::EndMarker), (2, 1, AbmMut::DigestPath),
                          (2, 2, AbmMut::DigestCompare), (3, 1, AbmMut::RefuseRc),
                          (3, 2, AbmMut::RefusePattern), (4, 1, AbmMut::FallbackPattern),
                          (4, 0, AbmMut::ProbeGate), (5, 0, AbmMut::CardGate),
                          (6, 0, AbmMut::BlockCount), (6, 1, AbmMut::KnownHex)] {
        let r = run_abm(&AbmCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&abm_witness_case());
    let case = abm_witness_case();
    assert!(case.in_support());
    let a = run_abm(&case, AbmMut::Clean).unwrap();
    let b = run_abm(&case, AbmMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&abm_witness_case());
    let audit = abm_mutation_audit();
    assert_eq!(audit.len(), ABM_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", abm_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-abm-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<AbmMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("abm_cases").seed(0xA2_1844).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, abm_gen(), |case: AbmCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "fpga_rw_polarity property failed:\n{report}");
    let base = Config::default().seed(0xA2_1844).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("abm_shrink"), abm_gen(), |c: &AbmCase| c.in_support(), |c: &AbmCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("abm_mutate"), abm_gen(), |c: &AbmCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        AbmCase { inputs: vec![inp(0, 0)] }, AbmCase { inputs: vec![inp(0, 1)] },
        AbmCase { inputs: vec![inp(1, 0)] }, AbmCase { inputs: vec![inp(2, 0)] },
        AbmCase { inputs: vec![inp(3, 0)] }, AbmCase { inputs: vec![inp(4, 1)] },
        AbmCase { inputs: vec![inp(5, 0)] }, AbmCase { inputs: vec![inp(6, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
