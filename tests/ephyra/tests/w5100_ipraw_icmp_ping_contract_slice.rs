//! A2-1615: ROCK slice `w5100_ipraw_icmp_ping_contract` -- see src/w5100_ipraw_icmp_ping.rs.

use a2_ephyra_adapter::case::{PicCase, PicInput, pic_gen};
use a2_ephyra_adapter::w5100_ipraw_icmp_ping::{PIC_MUTATIONS, PicMut, PicMutantAudit, pic_audit_line, pic_mutation_audit, pic_pins, pic_tree, pic_witness_case, run_pic, write_audit_json};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PicCase) {
    match run_pic(c, PicMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> PicInput {
    PicInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}
#[test]
fn pins_hold_on_pinned_tree() {
    let tree = pic_tree().expect("pinned tree resolves");
    for (name, ok) in pic_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}
#[test]
fn clean_witness_and_replay() {
    pass(&pic_witness_case());
    let case = pic_witness_case();
    assert!(case.in_support());
    let a = run_pic(&case, PicMut::Clean).unwrap();
    let b = run_pic(&case, PicMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}
#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&pic_witness_case());
    let audit = pic_mutation_audit();
    assert_eq!(audit.len(), PIC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", pic_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("pic:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-pic-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<PicMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}
#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("pic_cases").seed(0xA2_1615).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, pic_gen(), |case: PicCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "w5100_ipraw_icmp_ping_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1615).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("pic_shrink"), pic_gen(), |c: &PicCase| c.in_support(), |c: &PicCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("pic_mutate"), pic_gen(), |c: &PicCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        PicCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3), inp(0, 4), inp(0, 5)] },
        PicCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4), inp(1, 5)] },
        PicCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5)] },
        PicCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2), inp(3, 3), inp(3, 4), inp(3, 5)] },
    ];
    for case in cases { assert!(case.in_support(), "unsupported corner: {case:?}"); pass(&case); }
}
