//! A2-1838: ROCK slice `fpga_rw_polarity_observability_contract` --
//! see src/fpga_rw_polarity_observability.rs.
use a2_ephyra_adapter::case::{FrpCase, FrpInput, frp_gen};
use a2_ephyra_adapter::fpga_rw_polarity_observability::{
    FRP_MUTATIONS, FrpMut, FrpMutantAudit, frp_audit_line, frp_clean_shape, frp_mutation_audit,
    frp_pins, frp_tree, frp_witness_case, run_frp, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &FrpCase) {
    match run_frp(c, FrpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> FrpInput { FrpInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = frp_tree().expect("pinned tree resolves");
    for (name, ok) in frp_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = frp_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "rw[read=1 write=0 p2f=true f2p=true] flags[write=0x01 sync=0x02] vis[sync=true marker=true write_phys=true] pin19=true wire[budget=0 rec=8 hdr=48 magic=0x32525441]");
    let tree = frp_tree().expect("tree");
    let trace = std::fs::read_to_string(tree.join(
        "firmware/wpu-fpga/include/a2fpga_trace.h")).unwrap();
    assert!(trace.contains("#define A2F_RW_PIN_READ  1u"));
    assert!(trace.contains("slot pin 19 is VIDEO composite SYNC"));
}

#[test]
fn polarity_and_visibility_truth_table() {
    for (kind, p0, m) in [(0u8, 0u32, FrpMut::ReadLevel), (0, 1, FrpMut::PinToFlags),
                          (1, 1, FrpMut::FlagsToPin), (1, 0, FrpMut::WriteLevel),
                          (2, 0, FrpMut::PinToFlags), (3, 0, FrpMut::FlagSyncValue),
                          (4, 1, FrpMut::VisSync), (4, 2, FrpMut::VisMarker),
                          (4, 0, FrpMut::VisWrite), (5, 0, FrpMut::Pin19Video),
                          (6, 0, FrpMut::BudgetVerified), (6, 0, FrpMut::RecordSize),
                          (6, 0, FrpMut::HeaderSize), (6, 0, FrpMut::Magic),
                          (1, 1, FrpMut::FlagWriteValue)] {
        let r = run_frp(&FrpCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&frp_witness_case());
    let case = frp_witness_case();
    assert!(case.in_support());
    let a = run_frp(&case, FrpMut::Clean).unwrap();
    let b = run_frp(&case, FrpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&frp_witness_case());
    let audit = frp_mutation_audit();
    assert_eq!(audit.len(), FRP_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", frp_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-frp-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<FrpMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("frp_cases").seed(0xA2_1839).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, frp_gen(), |case: FrpCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "fpga_rw_polarity property failed:\n{report}");
    let base = Config::default().seed(0xA2_1839).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("frp_shrink"), frp_gen(), |c: &FrpCase| c.in_support(), |c: &FrpCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("frp_mutate"), frp_gen(), |c: &FrpCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        FrpCase { inputs: vec![inp(0, 0)] }, FrpCase { inputs: vec![inp(0, 1)] },
        FrpCase { inputs: vec![inp(1, 1)] }, FrpCase { inputs: vec![inp(2, 0)] },
        FrpCase { inputs: vec![inp(3, 0)] }, FrpCase { inputs: vec![inp(4, 1)] },
        FrpCase { inputs: vec![inp(4, 2)] }, FrpCase { inputs: vec![inp(5, 0)] },
        FrpCase { inputs: vec![inp(6, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
