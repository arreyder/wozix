//! A2-1838: ROCK slice `wpu_slot_addr_abi_contract` -- see
//! src/wpu_slot_addr_abi.rs.
use a2_ephyra_adapter::case::{WsaCase, WsaInput, wsa_gen};
use a2_ephyra_adapter::wpu_slot_addr_abi::{
    WSA_MUTATIONS, WsaMut, WsaMutantAudit, wsa_audit_line, wsa_clean_shape, wsa_mutation_audit,
    wsa_pins, wsa_tree, wsa_witness_case, run_wsa, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WsaCase) {
    match run_wsa(c, WsaMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> WsaInput { WsaInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wsa_tree().expect("pinned tree resolves");
    for (name, ok) in wsa_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = wsa_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "slot[base=$C080 first=1 last=7 regs=16 limit=$C090 range=true reg=true soft=true] prof[magic=0x57 abi=1 mmio_st=true fw=true mw=true fg=true mg=true] off[dbl=true crcmin=true notmmio=true sw=true]");
    let tree = wsa_tree().expect("tree");
    let slot = std::fs::read_to_string(tree.join("apps/maux/wpuctl_slot.h")).unwrap();
    assert!(slot.contains("WCTL_SLOT_IO_BASE      0xC080u"));
    assert!(slot.contains("addr >= 0xC000u && addr < WCTL_SOFT_SWITCH_LIMIT"));
}

#[test]
fn addr_and_profile_truth_table() {
    for (kind, p0, m) in [(0u8, 0u32, WsaMut::SlotBase), (0, 2, WsaMut::SlotFirst),
                          (0, 3, WsaMut::SlotLast), (0, 4, WsaMut::RegCount),
                          (1, 0, WsaMut::SoftCheck), (1, 2, WsaMut::SoftLimit),
                          (2, 0, WsaMut::Magic), (2, 5, WsaMut::FramedAbi),
                          (2, 2, WsaMut::MmioStatus), (3, 1, WsaMut::FramedWritable),
                          (3, 2, WsaMut::MmioWritable), (3, 0, WsaMut::FramedGate),
                          (3, 2, WsaMut::MmioGate), (4, 0, WsaMut::OffloadFallback),
                          (5, 1, WsaMut::CrcDiscard)] {
        let r = run_wsa(&WsaCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&wsa_witness_case());
    let case = wsa_witness_case();
    assert!(case.in_support());
    let a = run_wsa(&case, WsaMut::Clean).unwrap();
    let b = run_wsa(&case, WsaMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&wsa_witness_case());
    let audit = wsa_mutation_audit();
    assert_eq!(audit.len(), WSA_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", wsa_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-wsa-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<WsaMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("wsa_cases").seed(0xA2_1838).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, wsa_gen(), |case: WsaCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "wpu_slot_addr property failed:\n{report}");
    let base = Config::default().seed(0xA2_1838).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("wsa_shrink"), wsa_gen(), |c: &WsaCase| c.in_support(), |c: &WsaCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("wsa_mutate"), wsa_gen(), |c: &WsaCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        WsaCase { inputs: vec![inp(0, 0)] }, WsaCase { inputs: vec![inp(0, 2)] },
        WsaCase { inputs: vec![inp(1, 0)] }, WsaCase { inputs: vec![inp(2, 0)] },
        WsaCase { inputs: vec![inp(2, 1)] }, WsaCase { inputs: vec![inp(3, 0)] },
        WsaCase { inputs: vec![inp(3, 2)] }, WsaCase { inputs: vec![inp(4, 2)] },
        WsaCase { inputs: vec![inp(5, 1)] }, WsaCase { inputs: vec![inp(6, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
