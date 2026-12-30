//! A2-1849: ROCK slice `fpga_observability_polarity_contract` -- see src/fpga_observability_polarity.rs.
use a2_ephyra_adapter::case::{FopCase, FopInput, fop_gen};
use a2_ephyra_adapter::fpga_observability_polarity::{
    FOP_MUTATIONS, FopMut, FopMutantAudit, fop_audit_line, fop_clean_shape, fop_mutation_audit,
    fop_pins, fop_tree, fop_witness_case, run_fop, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &FopCase) {
    match run_fop(c, FopMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> FopInput { FopInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = fop_tree().expect("pinned tree resolves");
    for (name, ok) in fop_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = fop_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "rw[read=1 write=0 p2f=true f2p=true] flags[write=0x01 sync=0x02] pin19=true vis_sync=true decouple[trace=true no_bulkio=true red=true red_card=true] red[id=0x52 idx_off=0x0c crc_serial=true]");
    let tree = fop_tree().expect("tree");
    let trace = std::fs::read_to_string(tree.join(
        "firmware/wpu-fpga/include/a2fpga_trace.h")).unwrap();
    assert!(trace.contains("#define A2F_RW_PIN_READ  1u"));
    assert!(trace.contains("slot pin 19 is VIDEO composite SYNC"));
}

#[test]
fn polarity_and_visibility_truth_table() {
    for (kind, p0, m) in [(0u8, 0u32, FopMut::ReadLevel), (0, 1, FopMut::PinToFlags), (1, 0, FopMut::FlagsToPin), (1, 1, FopMut::WriteLevel), (2, 0, FopMut::PinToFlags), (3, 0, FopMut::SyncIsWrite), (3, 0, FopMut::FlagWriteValue), (4, 0, FopMut::VisSyncPhysical), (5, 0, FopMut::Pin19Cpu), (6, 0, FopMut::DecoupleTrace), (6, 0, FopMut::BulkioInclude), (6, 0, FopMut::DecoupleReducer), (6, 1, FopMut::ReducerId), (6, 1, FopMut::ReducerIdx), (6, 1, FopMut::CrcSerial)] {
        let r = run_fop(&FopCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&fop_witness_case());
    let case = fop_witness_case();
    assert!(case.in_support());
    let a = run_fop(&case, FopMut::Clean).unwrap();
    let b = run_fop(&case, FopMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&fop_witness_case());
    let audit = fop_mutation_audit();
    assert_eq!(audit.len(), FOP_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", fop_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-fop-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<FopMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("fop_cases").seed(0xA2_1849).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, fop_gen(), |case: FopCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "fpga_rw_polarity property failed:\n{report}");
    let base = Config::default().seed(0xA2_1849).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("fop_shrink"), fop_gen(), |c: &FopCase| c.in_support(), |c: &FopCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("fop_mutate"), fop_gen(), |c: &FopCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [FopCase { inputs: vec![inp(0, 0)] }, FopCase { inputs: vec![inp(1, 0)] }, FopCase { inputs: vec![inp(2, 0)] }, FopCase { inputs: vec![inp(3, 0)] }, FopCase { inputs: vec![inp(4, 0)] }, FopCase { inputs: vec![inp(5, 0)] }, FopCase { inputs: vec![inp(6, 0)] }, FopCase { inputs: vec![inp(6, 1)] }];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
